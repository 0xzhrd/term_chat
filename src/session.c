/* session.c : the interactive chat loop shared by server and client.
 *
 * Multiplexes the socket and the keyboard with select(), so it behaves the
 * same on macOS, Linux and WSL without threads.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include "net.h"
#include "session.h"
#include "transfer.h"
#include "ui.h"

#define CMD_QUIT  "::quit"
#define CMD_SEND  "::send"

/* Handles one line typed by the user. Returns false when the session must end. */
static bool handle_line(int sock, const char *line, SessionEnd *end)
{
    if(strcmp(line, CMD_QUIT) == 0)
    {
        *end = SESSION_USER_QUIT;
        return false;
    }

    ui_add_message(MSG_SELF, line);

    size_t prefix_len = strlen(CMD_SEND);
    if(strncmp(line, CMD_SEND, prefix_len) == 0 &&
       (line[prefix_len] == '\0' || line[prefix_len] == ' ' || line[prefix_len] == '\t'))
    {
        char path[PATH_BUF];
        if(transfer_parse_path(line + prefix_len, path, sizeof(path)) != 0)
        {
            ui_system("Usage: ::send /path/to/file");
            return true;
        }
        if(transfer_offer_and_send(sock, path) == TRANSFER_CONN_LOST)
        {
            *end = SESSION_PEER_LEFT;
            return false;
        }
        return true;
    }

    /* Chat text is not framed, so the protocol token itself cannot be sent
     * as a message: the peer would take it as a file offer. */
    if(strcmp(line, PROTO_FILE_OFFER) == 0)
    {
        ui_system("That text is reserved by the file transfer protocol.");
        return true;
    }

    if(send_all(sock, line, strlen(line)) < 0)
    {
        ui_system("send() failed: %s", strerror(errno));
        *end = SESSION_PEER_LEFT;
        return false;
    }
    return true;
}

/* Reads whatever the peer sent. Returns false when the session must end. */
static bool handle_socket(int sock, SessionEnd *end)
{
    char buffer[BUFSIZE];
    ssize_t n = recv(sock, buffer, sizeof(buffer) - 1, 0);
    if(n < 0 && errno == EINTR)
        return true;
    if(n <= 0)
    {
        *end = SESSION_PEER_LEFT;
        return false;
    }
    buffer[n] = '\0';

    if(strcmp(buffer, PROTO_FILE_OFFER) == 0)
    {
        if(transfer_accept_and_receive(sock) == TRANSFER_CONN_LOST)
        {
            *end = SESSION_PEER_LEFT;
            return false;
        }
        return true;
    }

    ui_add_message(MSG_PEER, buffer);
    return true;
}

/* Handles one key press. Returns false when the session must end. */
static bool handle_key(int sock, int key, SessionEnd *end)
{
    switch(key)
    {
        case KEY_NONE:      break;
        case KEY_UP:        ui_scroll(1); break;
        case KEY_DOWN:      ui_scroll(-1); break;
        case KEY_PAGE_UP:   ui_scroll(ui_page_size()); break;
        case KEY_PAGE_DOWN: ui_scroll(-ui_page_size()); break;
        case KEY_LEFT:      ui_input_move(-1); break;
        case KEY_RIGHT:     ui_input_move(1); break;
        case KEY_HOME:      ui_input_home(); break;
        case KEY_END:       ui_input_end(); break;
        case KEY_DELETE:    ui_input_delete(); break;
        case 127:           /* DEL: what macOS, Linux and WSL send for Backspace */
        case '\b':          ui_input_backspace(); break;

        case '\r':
        case '\n':
        {
            char line[MAX_INPUT_LEN];
            ui_input_take(line, sizeof(line));
            if(line[0] != '\0')
                return handle_line(sock, line, end);
            break;
        }

        default:
            if(key >= 32 && key <= 126)
                ui_input_insert((char)key);
            break;
    }
    return true;
}

SessionEnd chat_session(int sock)
{
    /* Drop anything typed while we were waiting for a connection. */
    (void)tcflush(STDIN_FILENO, TCIFLUSH);
    ui_render();

    SessionEnd end = SESSION_INTERRUPTED;

    while(g_running)
    {
        if(g_terminal_resized)
        {
            g_terminal_resized = 0;
            term_update_size();
            ui_render();
        }

        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        FD_SET(STDIN_FILENO, &fds);
        int max_fd = (sock > STDIN_FILENO) ? sock : STDIN_FILENO;

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = SELECT_TIMEOUT_US;

        int ready = select(max_fd + 1, &fds, NULL, NULL, &tv);
        if(ready < 0)
        {
            if(errno == EINTR)
                continue;
            ui_system("select() failed: %s", strerror(errno));
            return SESSION_ERROR;
        }
        if(ready == 0)
            continue;

        if(FD_ISSET(sock, &fds) && !handle_socket(sock, &end))
            return end;

        if(FD_ISSET(STDIN_FILENO, &fds) && !handle_key(sock, term_read_key(), &end))
            return end;
    }

    return SESSION_INTERRUPTED;
}
