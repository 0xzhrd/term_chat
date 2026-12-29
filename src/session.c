/* session.c : the interactive chat loop shared by server and client.
 *
 * Multiplexes the socket and the keyboard with select(), so it behaves the
 * same on macOS, Linux and WSL without threads. Nothing in the loop blocks:
 * a slow or silent peer never freezes the screen.
 */
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

#include "net.h"
#include "session.h"
#include "transfer.h"
#include "ui.h"

/* If `line` is the command `name`, returns its (possibly empty) argument. */
static const char *command_args(const char *line, const char *name)
{
    size_t len = strlen(name);
    if(strncmp(line, name, len) != 0)
        return NULL;
    line += len;
    return (*line == '\0' || *line == ' ' || *line == '\t') ? line : NULL;
}

/* Handles one line typed by the user. Returns false when the session must end. */
static bool handle_line(Conn *c, Transfer *t, const char *line, SessionEnd *end)
{
    const char *args;

    if(command_args(line, "::quit") != NULL)
    {
        *end = SESSION_USER_QUIT;
        return false;
    }

    ui_add_message(MSG_SELF, line);

    if((args = command_args(line, "::send")) != NULL)
        transfer_send(t, c, args);
    else if(command_args(line, "::accept") != NULL)
        transfer_accept(t, c);
    else if(command_args(line, "::reject") != NULL)
        transfer_reject(t, c);
    else if(command_args(line, "::cancel") != NULL)
        transfer_cancel(t, c);
    else
        conn_send(c, REC_TEXT, line, strlen(line), NULL, 0);
    return true;
}

/* Handles one record from the peer. Returns false when the session must end. */
static bool handle_record(Conn *c, Transfer *t, uint8_t type, const uint8_t *payload, size_t len,
                          SessionEnd *end)
{
    *end = SESSION_BAD_PEER;
    switch(type)
    {
        case REC_TEXT:
        {
            char text[MAX_INPUT_LEN];
            if(len == 0 || len >= sizeof(text))
                return false;
            memcpy(text, payload, len);
            text[len] = '\0';
            ui_add_message(MSG_PEER, text);     /* removes control characters */
            return true;
        }
        case REC_PING:
            return len == 0;
        case REC_BYE:
            if(len == 0)
                *end = SESSION_PEER_LEFT;
            return false;
        default:
            return transfer_on_record(t, c, type, payload, len);
    }
}

/* Handles one key press. Returns false when the session must end. */
static bool handle_key(Conn *c, Transfer *t, int key, SessionEnd *end)
{
    switch(key)
    {
        case KEY_NONE:      break;
        case KEY_UP:        ui_scroll(1); break;
        case KEY_DOWN:      ui_scroll(-1); break;
        case KEY_PAGE_UP:   ui_scroll(ui_page_size()); break;
        case KEY_PAGE_DOWN: ui_scroll(-ui_page_size()); break;
        case KEY_ESC:       ui_scroll_to_bottom(); break;
        case 12:            ui_render(); break;           /* Ctrl+L: redraw */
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
                return handle_line(c, t, line, end);
            break;
        }

        default:
            if(key >= 32 && key <= 126)
                ui_input_insert((char)key);
            break;
    }
    return true;
}

/* Reads what has arrived and handles every complete record in it. */
static bool read_records(Conn *c, Transfer *t, SessionEnd *end)
{
    bool open = conn_fill(c);

    uint8_t type;
    const uint8_t *payload;
    size_t len;
    NextResult next;
    while((next = conn_next(c, &type, &payload, &len)) == NEXT_RECORD)
    {
        if(!handle_record(c, t, type, payload, len, end))
            return false;
    }
    if(next == NEXT_BAD)
    {
        *end = SESSION_BAD_PEER;
        return false;
    }
    if(!open)
    {
        *end = SESSION_LOST;     /* closed without REC_BYE */
        return false;
    }
    return true;
}

static bool handle_socket(Conn *c, Transfer *t, SessionEnd *end)
{
    /* One redraw per batch: a peer that floods us with messages must not
     * keep us so busy drawing that the keyboard stops responding. */
    ui_hold();
    bool keep_going = read_records(c, t, end);
    ui_release();
    return keep_going;
}

static SessionEnd run_loop(Conn *c, Transfer *t)
{
    SessionEnd end = SESSION_INTERRUPTED;

    while(g_running)
    {
        if(g_terminal_resized)
        {
            g_terminal_resized = 0;
            term_update_size();
            ui_render();
        }

        transfer_pump(t, c);
        if(!conn_flush(c) || c->broken)
            return SESSION_LOST;

        fd_set rfds, wfds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_SET(c->sock, &rfds);
        FD_SET(STDIN_FILENO, &rfds);
        if(conn_has_output(c))
            FD_SET(c->sock, &wfds);
        int max_fd = (c->sock > STDIN_FILENO) ? c->sock : STDIN_FILENO;

        /* More file data to queue: only look, don't wait. */
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = (t->out.state == OUT_SENDING && !conn_has_output(c)) ? 0 : SELECT_TIMEOUT_US;

        int ready = select(max_fd + 1, &rfds, &wfds, NULL, &tv);
        if(ready < 0)
        {
            if(errno == EINTR)
                continue;
            ui_system("select() failed: %s", strerror(errno));
            return SESSION_ERROR;
        }

        if(ready > 0)
        {
            if(FD_ISSET(c->sock, &rfds) && !handle_socket(c, t, &end))
                return end;
            if(FD_ISSET(STDIN_FILENO, &rfds) && !handle_key(c, t, term_read_key(), &end))
                return end;
        }

        int64_t now = now_ms();
        if(now - c->last_rx_ms > PEER_TIMEOUT_MS)
            return SESSION_LOST;
        if(now - c->last_tx_ms > KEEPALIVE_MS)
            conn_send(c, REC_PING, NULL, 0, NULL, 0);
    }
    return SESSION_INTERRUPTED;
}

SessionEnd chat_session(Conn *c)
{
    /* Drop anything typed while we were waiting for a connection. */
    (void)tcflush(STDIN_FILENO, TCIFLUSH);
    ui_render();

    Transfer t;
    transfer_init(&t);
    SessionEnd end = run_loop(c, &t);
    transfer_shutdown(&t);

    if(end == SESSION_USER_QUIT || end == SESSION_INTERRUPTED)
        conn_send(c, REC_BYE, NULL, 0, NULL, 0);
    conn_close(c);
    return end;
}
