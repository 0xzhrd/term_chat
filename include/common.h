/* common.h : shared limits and process-wide state for term_chat.
 *
 * Platform feature-test macros (_POSIX_C_SOURCE, _DARWIN_C_SOURCE, ...)
 * are supplied by the Makefile so every translation unit sees the same
 * view of the system headers on macOS, Linux and WSL.
 */
#ifndef TERM_CHAT_COMMON_H
#define TERM_CHAT_COMMON_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Sizes and limits. MAX_INPUT_LEN is deliberately not called MAX_INPUT:
 * <limits.h> already defines MAX_INPUT on both Linux and macOS. */
#define HISTORY_MAX         1000   /* messages kept for scrollback */
#define MAX_INPUT_LEN       250
#define MAX_FILE_SIZE       (50L * 1024L * 1024L)   /* 50 MB */
#define MAX_PORT            65535
#define MAX_PENDING         5
#define PATH_BUF            512

/* Timeouts */
#define SELECT_TIMEOUT_US   50000
#define SERVER_HANDSHAKE_MS 5000    /* a connection must log in within this */
#define CLIENT_HANDSHAKE_MS 15000   /* longer: the server may be busy or backing off */
#define KEEPALIVE_MS        15000   /* send a PING after this much silence */
#define PEER_TIMEOUT_MS     45000   /* nothing at all for this long: peer is gone */

#define DOWNLOAD_DIR        "downloads"

/* printf-style format checking where the compiler supports it */
#if defined(__GNUC__) || defined(__clang__)
#define PRINTF_LIKE(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define PRINTF_LIKE(fmt_idx, arg_idx)
#endif

/* Set from the signal handler in main.c */
extern volatile sig_atomic_t g_running;
extern volatile sig_atomic_t g_terminal_resized;

#endif /* TERM_CHAT_COMMON_H */
