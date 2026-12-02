/*
 * frame.c - big-endian helpers, read_all / write_all and the frame codec.
 */
#include "frame.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

void put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)(v >> 32));
    put_u32(p + 4, (uint32_t)v);
}

uint16_t get_u16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

uint32_t get_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

uint64_t get_u64(const uint8_t *p)
{
    return ((uint64_t)get_u32(p) << 32) | get_u32(p + 4);
}

ssize_t read_all(int fd, void *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, (uint8_t *)buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR) continue;   /* a signal: just try again */
            return -1;
        }
        if (r == 0) break;                  /* peer closed */
        got += (size_t)r;
    }
    return (ssize_t)got;
}

ssize_t write_all(int fd, const void *buf, size_t n)
{
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(fd, (const uint8_t *)buf + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) { errno = EIO; return -1; }
        sent += (size_t)w;
    }
    return (ssize_t)sent;
}

/*
 * The decoder, in this order:
 *  1. read exactly 12 header bytes      (0 bytes = clean close)
 *  2. check the magic
 *  3. check the version
 *  4. assemble payload_len with shifts
 *  5. compare it with the maximum       (BEFORE reading the payload)
 *  6. read exactly payload_len bytes
 *  7. unknown types are passed up; the caller ignores them
 */
int frame_read(int fd, struct frame *out, uint8_t *buf, size_t buf_len)
{
    uint8_t h[FRAME_HEADER_LEN];

    ssize_t r = read_all(fd, h, sizeof h);
    if (r < 0) return FRAME_ERR;
    if (r == 0) return FRAME_EOF;
    if (r < (ssize_t)sizeof h) return FRAME_BAD;          /* cut in the header */

    if (memcmp(h, FRAME_MAGIC, 4) != 0) return FRAME_BAD;
    if (h[4] != FRAME_VERSION) return FRAME_BAD;

    uint32_t len = get_u32(h + 8);
    if (len > FRAME_MAX_PAYLOAD || len > buf_len) return FRAME_BAD;

    if (len > 0) {
        r = read_all(fd, buf, len);
        if (r < 0) return FRAME_ERR;
        if ((size_t)r < len) return FRAME_BAD;            /* cut in the payload */
    }
    out->type = h[5];
    out->payload_len = len;
    out->payload = buf;
    return FRAME_OK;
}

int frame_write(int fd, uint8_t type, const uint8_t *payload, uint32_t len)
{
    if (len > FRAME_MAX_PAYLOAD) return -1;

    uint8_t h[FRAME_HEADER_LEN];
    memcpy(h, FRAME_MAGIC, 4);
    h[4] = FRAME_VERSION;
    h[5] = type;
    put_u16(h + 6, 0);           /* reserved */
    put_u32(h + 8, len);

    if (write_all(fd, h, sizeof h) < 0) return -1;
    if (len > 0 && write_all(fd, payload, len) < 0) return -1;
    return 0;
}
