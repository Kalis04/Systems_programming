/*
 * discovery.c - beacon encode/decode and the UDP broadcast socket.
 */
#include "discovery.h"
#include "frame.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

void beacon_build(uint8_t out[BEACON_LEN], const struct beacon *b)
{
    size_t n = strnlen(b->nick, NICK_MAX);

    memset(out, 0, BEACON_LEN);
    memcpy(out, FRAME_MAGIC, 4);
    out[4] = FRAME_VERSION;
    out[5] = BEACON_TYPE;
    put_u16(out + 6, b->tcp_port);
    put_u32(out + 8, b->id);
    /* out[12..43]: public key, left zero */
    put_u32(out + 44, (uint32_t)n);
    memcpy(out + 48, b->nick, n);
}

int beacon_parse(const uint8_t *in, size_t len, struct beacon *b)
{
    if (len != BEACON_LEN) return -1;
    if (memcmp(in, FRAME_MAGIC, 4) != 0) return -1;
    if (in[4] != FRAME_VERSION || in[5] != BEACON_TYPE) return -1;

    uint32_t n = get_u32(in + 44);
    if (n < 1 || n > NICK_MAX) return -1;

    b->tcp_port = get_u16(in + 6);
    b->id = get_u32(in + 8);
    memcpy(b->nick, in + 48, n);
    b->nick[n] = '\0';
    return 0;
}

int discovery_open(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket(udp)"); return -1; }

    int on = 1;
    /* SO_REUSEADDR: every program on this machine binds the same port 47474
     * and each of them receives a copy of every broadcast datagram. */
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);

    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(DISCOVERY_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        perror("bind(udp 47474)");
        close(fd);
        return -1;
    }
    return fd;
}

static void send_to(int fd, const uint8_t *b, uint32_t addr_host_order)
{
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(DISCOVERY_PORT);
    a.sin_addr.s_addr = htonl(addr_host_order);
    /* Errors are ignored on purpose: a network may be down or have no
     * broadcast; the next beacon in 2 s tries again. */
    (void)sendto(fd, b, BEACON_LEN, 0, (struct sockaddr *)&a, sizeof a);
}

void discovery_send(int fd, const uint8_t beacon[BEACON_LEN])
{
    send_to(fd, beacon, 0xFFFFFFFFu);   /* 255.255.255.255 */
    send_to(fd, beacon, 0x7FFFFFFFu);   /* 127.255.255.255: programs on this machine */

    /* The directed broadcast of every interface, e.g. 192.168.1.255. This is
     * what reaches another machine or another virtual machine on the LAN. */
    struct ifaddrs *list, *i;
    if (getifaddrs(&list) < 0) return;
    for (i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_BROADCAST)) continue;
        if (!i->ifa_broadaddr) continue;
        const struct sockaddr_in *ba = (const struct sockaddr_in *)i->ifa_broadaddr;
        send_to(fd, beacon, ntohl(ba->sin_addr.s_addr));
    }
    freeifaddrs(list);
}
