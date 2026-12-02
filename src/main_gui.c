/*
 * main_gui.c - the graphical front end: ./chat-gui  (GTK 3)
 *
 * Two threads:
 *   - the GTK main thread draws the window and reacts to clicks;
 *   - the chat thread runs exactly the same chat_run() loop as ./chat.
 *
 * GUI -> chat:  every action becomes a text line ("hello", "/send PATH",
 *               "/quit") written into a pipe. The chat thread polls the read
 *               end of that pipe just like the terminal program polls stdin.
 * chat -> GUI:  ui_line() is called on the chat thread, but GTK may only be
 *               touched from the main thread, so it hands a copy of the text
 *               to g_idle_add(), and the main thread appends it.
 */
#include "chat.h"
#include "ui.h"

#include <gtk/gtk.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static GtkWidget     *log_view;
static GtkTextBuffer *log_buf;
static GtkWidget     *entry;
static GtkWidget     *peers_label;
static GtkWidget     *window;
static int            cmd_pipe[2];       /* [1] GUI writes, [0] chat reads */
static pthread_t      chat_thread;
static struct chat_opts opts;

/* ------------------------------------------- chat thread -> main thread */

static gboolean append_line(gpointer data)          /* runs on GTK thread */
{
    char *text = data;
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(log_buf, &end);
    gtk_text_buffer_insert(log_buf, &end, text, -1);
    gtk_text_buffer_insert(log_buf, &end, "\n", -1);
    g_free(text);

    /* keep the newest line visible */
    GtkTextMark *m = gtk_text_buffer_get_insert(log_buf);
    gtk_text_buffer_get_end_iter(log_buf, &end);
    gtk_text_buffer_place_cursor(log_buf, &end);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(log_view), m);
    return G_SOURCE_REMOVE;
}

static gboolean set_peers(gpointer data)            /* runs on GTK thread */
{
    char *list = data;
    char *markup = g_markup_printf_escaped("<b>Online:</b> %s",
                                           *list ? list : "nobody yet");
    gtk_label_set_markup(GTK_LABEL(peers_label), markup);
    g_free(markup);
    g_free(list);
    return G_SOURCE_REMOVE;
}

void ui_line(const char *text)                      /* chat thread */
{
    printf("%s\n", text);          /* also on the terminal, handy for the demo */
    fflush(stdout);
    g_idle_add(append_line, g_strdup(text));
}

void ui_peers(const char *list)                     /* chat thread */
{
    g_idle_add(set_peers, g_strdup(list));
}

static void *chat_main(void *arg)
{
    (void)arg;
    chat_run(&opts, cmd_pipe[0]);
    return NULL;
}

/* ------------------------------------------------ main thread -> chat */

static void send_cmd(const char *line)
{
    size_t n = strlen(line);
    if (write(cmd_pipe[1], line, n) < 0 || write(cmd_pipe[1], "\n", 1) < 0)
        perror("write(pipe)");
}

static void on_send(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    const char *text = gtk_entry_get_text(GTK_ENTRY(entry));
    if (*text) send_cmd(text);
    gtk_entry_set_text(GTK_ENTRY(entry), "");
    gtk_widget_grab_focus(entry);
}

static void on_file(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    GtkWidget *dlg = gtk_file_chooser_dialog_new(
        "Send a file or image", GTK_WINDOW(window), GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Send", GTK_RESPONSE_ACCEPT, NULL);
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        char *cmd = g_strdup_printf("/send %s", path);
        send_cmd(cmd);
        g_free(cmd);
        g_free(path);
    }
    gtk_widget_destroy(dlg);
}

static void on_who(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    send_cmd("/who");
}

static void on_close(GtkWidget *w, gpointer data)
{
    (void)w; (void)data;
    send_cmd("/quit");                    /* chat thread sends BYE and ends */
    pthread_join(chat_thread, NULL);
    gtk_main_quit();
}

/* ------------------------------------------------------------- window */

static void build_window(void)
{
    window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    char *title = g_strdup_printf("P2P chat - %s", opts.nick);
    gtk_window_set_title(GTK_WINDOW(window), title);
    g_free(title);
    gtk_window_set_default_size(GTK_WINDOW(window), 640, 440);
    g_signal_connect(window, "destroy", G_CALLBACK(on_close), NULL);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 8);
    gtk_container_add(GTK_CONTAINER(window), box);

    peers_label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(peers_label), 0.0f);
    gtk_label_set_markup(GTK_LABEL(peers_label), "<b>Online:</b> nobody yet");
    gtk_box_pack_start(GTK_BOX(box), peers_label, FALSE, FALSE, 0);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    log_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(log_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(log_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(log_view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(log_view), TRUE);
    log_buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(log_view));
    gtk_container_add(GTK_CONTAINER(scroll), log_view);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Type a message and press Enter");
    g_signal_connect(entry, "activate", G_CALLBACK(on_send), NULL);
    GtkWidget *send_btn = gtk_button_new_with_label("Send");
    g_signal_connect(send_btn, "clicked", G_CALLBACK(on_send), NULL);
    GtkWidget *file_btn = gtk_button_new_with_label("Send file...");
    g_signal_connect(file_btn, "clicked", G_CALLBACK(on_file), NULL);
    GtkWidget *who_btn = gtk_button_new_with_label("Who");
    g_signal_connect(who_btn, "clicked", G_CALLBACK(on_who), NULL);

    gtk_box_pack_start(GTK_BOX(row), entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), send_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), file_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), who_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);

    gtk_widget_show_all(window);
    gtk_widget_grab_focus(entry);
}

int main(int argc, char **argv)
{
    gtk_init(&argc, &argv);                 /* removes GTK's own options */
    if (chat_parse_args(argc, argv, &opts) < 0) return 2;

    if (pipe(cmd_pipe) < 0) { perror("pipe"); return 1; }
    build_window();

    if (pthread_create(&chat_thread, NULL, chat_main, NULL) != 0) {
        fprintf(stderr, "cannot start the chat thread\n");
        return 1;
    }
    gtk_main();
    return 0;
}
