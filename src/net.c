/* net.c : socket setup and robust send/recv helpers. */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"

int parse_port(const char *s, uint16_t *out_port)
{
    if(s == NULL || *s == '\0' || out_port == NULL)
        return -1;

    errno = 0;
    char *end = NULL;
    long val = strtol(s, &end, 10);

    if(errno != 0 || end == s || *end != '\0')
        return -1;
    if(val < 1 || val > MAX_PORT)
        return -1;

    *out_port = (uint16_t)val;
    return 0;
}

int net_listen(uint16_t port)
{
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(sock < 0)
        return -1;

    int optval = 1;
    if(setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval)) < 0)
        goto fail;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if(bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0)
        goto fail;
    if(listen(sock, MAX_PENDING) < 0)
        goto fail;

    return sock;

fail:
    {
        int saved = errno;
        close(sock);
        errno = saved;
    }
    return -1;
}

int net_connect(const char *host, const char *port, char *peer, size_t peer_size)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;        /* IPv4 or IPv6, e.g. "localhost" -> ::1 then 127.0.0.1 */
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int rc = getaddrinfo(host, port, &hints, &res);
    if(rc != 0)
    {
        fprintf(stderr, "Could not resolve '%s': %s\n", host, gai_strerror(rc));
        return -1;
    }

    int sock = -1;
    int last_errno = 0;
    for(struct addrinfo *ai = res; ai != NULL && g_running; ai = ai->ai_next)
    {
        sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if(sock < 0)
        {
            last_errno = errno;
            continue;
        }
        if(connect(sock, ai->ai_addr, ai->ai_addrlen) == 0)
        {
            if(getnameinfo(ai->ai_addr, ai->ai_addrlen, peer, (socklen_t)peer_size,
                           NULL, 0, NI_NUMERICHOST) != 0)
                snprintf(peer, peer_size, "%s", host);
            break;
        }
        last_errno = errno;
        close(sock);
        sock = -1;
    }
    freeaddrinfo(res);

    if(sock < 0)
        fprintf(stderr, "Could not connect to %s:%s: %s\n", host, port,
                last_errno ? strerror(last_errno) : "interrupted");
    return sock;
}

ssize_t send_all(int sock, const void *buffer, size_t length)
{
    const char *buf = (const char *)buffer;
    size_t total = 0;

    while(total < length)
    {
        ssize_t n = send(sock, buf + total, length - total, 0);
        if(n < 0)
        {
            if(errno == EINTR && g_running)
                continue;
            return -1;
        }
        total += (size_t)n;
    }
    return (ssize_t)total;
}

ssize_t recv_all(int sock, void *buffer, size_t length)
{
    char *buf = (char *)buffer;
    size_t total = 0;

    while(total < length)
    {
        ssize_t n = recv(sock, buf + total, length - total, 0);
        if(n < 0)
        {
            if(errno == EINTR && g_running)
                continue;
            return -1;
        }
        if(n == 0)
            break;      /* peer closed: return what we have */
        total += (size_t)n;
    }
    return (ssize_t)total;
}

ssize_t recv_with_timeout(int sock, void *buffer, size_t length, int timeout_sec)
{
    for(;;)
    {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);

        struct timeval tv;
        tv.tv_sec = timeout_sec;
        tv.tv_usec = 0;

        int ready = select(sock + 1, &fds, NULL, NULL, &tv);
        if(ready < 0)
        {
            if(errno == EINTR && g_running)
                continue;
            return -1;
        }
        if(ready == 0)
        {
            errno = ETIMEDOUT;
            return -1;
        }
        return recv(sock, buffer, length, 0);
    }
}
