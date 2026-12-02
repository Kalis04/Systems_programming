/*
 * chat.c - the chat core.
 *
 * One thread runs one poll() loop over these descriptors:
 *
 *   pfd[0]       TCP listening socket   -> accept a new peer
 *   pfd[1]       UDP discovery socket   -> a beacon arrived
 *   pfd[2]       user input             -> a typed line / a GUI command
 *   pfd[3 + i]   TCP connection of peer i -> a frame arrived (or room to
 *                                            send the next file chunk)
 *
 * Every 2 seconds the loop broadcasts this program's beacon.
 *
 * Group chat (full mesh): when a beacon arrives from a program we are not
 * connected to, the program with the LOWER instance_id connects and the
 * other one accepts. So every pair ends up with exactly one connection, and
 * N programs hold N*(N-1)/2 connections in total. A typed line is sent as a
 * MESSAGE frame on every connection, so everybody sees it.
 */
#include "chat.h"
#include "filexfer.h"
#include "frame.h"
#include "peers.h"
#include "ui.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop_flag = 0;
void chat_stop(void) { stop_flag = 1; }

/* State of this program. One instance, used by the functions below. */
static struct {
    const struct chat_opts *o;
    uint32_t     my_id;
    uint16_t     my_port;
    int          listen_fd, udp_fd, in_fd;
    struct peers peers;
    uint8_t      rxbuf[FRAME_MAX_PAYLOAD];   /* one frame payload at a time */
    char         line[4096];                 /* a partly typed input line  */
    size_t       line_len;
    int          quit;
} S;

/* ------------------------------------------------------------- helpers */

void say(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ui_line(buf);
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);   /* not affected by clock changes */
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint32_t random_u32(void)
{
    uint32_t v = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) { read_all(fd, &v, sizeof v); close(fd); }
    if (v == 0) v = (uint32_t)time(NULL) ^ (uint32_t)getpid();
    return v;
}

static void announce_peers(void)
{
    char list[1024] = "";
    size_t k = 0;
    for (int i = 0; i < S.peers.count; i++)
        k += (size_t)snprintf(list + k, k < sizeof list ? sizeof list - k : 0,
                              "%s%s", i ? ", " : "", S.peers.p[i].nick);
    ui_peers(list);
}

/* Remove peer i and tell the user once. */
static void drop_peer(int i, const char *why)
{
    struct peer *p = &S.peers.p[i];
    if (p->hello_seen)
        say("*** %s left (%s)", p->nick, why);
    peers_remove(&S.peers, i);
    announce_peers();
}

/* ------------------------------------------------------------- sockets */

static int open_listener(int port, int fixed)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket(tcp)"); return -1; }
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);

    /* Without --port, try 47475, 47476, ... so that several programs can run
     * on one machine without typing anything. The beacon tells the others
     * which port we got. */
    for (int tries = 0; tries < (fixed ? 1 : 50); tries++, port++) {
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(fd, 8) == 0) {
            S.my_port = (uint16_t)port;
            return fd;
        }
    }
    perror("bind(tcp)");
    close(fd);
    return -1;
}

/* connect() with a time limit, so an unreachable address cannot freeze the
 * whole chat for minutes. Returns a connected (blocking) socket or -1. */
static int connect_to(const char *ip, uint16_t port, int timeout_ms)
{
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) return -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int fl = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    int rc = connect(fd, (struct sockaddr *)&a, sizeof a);
    if (rc < 0 && errno == EINPROGRESS) {
        struct pollfd w = { .fd = fd, .events = POLLOUT };
        int err = 0;
        socklen_t el = sizeof err;
        if (poll(&w, 1, timeout_ms) == 1 &&
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0)
            rc = 0;
    }
    if (rc < 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fl);          /* back to blocking for read_all */
    return fd;
}

/* ------------------------------------------------------------- frames */

static int send_hello(int fd)
{
    uint8_t b[10 + NICK_MAX];
    size_t n = strlen(S.o->nick);
    put_u32(b, S.my_id);
    put_u16(b + 4, S.my_port);
    put_u32(b + 6, (uint32_t)n);
    memcpy(b + 10, S.o->nick, n);
    return frame_write(fd, FT_HELLO, b, (uint32_t)(10 + n));
}

static void time_str(time_t t, char out[9])
{
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, 9, "%H:%M:%S", &tm);
}

/* Send one typed line to every peer: this is the group chat. */
static void send_message(const char *text)
{
    size_t n = strlen(text);
    if (n == 0) return;
    if (n > FRAME_MAX_PAYLOAD - 12) n = FRAME_MAX_PAYLOAD - 12;

    time_t t = time(NULL);
    static uint8_t b[FRAME_MAX_PAYLOAD];
    put_u64(b, (uint64_t)t);
    put_u32(b + 8, (uint32_t)n);
    memcpy(b + 12, text, n);

    char ts[9];
    time_str(t, ts);
    say("[%s] %s (me): %.*s", ts, S.o->nick, (int)n, text);
    if (S.peers.count == 0)
        say("*** nobody is connected yet - the message went to no one");

    for (int i = S.peers.count - 1; i >= 0; i--)     /* downward: may remove */
        if (frame_write(S.peers.p[i].fd, FT_MESSAGE, b, (uint32_t)(12 + n)) < 0)
            drop_peer(i, "write failed");
}

/* A whole frame from peer i. Returns -1 if the peer must be dropped. */
static int handle_frame(int i, const struct frame *f)
{
    struct peer *p = &S.peers.p[i];
    const uint8_t *d = f->payload;
    uint32_t len = f->payload_len;

    switch (f->type) {
    case FT_HELLO: {
        if (len < 10) return -1;
        uint32_t id = get_u32(d);
        uint32_t nl = get_u32(d + 6);
        if (nl < 1 || nl > NICK_MAX || nl != len - 10) return -1;
        if (id == S.my_id) return -1;                   /* connected to myself */
        struct peer *other = peers_find_id(&S.peers, id);
        if (other && other != p) return -1;             /* a second connection */
        p->id = id;
        p->port = get_u16(d + 4);
        memcpy(p->nick, d + 10, nl);
        p->nick[nl] = '\0';
        if (!p->hello_seen) {
            p->hello_seen = 1;
            say("*** %s joined (%s:%u)", p->nick, p->addr, p->port);
            announce_peers();
        }
        return 0;
    }
    case FT_MESSAGE: {
        if (len < 12) return -1;
        uint32_t tl = get_u32(d + 8);
        if (tl != len - 12) return -1;      /* never trust text_len blindly */
        char ts[9];
        time_str((time_t)get_u64(d), ts);
        /* The text has no terminating zero: print exactly tl bytes. */
        say("[%s] %s: %.*s", ts, p->nick, (int)tl, (const char *)(d + 12));
        return 0;
    }
    case FT_BYE:
        return -1;
    case FT_FILE_START:
    case FT_FILE_CHUNK:
    case FT_FILE_END:
        return fx_on_frame(p, f, S.o->recv_dir);
    default:
        return 0;                           /* unknown type: ignore, keep */
    }
}

/* ------------------------------------------------------------- events */

static void on_accept(void)
{
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    int fd = accept(S.listen_fd, (struct sockaddr *)&a, &al);
    if (fd < 0) return;

    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    struct peer *p = peers_add(&S.peers, fd, ip);
    if (!p) { close(fd); return; }
    if (send_hello(fd) < 0) peers_remove(&S.peers, S.peers.count - 1);
}

static void add_connected(int fd, const char *ip, uint32_t id, uint16_t port)
{
    struct peer *p = peers_add(&S.peers, fd, ip);
    if (!p) { close(fd); return; }
    p->id = id;            /* known from the beacon; HELLO confirms it */
    p->port = port;
    if (send_hello(fd) < 0) peers_remove(&S.peers, S.peers.count - 1);
}

static void on_beacon(void)
{
    uint8_t b[BEACON_LEN + 1];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(S.udp_fd, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
    if (n < 0) return;

    struct beacon bc;
    if (beacon_parse(b, (size_t)n, &bc) < 0) return;       /* not a beacon */
    if (bc.id == S.my_id) return;                          /* my own */
    if (peers_find_id(&S.peers, bc.id)) return;            /* already connected */

    /* The connect rule: only the lower id connects; the other one waits for
     * accept(). This gives exactly one connection per pair. */
    if (S.my_id > bc.id) return;

    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
    int fd = connect_to(ip, bc.tcp_port, 1500);
    if (fd < 0) return;                    /* next beacon in 2 s tries again */
    add_connected(fd, ip, bc.id, bc.tcp_port);
}

static void cmd_send_file(const char *path)
{
    if (*path == '\0') { say("usage: /send PATH"); return; }
    if (S.peers.count == 0) { say("*** nobody is connected yet"); return; }

    uint32_t id = random_u32();
    int started = 0;
    for (int i = S.peers.count - 1; i >= 0; i--) {
        char err[300];
        if (fx_start(&S.peers.p[i], path, id, err, sizeof err) == 0)
            started++;
        else
            say("*** %s", err);
    }
    if (started)
        say("*** sending %s to %d peer(s)...", path, started);
}

static void cmd_connect(const char *args)
{
    char ip[64];
    unsigned port = CHAT_TCP_PORT;
    if (sscanf(args, "%63s %u", ip, &port) < 1 || port == 0 || port > 65535) {
        say("usage: /connect IP [PORT]");
        return;
    }
    int fd = connect_to(ip, (uint16_t)port, 3000);
    if (fd < 0) { say("*** cannot connect to %s:%u", ip, port); return; }
    add_connected(fd, ip, 0, (uint16_t)port);   /* id comes with HELLO */
}

static void handle_line(char *s)
{
    if (strcmp(s, "/quit") == 0) {
        S.quit = 1;
    } else if (strcmp(s, "/who") == 0) {
        say("*** me: %s, id %08x, tcp port %u", S.o->nick, S.my_id, S.my_port);
        for (int i = 0; i < S.peers.count; i++) {
            struct peer *p = &S.peers.p[i];
            say("***   %s  %s:%u  id %08x  fd %d", p->nick, p->addr, p->port,
                p->id, p->fd);
        }
        if (S.peers.count == 0) say("***   (no peers yet)");
    } else if (strncmp(s, "/send ", 6) == 0) {
        cmd_send_file(s + 6);
    } else if (strncmp(s, "/connect ", 9) == 0) {
        cmd_connect(s + 9);
    } else if (strcmp(s, "/help") == 0) {
        say("*** commands: /who  /send PATH  /connect IP [PORT]  /quit");
        say("*** anything else is sent to everybody");
    } else if (s[0] == '/') {
        say("*** unknown command, try /help");
    } else {
        send_message(s);
    }
}

/* Input is read in pieces; a piece may hold half a line or several lines. */
static void on_input(void)
{
    char buf[4096];
    ssize_t n = read(S.in_fd, buf, sizeof buf);
    if (n < 0) { if (errno != EINTR) S.in_fd = -1; return; }
    if (n == 0) {           /* end of input: stop watching it, keep chatting */
        S.in_fd = -1;
        return;
    }
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\n') {
            S.line[S.line_len] = '\0';
            if (S.line_len && S.line[S.line_len - 1] == '\r')
                S.line[S.line_len - 1] = '\0';
            handle_line(S.line);
            S.line_len = 0;
        } else if (S.line_len + 1 < sizeof S.line) {
            S.line[S.line_len++] = buf[i];
        }
    }
}

/* ------------------------------------------------------------- main loop */

int chat_parse_args(int argc, char **argv, struct chat_opts *o)
{
    memset(o, 0, sizeof *o);
    const char *user = getenv("USER");
    snprintf(o->nick, sizeof o->nick, "%s", user && *user ? user : "anon");
    o->port = CHAT_TCP_PORT;
    snprintf(o->recv_dir, sizeof o->recv_dir, "received");

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--nick") == 0 && i + 1 < argc) {
            const char *n = argv[++i];
            if (strlen(n) < 1 || strlen(n) > NICK_MAX) {
                fprintf(stderr, "nick must be 1 to %d characters\n", NICK_MAX);
                return -1;
            }
            snprintf(o->nick, sizeof o->nick, "%s", n);
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            o->port = atoi(argv[++i]);
            o->port_fixed = 1;
            if (o->port <= 0 || o->port > 65535) {
                fprintf(stderr, "bad port\n");
                return -1;
            }
        } else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            snprintf(o->recv_dir, sizeof o->recv_dir, "%s", argv[++i]);
        } else {
            fprintf(stderr,
                    "usage: %s [--nick NAME] [--port PORT] [--dir DIR]\n"
                    "  --nick  your name in the chat (default: $USER)\n"
                    "  --port  TCP port (default 47475, next free one if busy)\n"
                    "  --dir   folder for received files (default: received)\n",
                    argv[0]);
            return -1;
        }
    }
    return 0;
}

int chat_run(const struct chat_opts *o, int input_fd)
{
    memset(&S, 0, sizeof S);
    S.o = o;
    S.in_fd = input_fd;
    S.my_id = random_u32();

    signal(SIGPIPE, SIG_IGN);   /* a write to a closed peer returns -1 instead */

    S.listen_fd = open_listener(o->port, o->port_fixed);
    if (S.listen_fd < 0) return 1;
    S.udp_fd = discovery_open();
    if (S.udp_fd < 0) { close(S.listen_fd); return 1; }

    struct beacon me = { .tcp_port = S.my_port, .id = S.my_id };
    snprintf(me.nick, sizeof me.nick, "%s", o->nick);
    uint8_t beacon[BEACON_LEN];
    beacon_build(beacon, &me);

    say("*** %s ready: id %08x, chat on TCP port %u, discovery on UDP port %u",
        o->nick, S.my_id, S.my_port, DISCOVERY_PORT);
    say("*** type a message and press Enter, or /help");
    ui_peers("");

    long long next_beacon = 0;
    struct pollfd pfd[3 + PEERS_MAX];

    while (!S.quit && !stop_flag) {
        /* Send the beacon when due, then sleep in poll() only until the next
         * one is due - so a busy chat never delays the beacon. */
        long long now = now_ms();
        if (now >= next_beacon) {
            discovery_send(S.udp_fd, beacon);
            next_beacon = now + BEACON_PERIOD_MS;
        }
        int timeout = (int)(next_beacon - now);

        pfd[0] = (struct pollfd){ .fd = S.listen_fd, .events = POLLIN };
        pfd[1] = (struct pollfd){ .fd = S.udp_fd,    .events = POLLIN };
        pfd[2] = (struct pollfd){ .fd = S.in_fd,     .events = POLLIN }; /* -1: skipped */
        int np = S.peers.count;
        for (int i = 0; i < np; i++) {
            short ev = POLLIN;
            if (S.peers.p[i].tx.active) ev |= POLLOUT;   /* file chunk to send */
            pfd[3 + i] = (struct pollfd){ .fd = S.peers.p[i].fd, .events = ev };
        }

        int r = poll(pfd, (nfds_t)(3 + np), timeout);
        if (r < 0) {
            if (errno == EINTR) continue;     /* signal: check stop_flag */
            perror("poll");
            break;
        }

        /* Peers first, walking DOWNWARD: removing peer i moves the last peer
         * into slot i, and that one has already been handled. New peers are
         * added only after this loop, so pfd[3+i] still matches peer i. */
        for (int i = np - 1; i >= 0; i--) {
            short re = pfd[3 + i].revents;
            if (re & (POLLIN | POLLHUP | POLLERR)) {
                struct frame f;
                int rc = frame_read(S.peers.p[i].fd, &f, S.rxbuf, sizeof S.rxbuf);
                if (rc == FRAME_OK) {
                    if (handle_frame(i, &f) < 0)
                        drop_peer(i, f.type == FT_BYE ? "bye" : "bad frame");
                } else {
                    drop_peer(i, rc == FRAME_EOF ? "closed" :
                                 rc == FRAME_BAD ? "bad frame" : "connection error");
                }
                continue;
            }
            if (re & POLLOUT) {
                if (fx_pump(&S.peers.p[i]) < 0) drop_peer(i, "write failed");
            }
        }

        if (pfd[0].revents & POLLIN) on_accept();
        if (pfd[1].revents & POLLIN) on_beacon();
        if (S.in_fd >= 0 && (pfd[2].revents & (POLLIN | POLLHUP))) on_input();
    }

    /* Clean shutdown: say BYE to everybody, close everything. */
    for (int i = S.peers.count - 1; i >= 0; i--) {
        frame_write(S.peers.p[i].fd, FT_BYE, NULL, 0);
        peers_remove(&S.peers, i);
    }
    close(S.listen_fd);
    close(S.udp_fd);
    say("*** bye");
    return 0;
}
