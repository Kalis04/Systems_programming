/*
 * chat.h - the chat core: one thread, one poll() loop, shared by the
 * terminal program (chat) and the graphical program (chat-gui).
 */
#ifndef CHAT_H
#define CHAT_H

#include <stdint.h>
#include "discovery.h"

#define CHAT_TCP_PORT 47475

struct chat_opts {
    char nick[NICK_MAX + 1];
    int  port;          /* TCP port to accept connections on            */
    int  port_fixed;    /* 1 if --port was given (no automatic retry)   */
    char recv_dir[256]; /* where received files are saved               */
};

/* Fill opts from the command line. 0 = ok, -1 = bad usage (printed). */
int chat_parse_args(int argc, char **argv, struct chat_opts *o);

/* Run the chat until /quit, SIGINT or the input closes with /quit.
 * input_fd delivers the user's lines: stdin for the terminal program,
 * the read end of a pipe for the GUI. Returns the exit status. */
int chat_run(const struct chat_opts *o, int input_fd);

/* Ask chat_run to stop (safe to call from a signal handler). */
void chat_stop(void);

/* printf-style output through ui_line(). Used by all modules. */
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
