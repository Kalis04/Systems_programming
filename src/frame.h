/*
 * frame.h - the message frame that travels on every TCP connection.
 *
 * Wire layout (every multi-byte number is big endian):
 *
 *   offset size field
 *        0    4 magic        'R' 'B' 'S' 'C'
 *        4    1 version      1
 *        5    1 type         see FT_* below
 *        6    2 reserved     0
 *        8    4 payload_len  0 .. FRAME_MAX_PAYLOAD
 *       12    n payload
 *
 * No C structure is ever written to the socket: every field is put into a
 * byte buffer with shifts (put_u32 ...) and read back the same way (get_u32).
 */
#ifndef FRAME_H
#define FRAME_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define FRAME_MAGIC        "RBSC"
#define FRAME_VERSION      1
#define FRAME_HEADER_LEN   12
#define FRAME_MAX_PAYLOAD  65536

/* Frame types. 0x10..0x12 are the chat itself, 0x40.. are the file extra. */
#define FT_HELLO       0x10  /* id(4) tcp_port(2) nick_len(4) nick           */
#define FT_MESSAGE     0x11  /* timestamp(8) text_len(4) text                */
#define FT_BYE         0x12  /* no payload                                   */
#define FT_FILE_START  0x40  /* file_id(4) size(8) name_len(4) name          */
#define FT_FILE_CHUNK  0x41  /* file_id(4) offset(8) data                    */
#define FT_FILE_END    0x42  /* file_id(4) size(8) checksum(8)               */

/* Results of frame_read */
#define FRAME_OK    0    /* one whole frame arrived                       */
#define FRAME_EOF   1    /* peer closed cleanly between two frames        */
#define FRAME_ERR (-1)   /* a system call failed (errno set)              */
#define FRAME_BAD (-2)   /* not our protocol / broken frame: close it     */

struct frame {
    uint8_t  type;
    uint32_t payload_len;
    uint8_t *payload;      /* points into the caller's buffer */
};

/* Big-endian helpers: write / read a number byte by byte. */
void     put_u16(uint8_t *p, uint16_t v);
void     put_u32(uint8_t *p, uint32_t v);
void     put_u64(uint8_t *p, uint64_t v);
uint16_t get_u16(const uint8_t *p);
uint32_t get_u32(const uint8_t *p);
uint64_t get_u64(const uint8_t *p);

/* Loop until exactly n bytes moved. read_all returns n, 0 if the peer
 * closed before the first byte, a short count if it closed in the middle,
 * or -1 on error. write_all returns n or -1. Both retry on EINTR. */
ssize_t read_all(int fd, void *buf, size_t n);
ssize_t write_all(int fd, const void *buf, size_t n);

/* Read one frame. The payload is stored in buf (buf_len must be at least
 * FRAME_MAX_PAYLOAD); out->payload points into it. Length is checked
 * BEFORE anything is read into the buffer. */
int frame_read(int fd, struct frame *out, uint8_t *buf, size_t buf_len);

/* Build the 12-byte header and send header + payload. 0 or -1. */
int frame_write(int fd, uint8_t type, const uint8_t *payload, uint32_t len);

#endif
