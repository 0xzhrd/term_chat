/* cpace.h : the CPace password-authenticated key exchange (PAKE).
 *
 * Implements suite CPACE-X25519-SHA512 of draft-irtf-cfrg-cpace-21 in the
 * initiator/responder setting. Pure functions, no I/O: tests/crypto_test.c
 * checks them against the test vectors published with the draft.
 *
 * Why a PAKE and not "hash the passphrase and use it as a key": with a plain
 * hash, anyone who records one session (or poses as the server once) can test
 * billions of guesses offline. With CPace nothing on the wire can be tested
 * against a guess. An attacker gets one guess per live connection.
 */
#ifndef TERM_CHAT_CPACE_H
#define TERM_CHAT_CPACE_H

#include <stddef.h>
#include <stdint.h>

/* A read-only byte string. Every string given to CPace here must be shorter
 * than 128 bytes, so that its LEB128 length prefix is exactly one byte. */
typedef struct
{
    const uint8_t *data;
    size_t         len;
} Bytes;

/* g = calculate_generator(H, PRS, CI, sid): a curve point derived from the
 * passphrase. It is secret: whoever knows g can test passphrases offline. */
void cpace_generator(uint8_t g[32], Bytes prs, Bytes ci, Bytes sid);

/* Computes K = X25519(secret, peer_share) and from it the session key ISK.
 * ya/yb are the public shares of initiator and responder, in that order.
 * Returns 0, or -1 if the peer sent a low-order point: the caller MUST abort. */
int  cpace_isk(uint8_t isk[64], const uint8_t secret[32], const uint8_t peer_share[32],
               Bytes sid, const uint8_t ya[32], Bytes ada, const uint8_t yb[32], Bytes adb);

/* Key confirmation tag of the party that sent `share` with associated data `ad`. */
void cpace_tag(uint8_t tag[64], const uint8_t isk[64], Bytes sid, const uint8_t share[32], Bytes ad);

#endif /* TERM_CHAT_CPACE_H */
