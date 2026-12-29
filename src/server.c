/* server.c : listen, log in one peer at a time, hand it to chat_session(). */
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net.h"
#include "secure.h"
#include "session.h"
#include "ui.h"

#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 8000

/* Waits a moment for a connection. Returns the socket, or -1. */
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

/* Sleeps in short steps so that Ctrl+C and resizing keep working. */
static void pause_ms(int64_t ms)
{
    int64_t until = now_ms() + ms;
    while(g_running && !g_terminal_resized && now_ms() < until)
    {
        struct timeval tv = {0, 50000};
        (void)select(0, NULL, NULL, NULL, &tv);
    }
}

/* Logs in one connection. Returns true when *conn is ready to chat.
 *
 * Every wrong passphrase makes the next attempt wait longer, so guessing
 * over the network stays at a few guesses per minute at best. */
static bool log_in(Conn *conn, int sock, const char *peer, const char *passphrase)
{
    static unsigned wrong_in_a_row = 0;
    static unsigned ignored = 0;

    HandshakeResult r = (net_prepare(sock) == 0) ? handshake(conn, sock, false, passphrase) : HS_CLOSED;
    if(r == HS_OK)
    {
        wrong_in_a_row = 0;
        return true;
    }
    close(sock);

    if(r == HS_WRONG_PASSPHRASE)
    {
        wrong_in_a_row++;
        ui_system("Refused %s: wrong passphrase (%u in a row)", peer, wrong_in_a_row);
        int64_t wait = BACKOFF_MIN_MS;
        for(unsigned i = 1; i < wrong_in_a_row && wait < BACKOFF_MAX_MS; i++)
            wait *= 2;
        pause_ms(wait);
    }
    else if(r == HS_NO_RANDOM)
        ui_system("Refused %s: the operating system could not supply random numbers", peer);
    else if(r != HS_INTERRUPTED)
    {
        /* Port scanners and the like. Report the 1st, 2nd, 4th, 8th ... so
         * they cannot push the chat history out of the buffer. */
        ignored++;
        if((ignored & (ignored - 1)) == 0)
            ui_system("Ignored %u connection(s) that did not log in, latest from %s", ignored, peer);
    }
    return false;
}

int run_server(const char *port_str)
{
    uint16_t port;
    if(parse_port(port_str, &port) != 0)
    {
        fprintf(stderr, "Invalid port '%s' (expected 1-%d).\n", port_str, MAX_PORT);
        return 1;
    }

    /* Listen first: if the port is taken, say so before asking anything. */
    int listen_sock = net_listen(port);
    if(listen_sock < 0)
    {
        fprintf(stderr, "Could not listen on port %u: %s\n", (unsigned)port, strerror(errno));
        return 1;
    }

    term_save_state();
    char passphrase[PASSPHRASE_MAX + 1];
    if(passphrase_prompt(passphrase, true) != 0)
    {
        close(listen_sock);
        return 1;
    }

    term_set_raw_mode();
    term_update_size();
    ui_enter_screen();

    ui_system("SERVER ACTIVE on port %u", (unsigned)port);
    ui_system("Waiting for a connection... (Ctrl+C to exit)");

    const char *final_message = "Server stopped.";
    int rc = 0;
    static Conn conn;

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
        if(sock < 0 || !log_in(&conn, sock, peer, passphrase))
            continue;

        ui_set_peer_name(peer);
        ui_system("Connected to %s. Encrypted, and it knows the passphrase.", peer);

        SessionEnd end = chat_session(&conn);
        if(end == SESSION_PEER_LEFT || end == SESSION_LOST || end == SESSION_BAD_PEER)
        {
            if(end == SESSION_LOST)
                ui_system("Connection lost: %s did not say goodbye", peer);
            if(end == SESSION_BAD_PEER)
                ui_system("Dropped %s: data was corrupted, forged or against the protocol", peer);
            ui_system("%s DISCONNECTED", peer);
            ui_set_peer_name("peer");
            ui_system("Waiting for a connection... (Ctrl+C to exit)");
            continue;
        }

        if(end == SESSION_ERROR)
        {
            final_message = "Server stopped after an error.";
            rc = 1;
        }
        break;
    }

    crypto_wipe(passphrase, sizeof(passphrase));
    close(listen_sock);
    ui_exit_screen(final_message);
    return rc;
}
