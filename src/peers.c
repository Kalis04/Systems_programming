/*
 * peers.c - the peer table.
 */
#include "peers.h"
#include "filexfer.h"

#include <string.h>
#include <unistd.h>

struct peer *peers_add(struct peers *t, int fd, const char *addr)
{
    if (t->count >= PEERS_MAX) return NULL;

    struct peer *p = &t->p[t->count++];
    memset(p, 0, sizeof *p);
    p->fd = fd;
    strcpy(p->nick, "?");
    snprintf(p->addr, sizeof p->addr, "%s", addr);
    return p;
}

struct peer *peers_find_id(struct peers *t, uint32_t id)
{
    for (int i = 0; i < t->count; i++)
        if (t->p[i].id == id) return &t->p[i];
    return NULL;
}

void peers_remove(struct peers *t, int i)
{
    if (i < 0 || i >= t->count) return;

    fx_abort(&t->p[i]);          /* close half-sent / half-received files */
    close(t->p[i].fd);

    t->count--;
    if (i != t->count)
        t->p[i] = t->p[t->count];   /* last one fills the hole */
}
