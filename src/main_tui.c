/*
 * main_tui.c - the terminal front end: ./chat
 *
 * Reads the user's lines from stdin and prints the chat to stdout.
 */
#include "chat.h"
#include "ui.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void ui_line(const char *text)
{
    printf("%s\n", text);
    fflush(stdout);
}

void ui_peers(const char *list)
{
    (void)list;   /* the terminal shows joins and leaves as lines instead */
}

static void on_sigint(int sig)
{
    (void)sig;
    chat_stop();  /* only sets a flag; poll() returns EINTR, the loop exits */
}

int main(int argc, char **argv)
{
    struct chat_opts o;
    if (chat_parse_args(argc, argv, &o) < 0) return 2;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;      /* no SA_RESTART: poll must be interrupted */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    return chat_run(&o, STDIN_FILENO);
}
