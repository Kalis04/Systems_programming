/*
 * peers.h - the table of TCP connections, one entry per other chat program.
 *
 * Group chat is a full mesh: with N programs, every program holds N-1
 * connections, one to each other program. A typed message is written to
 * every connection in this table.
 */
#ifndef PEERS_H
#define PEERS_H

#include <stdint.h>
#include <stdio.h>
#include <netinet/in.h>

#include "discovery.h"

#define PEERS_MAX 16

/* A file this program is receiving from one peer. */
struct rx_file {
    int      active;
    uint32_t file_id;
    uint64_t size;          /* announced in FILE_START */
    uint64_t received;      /* bytes written so far    */
    uint64_t checksum;      /* FNV-1a over the bytes received */
    FILE    *fp;
    char     path[512];
};

/* A file this program is sending to one peer. */
struct tx_file {
    int      active;
    uint32_t file_id;
    uint64_t size;
    uint64_t sent;
    uint64_t checksum;
    FILE    *fp;
    char     name[256];
};

struct peer {
    int      fd;
    uint32_t id;                  /* 0 until known (beacon or HELLO) */
    int      hello_seen;
    char     nick[NICK_MAX + 1];  /* "?" until HELLO */
    char     addr[INET_ADDRSTRLEN];
    uint16_t port;                /* the port it accepts connections on */
    struct rx_file rx;
    struct tx_file tx;
};

struct peers {
    int         count;
    struct peer p[PEERS_MAX];
};

/* Add a connected socket. Returns the new peer, or NULL if the table is
 * full (the caller still owns fd and must close it). */
struct peer *peers_add(struct peers *t, int fd, const char *addr);

/* Find by instance id; NULL if not connected. */
struct peer *peers_find_id(struct peers *t, uint32_t id);

/* Close the socket, close any open files and remove slot i. The last entry
 * moves into slot i, so loops that remove must walk DOWNWARD. */
void peers_remove(struct peers *t, int i);

#endif
