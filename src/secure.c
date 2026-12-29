/* secure.c : passphrase handling and the authenticated handshake.
 *
 *   server                                            client
 *     magic | random_s                  ------------>
 *                                       <------------ magic | random_c | Ya
 *     Yb | Tb                           ------------>
 *                                       <------------ Ta
 *
 * sid = random_s | random_c, so every session is unique even if one side
 * misbehaves. Ya, Yb are CPace shares (cpace.h); Ta, Tb are confirmation tags
 * that only a holder of the passphrase can compute. Nothing sent here lets an
 * eavesdropper or an impostor test a passphrase guess offline.
 */
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#include "cpace.h"
#include "monocypher-ed25519.h"
#include "net.h"
#include "secure.h"
#include "ui.h"

#define MAGIC_LEN  8
#define RANDOM_LEN 16
#define SID_LEN    (2 * RANDOM_LEN)

/* The last byte is the protocol version. Changing the protocol in any way
 * means changing it here and in CHANNEL_ID, which the key depends on. */
static const uint8_t MAGIC[MAGIC_LEN] = {'T', 'R', 'M', 'C', 'H', 'A', 'T', 2};
static const char CHANNEL_ID[]  = "term_chat/2";
static const char ROLE_CLIENT[] = "client";
static const char ROLE_SERVER[] = "server";

static Bytes bytes_of(const char *s)
{
    Bytes b = {(const uint8_t *)s, strlen(s)};
    return b;
}

static HandshakeResult net_error(NetResult r)
{
    switch(r)
    {
        case NET_TIMEOUT:     return HS_TIMEOUT;
        case NET_INTERRUPTED: return HS_INTERRUPTED;
        case NET_CLOSED:
        case NET_OK:          break;
    }
    return HS_CLOSED;
}

/* ---- passphrase ----------------------------------------------------------- */

static int check_passphrase(const char *p)
{
    size_t len = strlen(p);
    if(len < PASSPHRASE_MIN)
    {
        fprintf(stderr, "Too short: use at least %d characters. './chat passphrase' makes a strong one.\n",
                PASSPHRASE_MIN);
        return -1;
    }
    for(size_t i = 0; i < len; i++)
    {
        /* The same accented letter can be different bytes on macOS and
         * Linux, which would look like a wrong passphrase. */
        if(p[i] < 0x20 || p[i] > 0x7e)
        {
            fprintf(stderr, "Use only letters, digits, spaces and symbols found on a US keyboard.\n");
            return -1;
        }
    }
    return 0;
}

int passphrase_prompt(char out[PASSPHRASE_MAX + 1], bool confirm)
{
    char again[PASSPHRASE_MAX + 1];
    int rc = -1;

    if(term_read_secret(confirm ? "Choose a passphrase: " : "Passphrase: ", out, PASSPHRASE_MAX + 1) == 0 &&
       check_passphrase(out) == 0)
    {
        if(!confirm)
            rc = 0;
        else if(term_read_secret("Repeat it: ", again, sizeof(again)) == 0)
        {
            rc = strcmp(out, again) == 0 ? 0 : -1;
            if(rc != 0)
                fprintf(stderr, "The two passphrases differ.\n");
        }
    }
    crypto_wipe(again, sizeof(again));
    if(rc != 0)
        crypto_wipe(out, PASSPHRASE_MAX + 1);
    return rc;
}

int passphrase_generate(void)
{
    /* 32 symbols, no i/l/o/u: 5 bits each, and hard to misread. */
    static const char ALPHABET[] = "0123456789abcdefghjkmnpqrstvwxyz";
    uint8_t rnd[20];
    if(getentropy(rnd, sizeof(rnd)) != 0)
    {
        perror("getentropy");
        return 1;
    }
    for(size_t i = 0; i < sizeof(rnd); i++)
    {
        if(i > 0 && i % 5 == 0)
            putchar('-');
        putchar(ALPHABET[rnd[i] & 31]);
    }
    putchar('\n');
    crypto_wipe(rnd, sizeof(rnd));
    return 0;
}

/* ---- handshake ------------------------------------------------------------ */

/* Everything secret, in one place so it can be wiped in one call. */
typedef struct
{
    uint8_t scalar[32];
    uint8_t generator[32];
    uint8_t isk[64];
    uint8_t keys[64];      /* client->server key | server->client key */
    uint8_t tag_own[64];
    uint8_t tag_peer[64];
} Secrets;

static HandshakeResult run_handshake(Conn *c, int sock, bool is_client, const char *passphrase, Secrets *s)
{
    int64_t deadline = now_ms() + (is_client ? CLIENT_HANDSHAKE_MS : SERVER_HANDSHAKE_MS);
    NetResult net;

    uint8_t own_random[RANDOM_LEN];
    if(getentropy(own_random, sizeof(own_random)) != 0 || getentropy(s->scalar, sizeof(s->scalar)) != 0)
        return HS_NO_RANDOM;

    uint8_t sid[SID_LEN];           /* random_s | random_c */
    uint8_t ya[32], yb[32];         /* client share, server share */
    uint8_t msg[MAGIC_LEN + RANDOM_LEN + 32];
    Bytes b_sid = {sid, sizeof(sid)};
    Bytes b_client = bytes_of(ROLE_CLIENT);
    Bytes b_server = bytes_of(ROLE_SERVER);

    /* 1. server -> client: magic | random_s */
    if(is_client)
    {
        if((net = net_read_full(sock, msg, MAGIC_LEN + RANDOM_LEN, deadline)) != NET_OK)
            return net_error(net);
        if(memcmp(msg, MAGIC, MAGIC_LEN) != 0)
            return HS_NOT_TERM_CHAT;
        memcpy(sid, msg + MAGIC_LEN, RANDOM_LEN);
        memcpy(sid + RANDOM_LEN, own_random, RANDOM_LEN);
    }
    else
    {
        memcpy(msg, MAGIC, MAGIC_LEN);
        memcpy(msg + MAGIC_LEN, own_random, RANDOM_LEN);
        if((net = net_write_full(sock, msg, MAGIC_LEN + RANDOM_LEN, deadline)) != NET_OK)
            return net_error(net);
        memcpy(sid, own_random, RANDOM_LEN);
    }

    /* 2. client -> server: magic | random_c | Ya */
    if(!is_client)
    {
        if((net = net_read_full(sock, msg, sizeof(msg), deadline)) != NET_OK)
            return net_error(net);
        if(memcmp(msg, MAGIC, MAGIC_LEN) != 0)
            return HS_NOT_TERM_CHAT;
        memcpy(sid + RANDOM_LEN, msg + MAGIC_LEN, RANDOM_LEN);
        memcpy(ya, msg + MAGIC_LEN + RANDOM_LEN, 32);
    }

    cpace_generator(s->generator, bytes_of(passphrase), bytes_of(CHANNEL_ID), b_sid);
    crypto_x25519(is_client ? ya : yb, s->scalar, s->generator);

    if(is_client)
    {
        memcpy(msg, MAGIC, MAGIC_LEN);
        memcpy(msg + MAGIC_LEN, own_random, RANDOM_LEN);
        memcpy(msg + MAGIC_LEN + RANDOM_LEN, ya, 32);
        if((net = net_write_full(sock, msg, sizeof(msg), deadline)) != NET_OK)
            return net_error(net);
        if((net = net_read_full(sock, yb, sizeof(yb), deadline)) != NET_OK)
            return net_error(net);
    }

    if(cpace_isk(s->isk, s->scalar, is_client ? yb : ya, b_sid, ya, b_client, yb, b_server) != 0)
        return HS_NOT_TERM_CHAT;    /* low-order share: never sent by an honest peer */
    cpace_tag(is_client ? s->tag_own : s->tag_peer, s->isk, b_sid, ya, b_client);
    cpace_tag(is_client ? s->tag_peer : s->tag_own, s->isk, b_sid, yb, b_server);

    /* 3. server -> client: Yb | Tb      4. client -> server: Ta */
    uint8_t tag[64];
    if(is_client)
    {
        if((net = net_read_full(sock, tag, sizeof(tag), deadline)) != NET_OK)
            return net_error(net);
        if(crypto_verify64(tag, s->tag_peer) != 0)
            return HS_WRONG_PASSPHRASE;
        if((net = net_write_full(sock, s->tag_own, sizeof(s->tag_own), deadline)) != NET_OK)
            return net_error(net);
    }
    else
    {
        uint8_t reply[32 + 64];
        memcpy(reply, yb, 32);
        memcpy(reply + 32, s->tag_own, 64);
        if((net = net_write_full(sock, reply, sizeof(reply), deadline)) != NET_OK)
            return net_error(net);

        /* From here on the peer has seen Tb and can check one guess, so a
         * silent exit counts as a wrong passphrase, or it would be free. */
        net = net_read_full(sock, tag, sizeof(tag), deadline);
        if(net == NET_INTERRUPTED)
            return HS_INTERRUPTED;
        if(net != NET_OK || crypto_verify64(tag, s->tag_peer) != 0)
            return HS_WRONG_PASSPHRASE;
    }

    static const char INFO[] = "term_chat/2 record keys";
    crypto_sha512_hkdf(s->keys, sizeof(s->keys), s->isk, sizeof(s->isk), sid, sizeof(sid),
                       (const uint8_t *)INFO, strlen(INFO));
    const uint8_t *client_key = s->keys;
    const uint8_t *server_key = s->keys + 32;
    conn_init(c, sock, is_client ? client_key : server_key, is_client ? server_key : client_key);
    return HS_OK;
}

HandshakeResult handshake(Conn *c, int sock, bool is_client, const char *passphrase)
{
    Secrets s;
    memset(&s, 0, sizeof(s));
    HandshakeResult r = run_handshake(c, sock, is_client, passphrase, &s);
    crypto_wipe(&s, sizeof(s));
    return r;
}
