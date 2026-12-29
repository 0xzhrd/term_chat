/* ui.c : message history, rendering and the input line.
 *
 * Screen layout (rows are 1-based):
 *   1 .. h-2   message history, word-wrapped to the window width
 *   h-1        status line (scroll position / unseen messages)
 *   h          input line
 *
 * The history is a ring buffer of HISTORY_MAX messages. Scrolling is
 * counted in screen rows, so wrapped messages scroll smoothly and every
 * stored message can be reached regardless of window height. Every row
 * is drawn with explicit cursor positioning and never relies on terminal
 * auto-wrap, so the terminal itself never scrolls underneath us.
 *
 * Every row of a chat message starts with either "name:" or the gutter.
 * Without that, a peer could pad a message so that its second row looks
 * like something you said or like a system notice.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"

#define SENDER_LEN   48
#define MIN_WIDTH    20
#define GUTTER       "| "       /* starts every continuation row of a message */
#define GUTTER_LEN   2U

typedef struct
{
    char            text[HISTORY_MAX][MAX_INPUT_LEN];
    char            sender[HISTORY_MAX][SENDER_LEN];   /* name at the time it was sent */
    MessageType     type[HISTORY_MAX];
    size_t          head;      /* index of the oldest message */
    size_t          count;
    pthread_mutex_t lock;
} MessageBuffer;

static MessageBuffer s_buf;
static size_t s_scroll = 0;     /* rows scrolled back from the newest */
static size_t s_unseen = 0;     /* messages that arrived while scrolled back */
static char   s_peer_name[SENDER_LEN] = "peer";
static bool   s_hold = false;   /* between ui_hold() and ui_release() */
static bool   s_dirty = false;  /* a redraw was asked for meanwhile */

static char   s_input[MAX_INPUT_LEN];
static size_t s_input_len = 0;
static size_t s_cursor = 0;

void ui_init(void)
{
    memset(&s_buf, 0, sizeof(s_buf));
    pthread_mutex_init(&s_buf.lock, NULL);
}

void ui_shutdown(void)
{
    pthread_mutex_destroy(&s_buf.lock);
}

void sanitize_for_display(const char *in, char *out, size_t out_size)
{
    if(out_size == 0)
        return;

    size_t j = 0;
    for(size_t i = 0; in[i] != '\0' && j + 1 < out_size; i++)
    {
        unsigned char c = (unsigned char)in[i];
        if(c == '\n' || c == '\r')
            continue;                       /* layout is ours, not the peer's */
        if(c == '\t')
            c = ' ';                        /* keeps column maths exact */
        out[j++] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
    }
    out[j] = '\0';
}

void ui_set_peer_name(const char *name)
{
    sanitize_for_display(name, s_peer_name, sizeof(s_peer_name));
}

int ui_page_size(void)
{
    int rows = term_height() - 2;
    return rows < 1 ? 1 : rows;
}

static size_t screen_width(void)
{
    int w = term_width();
    return (w < MIN_WIDTH) ? MIN_WIDTH : (size_t)w;
}

/* ---- history access (call with the lock held) ---------------------------- */

static size_t slot(size_t i)
{
    return (s_buf.head + i) % HISTORY_MAX;
}

/* Builds "sender: text" (or just text for system lines). Returns its length
 * and the length of the coloured prefix. */
static size_t format_line(size_t i, char *out, size_t out_size, size_t *prefix_len)
{
    size_t s = slot(i);
    int n;
    if(s_buf.type[s] == MSG_SYSTEM)
    {
        *prefix_len = 0;
        n = snprintf(out, out_size, "%s", s_buf.text[s]);
    }
    else
    {
        *prefix_len = strlen(s_buf.sender[s]) + 1;   /* include ':' */
        n = snprintf(out, out_size, "%s: %s", s_buf.sender[s], s_buf.text[s]);
    }
    if(n < 0)
        return 0;
    return ((size_t)n >= out_size) ? out_size - 1 : (size_t)n;
}

/* Word wrap: how many bytes of s go on a row of `width` columns. *advance
 * is how far to move to the next row (skips the space we broke at). */
static size_t wrap_row(const char *s, size_t len, size_t width, size_t *advance)
{
    if(len <= width)
    {
        *advance = len;
        return len;
    }
    for(size_t i = width; i > width / 2; i--)
    {
        if(s[i] == ' ')
        {
            *advance = i + 1;
            return i;
        }
    }
    *advance = width;           /* no space nearby: hard break */
    return width;
}

/* `gutter` is GUTTER_LEN for chat messages, 0 for system lines. */
static size_t count_rows(const char *s, size_t len, size_t width, size_t gutter)
{
    size_t rows = 0;
    do
    {
        size_t adv;
        (void)wrap_row(s, len, (rows == 0) ? width : width - gutter, &adv);
        s += adv;
        len -= adv;
        rows++;
    } while(len > 0);
    return rows;
}

static size_t gutter_of(size_t i)
{
    return (s_buf.type[slot(i)] == MSG_SYSTEM) ? 0 : GUTTER_LEN;
}

static size_t message_rows(size_t i, size_t width)
{
    char line[SENDER_LEN + MAX_INPUT_LEN + 4];
    size_t prefix_len;
    size_t len = format_line(i, line, sizeof(line), &prefix_len);
    return count_rows(line, len, width, gutter_of(i));
}

/* ---- drawing -------------------------------------------------------------- */

static void draw_row(int row, const char *text, size_t len, size_t colour_len, MessageType type, bool gutter)
{
    term_move_cursor(row, 1);
    fputs("\x1b[2K", stdout);
    if(gutter)
    {
        fputs(type == MSG_SELF ? ANSI_CYAN : ANSI_GREEN, stdout);
        fputs(GUTTER ANSI_RESET, stdout);
    }
    if(colour_len > len)
        colour_len = len;
    if(colour_len > 0)
    {
        fputs(type == MSG_SELF ? ANSI_CYAN : ANSI_GREEN, stdout);
        fwrite(text, 1, colour_len, stdout);
        fputs(ANSI_RESET, stdout);
    }
    fwrite(text + colour_len, 1, len - colour_len, stdout);
}

/* Draws the prompt on the last row and places the cursor. Long input
 * scrolls horizontally instead of wrapping onto the history. */
static void draw_input_line(void)
{
    size_t prompt_len = strlen(PROMPT);
    size_t width = screen_width();
    size_t avail = width - prompt_len - 1;
    size_t start = (s_cursor > avail) ? s_cursor - avail : 0;

    term_move_cursor(term_height(), 1);
    fputs("\x1b[2K" PROMPT, stdout);
    printf("%.*s", (int)avail, s_input + start);
    printf("\x1b[%zuG", prompt_len + (s_cursor - start) + 1);
    fflush(stdout);
}

static void draw_status_line(void)
{
    term_move_cursor(term_height() - 1, 1);
    fputs("\x1b[2K", stdout);
    if(s_scroll == 0)
        return;

    char status[160];
    if(s_unseen > 0)
        snprintf(status, sizeof(status), "-- %zu row(s) up | %zu new below | Esc: jump to latest --",
                 s_scroll, s_unseen);
    else
        snprintf(status, sizeof(status), "-- %zu row(s) up | Down/PgDn: scroll | Esc: jump to latest --",
                 s_scroll);

    /* Never wider than the window, or the terminal would wrap it. */
    printf(ANSI_YELLOW "%.*s" ANSI_RESET, (int)(screen_width() - 1), status);
}

void ui_hold(void)
{
    s_hold = true;
}

void ui_release(void)
{
    s_hold = false;
    if(s_dirty)
        ui_render();
}

void ui_render(void)
{
    if(s_hold)
    {
        s_dirty = true;
        return;
    }
    s_dirty = false;

    pthread_mutex_lock(&s_buf.lock);

    size_t width = screen_width();
    size_t visible = (size_t)ui_page_size();

    size_t total = 0;
    for(size_t i = 0; i < s_buf.count; i++)
        total += message_rows(i, width);

    size_t max_scroll = (total > visible) ? total - visible : 0;
    if(s_scroll > max_scroll)
        s_scroll = max_scroll;
    if(s_scroll == 0)
        s_unseen = 0;

    /* Window of history rows [top, bottom) to show. */
    size_t bottom = total - s_scroll;
    size_t top = (bottom > visible) ? bottom - visible : 0;

    int screen_row = 1;
    size_t row = 0;
    for(size_t i = 0; i < s_buf.count && row < bottom; i++)
    {
        char line[SENDER_LEN + MAX_INPUT_LEN + 4];
        size_t prefix_len;
        size_t len = format_line(i, line, sizeof(line), &prefix_len);

        /* Skip whole messages above the window cheaply. */
        size_t gutter = gutter_of(i);
        size_t rows = count_rows(line, len, width, gutter);
        if(row + rows <= top)
        {
            row += rows;
            continue;
        }

        const char *p = line;
        size_t remaining = len;
        bool first = true;
        do
        {
            size_t adv;
            size_t n = wrap_row(p, remaining, first ? width : width - gutter, &adv);
            if(row >= top && row < bottom)
                draw_row(screen_row++, p, n, first ? prefix_len : 0, s_buf.type[slot(i)],
                         !first && gutter > 0);
            p += adv;
            remaining -= adv;
            first = false;
            row++;
        } while(remaining > 0 && row < bottom);
    }

    /* Blank whatever is left of the history area. */
    for(; screen_row <= (int)visible; screen_row++)
    {
        term_move_cursor(screen_row, 1);
        fputs("\x1b[2K", stdout);
    }

    draw_status_line();
    pthread_mutex_unlock(&s_buf.lock);
    draw_input_line();
}

void ui_add_message(MessageType type, const char *text)
{
    pthread_mutex_lock(&s_buf.lock);

    size_t s;
    if(s_buf.count < HISTORY_MAX)
    {
        s = slot(s_buf.count);
        s_buf.count++;
    }
    else
    {
        s = s_buf.head;                          /* overwrite the oldest */
        s_buf.head = (s_buf.head + 1) % HISTORY_MAX;
    }

    sanitize_for_display(text, s_buf.text[s], sizeof(s_buf.text[s]));
    s_buf.type[s] = type;
    if(type == MSG_SELF)
        snprintf(s_buf.sender[s], sizeof(s_buf.sender[s]), "You");
    else if(type == MSG_PEER)
        snprintf(s_buf.sender[s], sizeof(s_buf.sender[s]), "%s", s_peer_name);
    else
        s_buf.sender[s][0] = '\0';

    /* Reading old messages? Keep the view where it is instead of yanking
     * it to the bottom: push the offset by the rows just added. */
    if(s_scroll > 0)
    {
        s_scroll += message_rows(s_buf.count - 1, screen_width());
        s_unseen++;
    }

    pthread_mutex_unlock(&s_buf.lock);
    ui_render();
}

void ui_system(const char *fmt, ...)
{
    char msg[MAX_INPUT_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    /* Center it for the current width. */
    char centered[MAX_INPUT_LEN];
    size_t len = strlen(msg);
    size_t width = screen_width();
    size_t pad = (width > len) ? (width - len) / 2U : 0;
    if(pad + len >= sizeof(centered))
        pad = (len < sizeof(centered)) ? sizeof(centered) - 1 - len : 0;
    memset(centered, ' ', pad);
    memcpy(centered + pad, msg, len + 1);   /* fits: pad + len < sizeof(centered) */

    ui_add_message(MSG_SYSTEM, centered);
}

void ui_scroll(int rows)
{
    if(rows < 0)
    {
        size_t down = (size_t)(-(long)rows);
        s_scroll = (down > s_scroll) ? 0 : s_scroll - down;
    }
    else
    {
        s_scroll += (size_t)rows;     /* upper bound is clamped in ui_render */
    }
    ui_render();
}

void ui_scroll_to_bottom(void)
{
    s_scroll = 0;
    ui_render();
}

/* ---- input line ----------------------------------------------------------- */

void ui_input_insert(char c)
{
    if(s_input_len + 1 >= sizeof(s_input))
        return;
    memmove(&s_input[s_cursor + 1], &s_input[s_cursor], s_input_len - s_cursor + 1);
    s_input[s_cursor] = c;
    s_cursor++;
    s_input_len++;
    draw_input_line();
}

void ui_input_backspace(void)
{
    if(s_cursor == 0)
        return;
    memmove(&s_input[s_cursor - 1], &s_input[s_cursor], s_input_len - s_cursor + 1);
    s_cursor--;
    s_input_len--;
    draw_input_line();
}

void ui_input_delete(void)
{
    if(s_cursor >= s_input_len)
        return;
    memmove(&s_input[s_cursor], &s_input[s_cursor + 1], s_input_len - s_cursor);
    s_input_len--;
    draw_input_line();
}

void ui_input_move(int delta)
{
    if(delta < 0 && s_cursor > 0)
        s_cursor--;
    else if(delta > 0 && s_cursor < s_input_len)
        s_cursor++;
    draw_input_line();
}

void ui_input_home(void) { s_cursor = 0; draw_input_line(); }
void ui_input_end(void)  { s_cursor = s_input_len; draw_input_line(); }

void ui_input_take(char *out, size_t out_size)
{
    snprintf(out, out_size, "%s", s_input);
    memset(s_input, 0, sizeof(s_input));
    s_input_len = 0;
    s_cursor = 0;
    draw_input_line();
}

/* ---- screen lifecycle ----------------------------------------------------- */

void ui_enter_screen(void)
{
    /* Alternate screen: the chat gets its own buffer, so it doesn't spill
     * into the terminal's scrollback and the shell is restored on exit.
     * ?1007h ("alternate scroll") makes the mouse wheel send Up/Down here
     * on terminals that support it, which scrolls our history. */
    fputs("\x1b[?1049h\x1b[?1007h\x1b[H\x1b[2J", stdout);
    fflush(stdout);
}

void ui_exit_screen(const char *final_message)
{
    term_restore_state();
    fputs("\x1b[?1007l\x1b[?1049l", stdout);
    if(final_message != NULL)
        printf("%s\n", final_message);
    fflush(stdout);
}
