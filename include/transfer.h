/* transfer.h : file transfer over an established connection.
 *
 * Transfers are state machines driven by the chat loop, so chatting goes on
 * while files move, in both directions at once. Nothing is written to disk
 * until the local user accepts.
 *
 *   sender                          receiver
 *     OFFER(id, size, name)  --->
 *                            <---   ACCEPT(id)  or  REJECT(id)
 *     DATA(id) ...           --->
 *                            <---   DONE(id)
 *
 * The sender can stop with CANCEL(id), the receiver with REJECT(id). Records
 * about a transfer that just ended may still be under way, so those with the
 * latest id are ignored. Anything else unexpected is a protocol violation.
 */
#ifndef TERM_CHAT_TRANSFER_H
#define TERM_CHAT_TRANSFER_H

#include <stdbool.h>

#include "common.h"
#include "conn.h"

/* Leaves room for "_999" and stays below the 255-byte file name limit. */
#define SAFE_NAME_MAX 180

typedef enum { OUT_IDLE, OUT_OFFERED, OUT_SENDING, OUT_SENT } OutState;
typedef enum { IN_IDLE, IN_ASKING, IN_RECEIVING } InState;

typedef struct
{
    struct
    {
        OutState state;
        uint32_t id;                          /* of the current or latest offer */
        uint32_t size, sent;
        int      fd;
        char     name[SAFE_NAME_MAX + 1];     /* for display */
    } out;
    struct
    {
        InState  state;
        uint32_t id;
        uint32_t size, received;
        int      fd;
        int      dir_fd;
        char     name[SAFE_NAME_MAX + 1];     /* sanitized */
        char     saved_as[SAFE_NAME_MAX + 8]; /* name actually used in DOWNLOAD_DIR */
    } in;
} Transfer;

void transfer_init(Transfer *t);

/* The connection is gone: close files and delete an incomplete download. */
void transfer_shutdown(Transfer *t);

/* The user's commands. */
void transfer_send(Transfer *t, Conn *c, const char *args);
void transfer_accept(Transfer *t, Conn *c);
void transfer_reject(Transfer *t, Conn *c);
void transfer_cancel(Transfer *t, Conn *c);

/* Handles one REC_FILE_* record. Returns false on a protocol violation. */
bool transfer_on_record(Transfer *t, Conn *c, uint8_t type, const uint8_t *payload, size_t len);

/* Queues the next piece of an outgoing file once the previous one is sent. */
void transfer_pump(Transfer *t, Conn *c);

/* Turns the argument of "::send" into a path: trims whitespace, undoes shell
 * quoting, expands a leading "~/". Returns 0 on success. */
int transfer_parse_path(const char *args, char *out, size_t out_size);

/* Reduces an untrusted name to a safe basename ([A-Za-z0-9._-]). Returns 0 on success. */
int sanitize_filename(const char *in, char *out, size_t out_size);

#endif /* TERM_CHAT_TRANSFER_H */
