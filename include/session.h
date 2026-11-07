/* session.h : server/client entry points and the shared chat loop. */
#ifndef TERM_CHAT_SESSION_H
#define TERM_CHAT_SESSION_H

#include "common.h"

typedef enum
{
    SESSION_PEER_LEFT,     /* peer closed the connection or it broke */
    SESSION_USER_QUIT,     /* local user typed ::quit */
    SESSION_INTERRUPTED,   /* SIGINT / SIGTERM / SIGHUP */
    SESSION_ERROR
} SessionEnd;

/* Runs the interactive chat on a connected socket until it ends. */
SessionEnd chat_session(int sock);

int run_server(const char *port);                     /* server.c */
int run_client(const char *host, const char *port);   /* client.c */

#endif /* TERM_CHAT_SESSION_H */
