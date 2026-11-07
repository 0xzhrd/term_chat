/* transfer.h : file transfer over an established chat connection. */
#ifndef TERM_CHAT_TRANSFER_H
#define TERM_CHAT_TRANSFER_H

#include "common.h"

typedef enum
{
    TRANSFER_OK = 0,
    TRANSFER_FAILED,     /* transfer failed but the connection is still usable */
    TRANSFER_CONN_LOST   /* connection is broken or out of sync: end the session */
} TransferResult;

/* Extracts the path argument of "::send <path>", trimming whitespace and
 * expanding a leading "~/". Returns 0 on success. */
int transfer_parse_path(const char *args, char *out, size_t out_size);

/* Validates the local file, offers it to the peer and streams it. */
TransferResult transfer_offer_and_send(int sock, const char *path);

/* Called after the peer's offer token arrived: acks, receives into DOWNLOAD_DIR. */
TransferResult transfer_accept_and_receive(int sock);

/* Reduces an untrusted name to a safe basename ([A-Za-z0-9._-]). Returns 0 on success. */
int sanitize_filename(const char *in, char *out, size_t out_size);

#endif /* TERM_CHAT_TRANSFER_H */
