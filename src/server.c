/* server.c : listen, accept one peer at a time, hand it to chat_session(). */
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"
#include "session.h"
#include "ui.h"

/* Waits up to one second for a connection. Returns the socket, or -1. */
static int accept_with_timeout(int listen_sock, char *peer, size_t peer_size)
{
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(listen_sock, &fds);

    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;

    if(select(listen_sock + 1, &fds, NULL, NULL, &tv) <= 0)
        return -1;   /* timeout or EINTR: caller re-checks g_running */

    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    int sock = accept(listen_sock, (struct sockaddr *)&addr, &addr_len);
    if(sock < 0)
        return -1;

    if(inet_ntop(AF_INET, &addr.sin_addr, peer, (socklen_t)peer_size) == NULL)
        snprintf(peer, peer_size, "unknown");

    return sock;
}

int run_server(const char *port_str)
{
    uint16_t port;
    if(parse_port(port_str, &port) != 0)
    {
        fprintf(stderr, "Invalid port '%s' (expected 1-%d).\n", port_str, MAX_PORT);
        return 1;
    }

    int listen_sock = net_listen(port);
    if(listen_sock < 0)
    {
        fprintf(stderr, "Could not listen on port %u: %s\n", (unsigned)port, strerror(errno));
        return 1;
    }

    term_save_state();
    term_set_raw_mode();
    term_update_size();

    ui_system("SERVER ACTIVE on port %u", (unsigned)port);
    ui_system("Waiting for a connection... (Ctrl+C to exit)");

    const char *final_message = "Server stopped.";

    while(g_running)
    {
        if(g_terminal_resized)
        {
            g_terminal_resized = 0;
            term_update_size();
            ui_render();
        }

        char peer[INET_ADDRSTRLEN];
        int sock = accept_with_timeout(listen_sock, peer, sizeof(peer));
        if(sock < 0)
            continue;

        ui_set_peer_name(peer);
        ui_system("Connected to %s", peer);

        SessionEnd end = chat_session(sock);
        close(sock);

        if(end == SESSION_PEER_LEFT)
        {
            ui_system("%s DISCONNECTED", peer);
            ui_set_peer_name("peer");
            ui_system("Waiting for a connection... (Ctrl+C to exit)");
            continue;
        }

        if(end == SESSION_ERROR)
            final_message = "Server stopped after an error.";
        break;
    }

    close(listen_sock);
    ui_exit_screen(final_message);
    return 0;
}
