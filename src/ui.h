/*
 * ui.h - how the chat core talks to the user interface.
 *
 * The core (chat.c) never prints by itself. It calls these two functions,
 * and each front end implements them its own way:
 *   main_tui.c  prints to the terminal
 *   main_gui.c  appends to the GTK window
 */
#ifndef UI_H
#define UI_H

/* Show one line of chat output (no trailing newline). */
void ui_line(const char *text);

/* The list of connected peers changed; list is "alice, bob" or "". */
void ui_peers(const char *list);

#endif
