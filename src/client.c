/* client.c : connect to a server, log in, hand over to chat_session(). */
#include <netinet/in.h>
#include <stdio.h>
#include <unistd.h>

#include "net.h"
#include "secure.h"
#include "session.h"
#include "ui.h"

#ifndef INET6_ADDRSTRLEN
#define INET6_ADDRSTRLEN 46
#endif

static const char *explain(HandshakeResult r)
{
    switch(r)
    {
        case HS_OK:               break;
        case HS_WRONG_PASSPHRASE: return "Wrong passphrase: it does not match the server's.";
        case HS_NOT_TERM_CHAT:    return "The other side is not a compatible term_chat server.";
        case HS_TIMEOUT:          return "No answer. The server may be busy with someone else, or be an older version.";
        case HS_CLOSED:           return "The server closed the connection.";
        case HS_INTERRUPTED:      return "Interrupted.";
        case HS_NO_RANDOM:        return "The operating system could not supply random numbers.";
    }
    return "";
}

int run_client(const char *host, const char *port_str)
{
    uint16_t port;
    if(parse_port(port_str, &port) != 0)
    {
        fprintf(stderr, "Invalid port '%s' (expected 1-%d).\n", port_str, MAX_PORT);
        return 1;
    }

    term_save_state();
    char passphrase[PASSPHRASE_MAX + 1];
    if(passphrase_prompt(passphrase, false) != 0)
        return 1;

    printf("Connecting to %s:%u...\n", host, (unsigned)port);
    fflush(stdout);

    static Conn conn;
    char peer[INET6_ADDRSTRLEN] = "server";
    HandshakeResult hs = HS_CLOSED;
    int sock = net_connect(host, port_str, peer, sizeof(peer));
    if(sock >= 0)
    {
        if(net_prepare(sock) == 0)
            hs = handshake(&conn, sock, true, passphrase);
        if(hs != HS_OK)
        {
            close(sock);
            fprintf(stderr, "%s\n", explain(hs));
        }
    }
    crypto_wipe(passphrase, sizeof(passphrase));
    if(sock < 0 || hs != HS_OK)
        return 1;

    term_set_raw_mode();
    term_update_size();
    ui_enter_screen();

    ui_set_peer_name(peer);
    ui_system("CLIENT ACTIVE - connected to %s:%u", peer, (unsigned)port);
    ui_system("Encrypted. The server knows the passphrase.");

    switch(chat_session(&conn))
    {
        case SESSION_PEER_LEFT:   ui_exit_screen("Server disconnected."); break;
        case SESSION_LOST:        ui_exit_screen("Connection lost."); return 1;
        case SESSION_BAD_PEER:    ui_exit_screen("Disconnected: received data that was corrupted, forged "
                                                 "or against the protocol."); return 1;
        case SESSION_USER_QUIT:   ui_exit_screen("Disconnected from server."); break;
        case SESSION_INTERRUPTED: ui_exit_screen("Interrupted."); break;
        case SESSION_ERROR:       ui_exit_screen("Disconnected after an error."); return 1;
    }
    return 0;
}
