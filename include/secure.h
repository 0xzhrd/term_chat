/* secure.h : passphrase handling and the authenticated handshake. */
#ifndef TERM_CHAT_SECURE_H
#define TERM_CHAT_SECURE_H

#include <stdbool.h>

#include "common.h"
#include "conn.h"

/* 127 keeps every CPace length prefix in one byte (see cpace.h). */
#define PASSPHRASE_MIN 12
#define PASSPHRASE_MAX 127

typedef enum
{
    HS_OK = 0,
    HS_WRONG_PASSPHRASE,
    HS_NOT_TERM_CHAT,    /* unexpected bytes: other program or other version */
    HS_TIMEOUT,
    HS_CLOSED,
    HS_INTERRUPTED,
    HS_NO_RANDOM         /* the OS could not supply random bytes */
} HandshakeResult;

/* Asks for the shared passphrase on the terminal, without echo. With
 * `confirm`, asks twice. Returns 0 on success. */
int passphrase_prompt(char out[PASSPHRASE_MAX + 1], bool confirm);

/* Prints a new random passphrase (100 bits). Returns a process exit code. */
int passphrase_generate(void);

/* Proves to each side that the other knows the passphrase, without revealing
 * anything about it, and derives fresh session keys. On HS_OK, *c is ready.
 * On any other result the caller closes the socket. */
HandshakeResult handshake(Conn *c, int sock, bool is_client, const char *passphrase);

#endif /* TERM_CHAT_SECURE_H */
