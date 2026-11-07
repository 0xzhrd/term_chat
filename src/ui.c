/* ui.c : message history, rendering and the input line. */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ui.h"

typedef struct
{
    char            text[MAX_MESSAGES][MAX_INPUT_LEN];
    MessageType     type[MAX_MESSAGES];
    int             count;
    pthread_mutex_t lock;
} MessageBuffer;

static MessageBuffer s_buf;
static int    s_scroll = 0;            /* lines scrolled back from the newest */
static char   s_peer_name[64] = "peer";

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
        out[j++] = ((c >= 0x20 && c <= 0x7E) || c == '\t') ? (char)c : '?';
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

/* Draws the prompt on the last row and places the cursor. Long input
 * scrolls horizontally instead of wrapping onto the history. */
static void draw_input_line(void)
{
    size_t prompt_len = strlen(PROMPT);
    int width = term_width();
    size_t avail = (width > (int)prompt_len + 1) ? (size_t)width - prompt_len - 1 : 1;
    size_t start = (s_cursor > avail) ? s_cursor - avail : 0;

    term_move_cursor(term_height(), 1);
    fputs("\x1b[2K" PROMPT, stdout);
    printf("%.*s", (int)avail, s_input + start);
    printf("\x1b[%zuG", prompt_len + (s_cursor - start) + 1);
    fflush(stdout);
}

void ui_render(void)
{
    pthread_mutex_lock(&s_buf.lock);

    int visible = ui_page_size();
    int max_scroll = s_buf.count - visible;
    if(max_scroll < 0)
        max_scroll = 0;
    if(s_scroll > max_scroll)
        s_scroll = max_scroll;
    if(s_scroll < 0)
        s_scroll = 0;

    int end = s_buf.count - s_scroll;
    int start = end - visible;
    if(start < 0)
        start = 0;

    fputs("\x1b[2J\x1b[H", stdout);
    for(int i = start; i < end; i++)
    {
        switch(s_buf.type[i])
        {
            case MSG_SELF:
                printf(ANSI_CYAN "You:" ANSI_RESET " %s\n", s_buf.text[i]);
                break;
            case MSG_PEER:
                printf(ANSI_GREEN "%s:" ANSI_RESET " %s\n", s_peer_name, s_buf.text[i]);
                break;
            case MSG_SYSTEM:
                printf("%s\n", s_buf.text[i]);
                break;
        }
    }

    if(s_scroll > 0)
    {
        term_move_cursor(term_height() - 1, 1);
        printf(ANSI_YELLOW "-- %d older line(s) shown, Down/PgDn to return --" ANSI_RESET, s_scroll);
    }

    pthread_mutex_unlock(&s_buf.lock);
    draw_input_line();
}

void ui_add_message(MessageType type, const char *text)
{
    char safe[MAX_INPUT_LEN];
    sanitize_for_display(text, safe, sizeof(safe));

    pthread_mutex_lock(&s_buf.lock);
    if(s_buf.count >= MAX_MESSAGES)
    {
        memmove(s_buf.text[0], s_buf.text[1], sizeof(s_buf.text[0]) * (MAX_MESSAGES - 1));
        memmove(&s_buf.type[0], &s_buf.type[1], sizeof(s_buf.type[0]) * (MAX_MESSAGES - 1));
        s_buf.count = MAX_MESSAGES - 1;
    }
    memcpy(s_buf.text[s_buf.count], safe, sizeof(safe));
    s_buf.type[s_buf.count] = type;
    s_buf.count++;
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
    size_t pad = 0;
    if((size_t)term_width() > len)
        pad = ((size_t)term_width() - len) / 2U;
    if(pad + len >= sizeof(centered))
        pad = (len < sizeof(centered)) ? sizeof(centered) - 1 - len : 0;
    memset(centered, ' ', pad);
    memcpy(centered + pad, msg, len + 1);   /* fits: pad + len < sizeof(centered) */

    ui_add_message(MSG_SYSTEM, centered);
}

void ui_scroll(int lines)
{
    s_scroll += lines;
    ui_render();   /* clamps */
}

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

void ui_exit_screen(const char *final_message)
{
    term_restore_state();
    term_clear_screen();
    if(final_message != NULL)
        printf("%s\n", final_message);
    fflush(stdout);
}
