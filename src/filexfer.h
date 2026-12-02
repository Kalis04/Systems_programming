/*
 * filexfer.h - sending files and images to the other programs.
 *
 * A file goes out as a sequence of frames on the same TCP connection as the
 * chat messages:
 *
 *   FILE_START  file_id(4) size(8) name_len(4) name
 *   FILE_CHUNK  file_id(4) offset(8) data(up to 16 KiB)     ... repeated
 *   FILE_END    file_id(4) size(8) checksum(8)
 *
 * The sender writes one chunk each time poll() says the socket can take more
 * data (POLLOUT), so chat messages keep flowing during a big transfer.
 * The receiver checks that every chunk starts exactly where the previous one
 * ended, and at the end compares the size and a 64-bit FNV-1a checksum.
 */
#ifndef FILEXFER_H
#define FILEXFER_H

#include <stdint.h>

#include "frame.h"
#include "peers.h"

#define FX_CHUNK 16384

/* Start sending path to peer p. 0 = started, -1 = error (message in err). */
int fx_start(struct peer *p, const char *path, uint32_t file_id,
             char *err, size_t err_len);

/* Send the next chunk (or FILE_END). 0 = ok, -1 = connection broken. */
int fx_pump(struct peer *p);

/* Handle a FILE_* frame from p. 0 = ok, -1 = bad frame (drop the peer). */
int fx_on_frame(struct peer *p, const struct frame *f, const char *dir);

/* Close any open files of p (peer left). Partial downloads are deleted. */
void fx_abort(struct peer *p);

/* FNV-1a 64-bit, updated block by block. Start with FNV_START. */
#define FNV_START 0xcbf29ce484222325ull
uint64_t fnv1a(uint64_t h, const uint8_t *d, size_t n);

#endif
