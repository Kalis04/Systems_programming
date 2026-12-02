/*
 * discovery.h - finding the other chat programs with UDP broadcast.
 *
 * Every program sends an 80-byte beacon every 2 seconds to UDP port 47474
 * on every broadcast address it has, and listens on that port for the
 * beacons of the others. No server is involved.
 *
 * Beacon layout (big endian):
 *   offset size field
 *        0    4 magic        'R' 'B' 'S' 'C'
 *        4    1 version      1
 *        5    1 type         0x01 (beacon)
 *        6    2 tcp_port     the port this program accepts chat connections on
 *        8    4 instance_id  random, drawn once at start-up
 *       12   32 public_key   all zero (not used)
 *       44    4 nick_len     1 .. 31
 *       48   32 nick         zero padded
 */
#ifndef DISCOVERY_H
#define DISCOVERY_H

#include <stdint.h>
#include <stddef.h>
#include <netinet/in.h>

#define DISCOVERY_PORT   47474
#define BEACON_LEN       80
#define BEACON_TYPE      0x01
#define BEACON_PERIOD_MS 2000
#define NICK_MAX         31

struct beacon {
    uint16_t tcp_port;
    uint32_t id;
    char     nick[NICK_MAX + 1];
};

void beacon_build(uint8_t out[BEACON_LEN], const struct beacon *b);

/* 0 = valid beacon written to *b, -1 = not a beacon, dropped */
int beacon_parse(const uint8_t *in, size_t len, struct beacon *b);

/* UDP socket bound to DISCOVERY_PORT, broadcast allowed, address shared
 * (SO_REUSEADDR) so several programs on one machine all hear beacons. */
int discovery_open(void);

/* Send the beacon to 255.255.255.255, 127.255.255.255 and the broadcast
 * address of every network interface. */
void discovery_send(int fd, const uint8_t beacon[BEACON_LEN]);

#endif
