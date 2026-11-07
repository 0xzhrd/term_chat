/* client.c : connect to a server and hand the socket to chat_session(). */
#include <netinet/in.h>
#include <stdio.h>
#include <unistd.h>

#include "net.h"
#include "session.h"
#include "ui.h"

#ifndef INET6_ADDRSTRLEN
#define INET6_ADDRSTRLEN 46
#endif

int run_client(const char *host, const char *port_str)
{
    uint16_t port;
    if(parse_port(port_str, &port) != 0)
    {
        fprintf(stderr, "Invalid port '%s' (expected 1-%d).\n", port_str, MAX_PORT);
        return 1;
    }

    printf("Connecting to %s:%u...\n", host, (unsigned)port);
    fflush(stdout);

    char peer[INET6_ADDRSTRLEN] = "server";
    int sock = net_connect(host, port_str, peer, sizeof(peer));
    if(sock < 0)
        return 1;   /* net_connect already explained why */

    term_save_state();
    term_set_raw_mode();
    term_update_size();

    ui_set_peer_name(peer);
    ui_system("CLIENT ACTIVE - connected to %s:%u", peer, (unsigned)port);

    SessionEnd end = chat_session(sock);
    close(sock);

    switch(end)
    {
        case SESSION_PEER_LEFT:   ui_exit_screen("Server disconnected."); break;
        case SESSION_USER_QUIT:   ui_exit_screen("Disconnected from server."); break;
        case SESSION_INTERRUPTED: ui_exit_screen("Interrupted."); break;
        case SESSION_ERROR:       ui_exit_screen("Disconnected after an error."); return 1;
    }
    return 0;
}
