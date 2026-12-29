/* cpace.c : CPACE-X25519-SHA512 (see cpace.h). Section names refer to
 * draft-irtf-cfrg-cpace-21. The field and hash arithmetic is Monocypher's. */
#include <string.h>

#include "cpace.h"
#include "monocypher-ed25519.h"
#include "monocypher.h"

#define SHA512_BLOCK 128    /* H.s_in_bytes */

static const char DSI[]     = "CPace255";
static const char DSI_ISK[] = "CPace255_ISK";
static const char DSI_MAC[] = "CPaceMac";

/* prepend_len(): length prefix (LEB128, one byte because len < 128) + data. */
static void hash_lv(crypto_sha512_ctx *h, const void *data, size_t len)
{
    uint8_t prefix = (uint8_t)len;
    crypto_sha512_update(h, &prefix, 1);
    if(len > 0)
        crypto_sha512_update(h, (const uint8_t *)data, len);
}

/* map_to_curve_elligator2(decodeUCoordinate(hash)).
 *
 * The draft uses 255 bits of the hash as the field element r; Monocypher's
 * map reads only 254. The map depends on r^2 alone, so r and p - r land on
 * the same point, and one of the two is always below 2^254. Pick that one,
 * without branching on secret data. */
static void map_to_curve(uint8_t point[32], const uint8_t hash[32])
{
    uint8_t r[32];
    uint8_t neg[32];
    memcpy(r, hash, 32);
    r[31] &= 0x7f;

    /* neg = p - r, with p = 2^255 - 19 (little endian: ed ff .. ff 7f) */
    unsigned borrow = 0;
    for(unsigned i = 0; i < 32; i++)
    {
        unsigned p_byte = (i == 0) ? 0xedu : (i == 31) ? 0x7fu : 0xffu;
        unsigned diff = p_byte - r[i] - borrow;
        neg[i] = (uint8_t)(diff & 0xffu);
        borrow = (diff >> 8) & 1u;
    }

    /* All ones or zero. Volatile, or clang notices there are only two cases
     * and turns the selection below into a branch on secret data. */
    volatile unsigned take_neg = 0u - ((unsigned)(r[31] >> 6) & 1u);
    for(unsigned i = 0; i < 32; i++)
        r[i] = (uint8_t)((r[i] & ~take_neg) | (neg[i] & take_neg));

    crypto_elligator_map(point, r);
    crypto_wipe(r, sizeof(r));
    crypto_wipe(neg, sizeof(neg));
}

void cpace_generator(uint8_t g[32], Bytes prs, Bytes ci, Bytes sid)
{
    static const uint8_t zeros[SHA512_BLOCK] = {0};

    /* The padding makes DSI + PRS fill the first hash block, so the time to
     * hash does not depend on the passphrase length. */
    size_t used = (1 + prs.len) + (1 + strlen(DSI)) + 1;
    size_t pad = (used < SHA512_BLOCK) ? SHA512_BLOCK - used : 0;

    uint8_t digest[64];
    crypto_sha512_ctx h;
    crypto_sha512_init(&h);
    hash_lv(&h, DSI, strlen(DSI));
    hash_lv(&h, prs.data, prs.len);
    hash_lv(&h, zeros, pad);
    hash_lv(&h, ci.data, ci.len);
    hash_lv(&h, sid.data, sid.len);
    crypto_sha512_final(&h, digest);

    map_to_curve(g, digest);
    crypto_wipe(digest, sizeof(digest));
}

int cpace_isk(uint8_t isk[64], const uint8_t secret[32], const uint8_t peer_share[32],
              Bytes sid, const uint8_t ya[32], Bytes ada, const uint8_t yb[32], Bytes adb)
{
    static const uint8_t neutral[32] = {0};

    uint8_t k[32];
    crypto_x25519(k, secret, peer_share);
    if(crypto_verify32(k, neutral) == 0)
        return -1;              /* low-order share: K would not depend on us */

    crypto_sha512_ctx h;
    crypto_sha512_init(&h);
    hash_lv(&h, DSI_ISK, strlen(DSI_ISK));
    hash_lv(&h, sid.data, sid.len);
    hash_lv(&h, k, sizeof(k));
    /* transcript_ir(Ya, ADa, Yb, ADb) */
    hash_lv(&h, ya, 32);
    hash_lv(&h, ada.data, ada.len);
    hash_lv(&h, yb, 32);
    hash_lv(&h, adb.data, adb.len);
    crypto_sha512_final(&h, isk);

    crypto_wipe(k, sizeof(k));
    return 0;
}

void cpace_tag(uint8_t tag[64], const uint8_t isk[64], Bytes sid, const uint8_t share[32], Bytes ad)
{
    /* mac_key = H("CPaceMac" || sid || ISK) */
    uint8_t mac_key[64];
    crypto_sha512_ctx h;
    crypto_sha512_init(&h);
    crypto_sha512_update(&h, (const uint8_t *)DSI_MAC, strlen(DSI_MAC));
    crypto_sha512_update(&h, sid.data, sid.len);
    crypto_sha512_update(&h, isk, 64);
    crypto_sha512_final(&h, mac_key);

    /* tag = HMAC(mac_key, lv_cat(share, ad)) */
    uint8_t share_prefix = 32;
    uint8_t ad_prefix = (uint8_t)ad.len;
    crypto_sha512_hmac_ctx m;
    crypto_sha512_hmac_init(&m, mac_key, sizeof(mac_key));
    crypto_sha512_hmac_update(&m, &share_prefix, 1);
    crypto_sha512_hmac_update(&m, share, 32);
    crypto_sha512_hmac_update(&m, &ad_prefix, 1);
    crypto_sha512_hmac_update(&m, ad.data, ad.len);
    crypto_sha512_hmac_final(&m, tag);

    crypto_wipe(mac_key, sizeof(mac_key));
}
