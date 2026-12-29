/* conn.h : the encrypted record layer.
 *
 * After the handshake everything travels in records:
 *
 *   uint32 length (big endian) | 16-byte tag | encrypted( uint8 type | payload )
 *
 * `length` counts the encrypted part and is itself authenticated. Each
 * direction has its own key, and the key is replaced after every record, so
 * a record that is altered, replayed, dropped or reordered fails to decrypt.
 *
 * All I/O is non-blocking: conn_send() only queues, conn_flush() writes.
 */
#ifndef TERM_CHAT_CONN_H
#define TERM_CHAT_CONN_H

#include <stdbool.h>

#include "common.h"
#include "monocypher.h"

typedef enum
{
    REC_TEXT        = 1,   /* chat line, 1..MAX_INPUT_LEN-1 bytes */
    REC_PING        = 2,   /* keepalive, empty, never answered */
    REC_BYE         = 3,   /* empty: the peer is leaving on purpose */
    /* file sender -> receiver */
    REC_FILE_OFFER  = 10,  /* uint32 id | uint32 size | name */
    REC_FILE_DATA   = 11,  /* uint32 id | 1..FILE_CHUNK bytes */
    REC_FILE_CANCEL = 12,  /* uint32 id */
    /* file receiver -> sender */
    REC_FILE_ACCEPT = 20,  /* uint32 id */
    REC_FILE_REJECT = 21,  /* uint32 id: declined, or stopped half-way */
    REC_FILE_DONE   = 22   /* uint32 id: all bytes are on disk */
} RecordType;

#define FILE_CHUNK    16384
#define REC_MAX_PLAIN (1 + 4 + FILE_CHUNK)             /* type | id | data */
#define REC_OVERHEAD  (4 + 16)                         /* length | tag */
#define REC_MAX_WIRE  (REC_OVERHEAD + REC_MAX_PLAIN)

typedef struct
{
    int             sock;
    crypto_aead_ctx tx;
    crypto_aead_ctx rx;
    bool            broken;                  /* output queue overflowed */
    int64_t         last_rx_ms;              /* last record that authenticated */
    int64_t         last_tx_ms;
    size_t          in_off, in_len;
    size_t          out_off, out_len;
    uint8_t         in[2 * REC_MAX_WIRE];
    uint8_t         out[4 * REC_MAX_WIRE];
    uint8_t         plain[REC_MAX_PLAIN];    /* the record conn_next() returned */
} Conn;

typedef enum
{
    NEXT_NONE,     /* no complete record yet */
    NEXT_RECORD,
    NEXT_BAD       /* forged, corrupted or malformed: drop the connection */
} NextResult;

void conn_init(Conn *c, int sock, const uint8_t tx_key[32], const uint8_t rx_key[32]);

/* Encrypts and queues type | head | body. If the queue is full the peer has
 * stopped reading; the connection is then marked broken. */
void conn_send(Conn *c, RecordType type, const void *head, size_t head_len,
               const void *body, size_t body_len);

bool conn_has_output(const Conn *c);
bool conn_flush(Conn *c);                    /* false: connection lost */
bool conn_fill(Conn *c);                     /* false: connection lost or closed */

/* Decrypts the next complete record. *payload is valid until the next call. */
NextResult conn_next(Conn *c, uint8_t *type, const uint8_t **payload, size_t *len);

/* Sends what is queued (briefly), closes the socket and wipes the keys. */
void conn_close(Conn *c);

static inline void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline uint32_t get_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

#endif /* TERM_CHAT_CONN_H */
