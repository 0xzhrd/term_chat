/* net.c : socket setup and blocking-with-deadline I/O. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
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

static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return (flags < 0) ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int net_prepare(int sock)
{
    int on = 1;
    (void)setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    return set_nonblocking(sock);
}

int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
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
    /* A client can vanish between select() and accept(): don't block then. */
    if(set_nonblocking(sock) < 0)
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

    /* Hold SIGWINCH back while connecting: a window resize would interrupt
     * connect() with EINTR. It is delivered as soon as we unblock it. */
    sigset_t winch, old_mask;
    sigemptyset(&winch);
    sigaddset(&winch, SIGWINCH);
    (void)sigprocmask(SIG_BLOCK, &winch, &old_mask);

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
    (void)sigprocmask(SIG_SETMASK, &old_mask, NULL);

    if(sock < 0)
        fprintf(stderr, "Could not connect to %s:%s: %s\n", host, port,
                last_errno ? strerror(last_errno) : "interrupted");
    return sock;
}

/* Waits until the socket is ready for reading (or writing). */
static NetResult wait_ready(int sock, bool for_write, int64_t deadline)
{
    while(g_running)
    {
        int64_t left = deadline - now_ms();
        if(left <= 0)
            return NET_TIMEOUT;
        if(left > 200)
            left = 200;     /* wake up now and then to notice Ctrl+C */

        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = (suseconds_t)(left * 1000);

        int ready = select(sock + 1, for_write ? NULL : &fds, for_write ? &fds : NULL, NULL, &tv);
        if(ready > 0)
            return NET_OK;
        if(ready < 0 && errno != EINTR)
            return NET_CLOSED;
    }
    return NET_INTERRUPTED;
}

NetResult net_read_full(int sock, void *buffer, size_t length, int64_t deadline)
{
    char *buf = (char *)buffer;
    size_t total = 0;

    while(total < length)
    {
        NetResult r = wait_ready(sock, false, deadline);
        if(r != NET_OK)
            return r;
        ssize_t n = recv(sock, buf + total, length - total, 0);
        if(n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
            return NET_CLOSED;
        if(n > 0)
            total += (size_t)n;
    }
    return NET_OK;
}

NetResult net_write_full(int sock, const void *buffer, size_t length, int64_t deadline)
{
    const char *buf = (const char *)buffer;
    size_t total = 0;

    while(total < length)
    {
        NetResult r = wait_ready(sock, true, deadline);
        if(r != NET_OK)
            return r;
        ssize_t n = send(sock, buf + total, length - total, 0);
        if(n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            return NET_CLOSED;
        if(n > 0)
            total += (size_t)n;
    }
    return NET_OK;
}
