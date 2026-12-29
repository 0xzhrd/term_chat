/* ui.h : terminal control (terminal.c) and the chat screen (ui.c). */
#ifndef TERM_CHAT_UI_H
#define TERM_CHAT_UI_H

#include "common.h"

#define ANSI_GREEN   "\x1b[0;92m"
#define ANSI_CYAN    "\x1b[0;96m"
#define ANSI_RED     "\x1b[1;91m"
#define ANSI_YELLOW  "\x1b[1;33m"
#define ANSI_RESET   "\x1b[0m"

#define PROMPT       "You: "

/* Key codes returned by term_read_key(); plain bytes are returned as-is. */
enum
{
    KEY_NONE = -1,
    KEY_UP = 1000,
    KEY_DOWN,
    KEY_RIGHT,
    KEY_LEFT,
    KEY_HOME,
    KEY_END,
    KEY_DELETE,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_ESC
};

typedef enum
{
    MSG_SYSTEM = 0,
    MSG_SELF   = 1,
    MSG_PEER   = 2
} MessageType;

/* ---- terminal.c ---- */
void term_update_size(void);
int  term_width(void);
int  term_height(void);
void term_save_state(void);
void term_restore_state(void);      /* async-signal-safe */
void term_set_raw_mode(void);
/* Reads one line without echo. Needs term_save_state() first. 0 on success. */
int  term_read_secret(const char *prompt, char *out, size_t out_size);
void term_move_cursor(int row, int col);
int  term_read_key(void);

/* ---- ui.c ---- */
void ui_init(void);
void ui_shutdown(void);
void ui_set_peer_name(const char *name);
void ui_add_message(MessageType type, const char *text);
void ui_system(const char *fmt, ...) PRINTF_LIKE(1, 2);  /* centered system line */
void ui_render(void);
void ui_hold(void);                 /* postpone redrawing until ui_release() */
void ui_release(void);
void ui_scroll(int rows);           /* positive = towards older messages */
void ui_scroll_to_bottom(void);
int  ui_page_size(void);

/* Input line editing */
void ui_input_insert(char c);
void ui_input_backspace(void);
void ui_input_delete(void);
void ui_input_move(int delta);
void ui_input_home(void);
void ui_input_end(void);
void ui_input_take(char *out, size_t out_size);  /* copy + clear */

/* Enters the full-screen UI (alternate screen). */
void ui_enter_screen(void);

/* Leaves the full-screen UI and prints an optional final line. */
void ui_exit_screen(const char *final_message);

void sanitize_for_display(const char *in, char *out, size_t out_size);

#endif /* TERM_CHAT_UI_H */
