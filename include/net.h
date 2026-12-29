/* net.h : socket setup and blocking-with-deadline I/O for the handshake. */
#ifndef TERM_CHAT_NET_H
#define TERM_CHAT_NET_H

#include "common.h"

int     parse_port(const char *s, uint16_t *out_port);

/* Returns a listening, non-blocking IPv4 socket bound to all interfaces,
 * or -1 (errno set). */
int     net_listen(uint16_t port);

/* Resolves host (IPv4/IPv6 literal or hostname) and connects.
 * Writes the numeric peer address into peer. Prints its own errors. */
int     net_connect(const char *host, const char *port, char *peer, size_t peer_size);

/* Makes a connected socket non-blocking and turns Nagle's algorithm off. */
int     net_prepare(int sock);

/* Milliseconds on a clock that never jumps. */
int64_t now_ms(void);

typedef enum
{
    NET_OK = 0,
    NET_TIMEOUT,     /* deadline (a now_ms() value) passed */
    NET_CLOSED,      /* peer closed, or socket error */
    NET_INTERRUPTED  /* Ctrl+C */
} NetResult;

/* Transfer exactly `length` bytes on a non-blocking socket, or fail. The
 * deadline covers the whole call, so a peer cannot extend it by dripping. */
NetResult net_read_full(int sock, void *buffer, size_t length, int64_t deadline);
NetResult net_write_full(int sock, const void *buffer, size_t length, int64_t deadline);

#endif /* TERM_CHAT_NET_H */
