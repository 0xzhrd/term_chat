/* session.h : server/client entry points and the shared chat loop. */
#ifndef TERM_CHAT_SESSION_H
#define TERM_CHAT_SESSION_H

#include "common.h"
#include "conn.h"

typedef enum
{
    SESSION_PEER_LEFT,     /* the peer said goodbye */
    SESSION_LOST,          /* connection broke, or was cut, without a goodbye */
    SESSION_BAD_PEER,      /* a record was forged, corrupted or against the protocol */
    SESSION_USER_QUIT,     /* local user typed ::quit */
    SESSION_INTERRUPTED,   /* SIGINT / SIGTERM / SIGHUP / SIGQUIT */
    SESSION_ERROR
} SessionEnd;

/* Runs the interactive chat on an authenticated connection until it ends.
 * Always closes the connection and wipes its keys. */
SessionEnd chat_session(Conn *c);

int run_server(const char *port);                     /* server.c */
int run_client(const char *host, const char *port);   /* client.c */

#endif /* TERM_CHAT_SESSION_H */
