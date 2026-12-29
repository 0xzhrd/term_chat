/* terminal.c : termios raw mode, ANSI cursor control and key decoding. */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

#include "ui.h"

/* How long to wait for the rest of an escape sequence. Local terminals send
 * it in one burst; SSH, tmux and WSL's console can split it. */
#define ESC_WAIT_MS 30

static struct termios s_orig_termios;
static volatile sig_atomic_t s_state_saved = 0;
static int s_width = 80;
static int s_height = 24;

void term_update_size(void)
{
    struct winsize ws;
    if(ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0 || ws.ws_row == 0)
    {
        s_width = 80;
        s_height = 24;
    }
    else
    {
        s_width = ws.ws_col;
        s_height = ws.ws_row;
    }
}

int term_width(void)  { return s_width; }
int term_height(void) { return s_height; }

void term_save_state(void)
{
    if(tcgetattr(STDIN_FILENO, &s_orig_termios) == 0)
        s_state_saved = 1;
}

void term_restore_state(void)
{
    if(s_state_saved)
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &s_orig_termios);
}

void term_set_raw_mode(void)
{
    if(!s_state_saved)
        return;     /* stdin is not a terminal */

    struct termios raw = s_orig_termios;
    /* No line buffering, no echo. ISIG stays on so Ctrl+C still works. */
    raw.c_lflag &= ~((tcflag_t)ICANON | (tcflag_t)ECHO);
    /* No Ctrl+Z: suspending would leave the shell on our alternate screen. */
    raw.c_cc[VSUSP] = _POSIX_VDISABLE;
#ifdef VDSUSP
    raw.c_cc[VDSUSP] = _POSIX_VDISABLE;     /* Ctrl+Y on macOS / BSD */
#endif
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
}

int term_read_secret(const char *prompt, char *out, size_t out_size)
{
    if(!s_state_saved)
        return -1;

    struct termios quiet = s_orig_termios;
    quiet.c_lflag &= ~(tcflag_t)ECHO;
    quiet.c_lflag |= (tcflag_t)ICANON;
    quiet.c_cc[VSUSP] = _POSIX_VDISABLE;    /* don't get suspended with echo off */
    if(tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet) != 0)
        return -1;
    fputs(prompt, stdout);
    fflush(stdout);

    size_t len = 0;
    bool too_long = false;
    bool done = false;
    while(g_running && !done)
    {
        char c;
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if(n < 0 && errno == EINTR)
            continue;
        if(n <= 0)
            break;                          /* Ctrl+D or terminal gone */
        if(c == '\n')
            done = true;
        else if(len + 1 < out_size)
            out[len++] = c;
        else
            too_long = true;
    }
    out[len] = '\0';

    term_restore_state();
    putchar('\n');
    if(too_long)
        fprintf(stderr, "Too long: use at most %zu characters.\n", out_size - 1);
    return (done && !too_long) ? 0 : -1;
}

void term_move_cursor(int row, int col)
{
    printf("\x1b[%d;%dH", row, col);
}

static bool read_byte(unsigned char *c, int timeout_ms)
{
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);

    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = timeout_ms * 1000;

    if(select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0)
        return false;
    return read(STDIN_FILENO, c, 1) == 1;
}

static int map_final_byte(unsigned char c)
{
    switch(c)
    {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        default:  return KEY_NONE;
    }
}

static int map_tilde_code(int code)
{
    switch(code)
    {
        case 1: case 7: return KEY_HOME;
        case 4: case 8: return KEY_END;
        case 3:         return KEY_DELETE;
        case 5:         return KEY_PAGE_UP;
        case 6:         return KEY_PAGE_DOWN;
        default:        return KEY_NONE;
    }
}

int term_read_key(void)
{
    unsigned char c;
    if(read(STDIN_FILENO, &c, 1) != 1)
        return KEY_NONE;

    if(c != 0x1b)
        return c;

    unsigned char next;
    if(!read_byte(&next, ESC_WAIT_MS))
        return KEY_ESC;                     /* lone Esc */

    if(next == 'O')                         /* SS3: ESC O A (application cursor mode) */
    {
        if(!read_byte(&next, ESC_WAIT_MS))
            return KEY_NONE;
        return map_final_byte(next);
    }

    if(next != '[')                         /* Alt+<key>: ignore */
        return KEY_NONE;

    /* CSI: ESC [ [params] final. Params are digits and ';', e.g.
     * ESC [ 5 ~ (PgUp) or ESC [ 1 ; 5 C (Ctrl+Right). Consume the whole
     * sequence so no stray bytes leak into the input line. */
    int code = 0;
    bool in_modifier = false;
    for(int i = 0; i < 16; i++)
    {
        if(!read_byte(&next, ESC_WAIT_MS))
            return KEY_NONE;

        if(next >= '0' && next <= '9')
        {
            if(!in_modifier && code < 1000)
                code = code * 10 + (next - '0');
            continue;
        }
        if(next == ';')
        {
            in_modifier = true;
            continue;
        }
        if(next == '~')
            return map_tilde_code(code);
        return map_final_byte(next);
    }
    return KEY_NONE;
}
