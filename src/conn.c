/* conn.c : encrypted, framed, non-blocking connection (see conn.h). */
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "conn.h"
#include "net.h"

#define CLOSE_WAIT_MS 500

void conn_init(Conn *c, int sock, const uint8_t tx_key[32], const uint8_t rx_key[32])
{
    /* A fixed nonce is fine: both keys are fresh for this session and this
     * direction, and Monocypher replaces them after every record. */
    static const uint8_t nonce[24] = {0};

    memset(c, 0, sizeof(*c));
    c->sock = sock;
    crypto_aead_init_x(&c->tx, tx_key, nonce);
    crypto_aead_init_x(&c->rx, rx_key, nonce);
    c->last_rx_ms = now_ms();
    c->last_tx_ms = c->last_rx_ms;
}

void conn_send(Conn *c, RecordType type, const void *head, size_t head_len,
               const void *body, size_t body_len)
{
    size_t plain_len = 1 + head_len + body_len;
    size_t wire_len = REC_OVERHEAD + plain_len;

    if(c->broken)
        return;
    if(c->out_off > 0)
    {
        memmove(c->out, c->out + c->out_off, c->out_len - c->out_off);
        c->out_len -= c->out_off;
        c->out_off = 0;
    }
    if(plain_len > REC_MAX_PLAIN || wire_len > sizeof(c->out) - c->out_len)
    {
        c->broken = true;
        return;
    }

    /* Build the plaintext in place, then encrypt it over itself. */
    uint8_t *wire = c->out + c->out_len;
    uint8_t *text = wire + REC_OVERHEAD;
    put_u32(wire, (uint32_t)plain_len);
    text[0] = (uint8_t)type;
    if(head_len > 0)
        memcpy(text + 1, head, head_len);
    if(body_len > 0)
        memcpy(text + 1 + head_len, body, body_len);
    crypto_aead_write(&c->tx, text, wire + 4, wire, 4, text, plain_len);

    c->out_len += wire_len;
    c->last_tx_ms = now_ms();
}

bool conn_has_output(const Conn *c)
{
    return c->out_off < c->out_len;
}

bool conn_flush(Conn *c)
{
    while(conn_has_output(c))
    {
        ssize_t n = send(c->sock, c->out + c->out_off, c->out_len - c->out_off, 0);
        if(n < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
        c->out_off += (size_t)n;
    }
    return true;
}

bool conn_fill(Conn *c)
{
    /* conn_next() has consumed every complete record, so what is left is
     * shorter than one record and there is always room for more. */
    memmove(c->in, c->in + c->in_off, c->in_len - c->in_off);
    c->in_len -= c->in_off;
    c->in_off = 0;

    ssize_t n = recv(c->sock, c->in + c->in_len, sizeof(c->in) - c->in_len, 0);
    if(n < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    c->in_len += (size_t)n;
    return n > 0;
}

NextResult conn_next(Conn *c, uint8_t *type, const uint8_t **payload, size_t *len)
{
    const uint8_t *wire = c->in + c->in_off;
    size_t have = c->in_len - c->in_off;

    if(have < 4)
        return NEXT_NONE;

    /* The length is not authenticated yet, so check it before trusting it. */
    size_t plain_len = get_u32(wire);
    if(plain_len < 1 || plain_len > REC_MAX_PLAIN)
        return NEXT_BAD;
    if(have < REC_OVERHEAD + plain_len)
        return NEXT_NONE;

    if(crypto_aead_read(&c->rx, c->plain, wire + 4, wire, 4, wire + REC_OVERHEAD, plain_len) != 0)
        return NEXT_BAD;

    c->in_off += REC_OVERHEAD + plain_len;
    c->last_rx_ms = now_ms();
    *type = c->plain[0];
    *payload = c->plain + 1;
    *len = plain_len - 1;
    return NEXT_RECORD;
}

void conn_close(Conn *c)
{
    /* Deliver what is queued, then wait a moment for the peer to close.
     * Closing with unread input makes TCP reset the connection, and a reset
     * can destroy our last message before the peer has read it. */
    int64_t deadline = now_ms() + CLOSE_WAIT_MS;
    bool alive = !c->broken && conn_flush(c);     /* works even after Ctrl+C */
    size_t left = c->out_len - c->out_off;
    if(alive && net_write_full(c->sock, c->out + c->out_off, left, deadline) == NET_OK &&
       shutdown(c->sock, SHUT_WR) == 0)
    {
        while(net_read_full(c->sock, c->plain, 1, deadline) == NET_OK)
            ;
    }
    close(c->sock);
    crypto_wipe(c, sizeof(*c));
    c->sock = -1;
}
