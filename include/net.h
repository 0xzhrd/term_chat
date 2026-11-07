/* net.h : socket helpers and the wire protocol constants. */
#ifndef TERM_CHAT_NET_H
#define TERM_CHAT_NET_H

#include "common.h"

/* Wire protocol: chat text is sent raw. A file transfer starts with the
 * offer token, the receiver answers with the ack token, then the sender
 * streams: uint32 size (network order) | uint8 name length | name | data. */
#define PROTO_FILE_OFFER    "FILE_RECV"
#define PROTO_ACK           "ACK"

int     parse_port(const char *s, uint16_t *out_port);

/* Returns a listening IPv4 socket bound to all interfaces, or -1 (errno set). */
int     net_listen(uint16_t port);

/* Resolves host (IPv4/IPv6 literal or hostname) and connects.
 * Writes the numeric peer address into peer. Prints its own errors. */
int     net_connect(const char *host, const char *port, char *peer, size_t peer_size);

ssize_t send_all(int sock, const void *buffer, size_t length);
ssize_t recv_all(int sock, void *buffer, size_t length);

/* Like recv(), but gives up after timeout_sec: returns -1 with
 * errno == ETIMEDOUT in that case. 0 still means the peer closed. */
ssize_t recv_with_timeout(int sock, void *buffer, size_t length, int timeout_sec);

#endif /* TERM_CHAT_NET_H */
