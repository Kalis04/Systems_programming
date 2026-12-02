/*
 * filexfer.c - sending and receiving files (feature: "not only text").
 */
#include "filexfer.h"
#include "chat.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

uint64_t fnv1a(uint64_t h, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= d[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

/* ---------------------------------------------------------------- send */

int fx_start(struct peer *p, const char *path, uint32_t file_id,
             char *err, size_t err_len)
{
    if (p->tx.active) {
        snprintf(err, err_len, "still sending %s to %s, wait for it to finish",
                 p->tx.name, p->nick);
        return -1;
    }

    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, err_len, "%s: not a readable file", path);
        return -1;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(err, err_len, "%s: %s", path, strerror(errno));
        return -1;
    }

    /* Only the last part of the path is sent: "/home/me/pic.png" -> "pic.png" */
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t name_len = strlen(base);
    if (name_len == 0 || name_len > 255) {
        fclose(fp);
        snprintf(err, err_len, "bad file name");
        return -1;
    }

    uint8_t buf[16 + 255];
    put_u32(buf, file_id);
    put_u64(buf + 4, (uint64_t)st.st_size);
    put_u32(buf + 12, (uint32_t)name_len);
    memcpy(buf + 16, base, name_len);
    if (frame_write(p->fd, FT_FILE_START, buf, (uint32_t)(16 + name_len)) < 0) {
        fclose(fp);
        snprintf(err, err_len, "connection to %s broken", p->nick);
        return -1;
    }

    p->tx.active = 1;
    p->tx.file_id = file_id;
    p->tx.size = (uint64_t)st.st_size;
    p->tx.sent = 0;
    p->tx.checksum = FNV_START;
    p->tx.fp = fp;
    snprintf(p->tx.name, sizeof p->tx.name, "%s", base);
    return 0;
}

int fx_pump(struct peer *p)
{
    if (!p->tx.active) return 0;

    uint8_t buf[12 + FX_CHUNK];
    size_t n = fread(buf + 12, 1, FX_CHUNK, p->tx.fp);

    if (n > 0) {                                   /* one more chunk */
        put_u32(buf, p->tx.file_id);
        put_u64(buf + 4, p->tx.sent);              /* offset of this chunk */
        if (frame_write(p->fd, FT_FILE_CHUNK, buf, (uint32_t)(12 + n)) < 0)
            return -1;
        p->tx.checksum = fnv1a(p->tx.checksum, buf + 12, n);
        p->tx.sent += n;
        return 0;
    }

    /* End of file: send FILE_END with the size and checksum. */
    uint8_t end[20];
    put_u32(end, p->tx.file_id);
    put_u64(end + 4, p->tx.sent);
    put_u64(end + 12, p->tx.checksum);
    int rc = frame_write(p->fd, FT_FILE_END, end, sizeof end);

    say("*** sent %s to %s (%llu bytes)", p->tx.name, p->nick,
        (unsigned long long)p->tx.sent);
    fclose(p->tx.fp);
    p->tx.fp = NULL;
    p->tx.active = 0;
    return rc < 0 ? -1 : 0;
}

/* ------------------------------------------------------------- receive */

/* Make the name from the network safe: no path, no control characters. */
static int clean_name(const uint8_t *in, uint32_t len, char *out, size_t out_len)
{
    size_t start = 0;
    for (uint32_t i = 0; i < len; i++)
        if (in[i] == '/' || in[i] == '\\') start = i + 1;   /* drop any path */

    size_t k = 0;
    for (size_t i = start; i < len && k + 1 < out_len; i++) {
        uint8_t c = in[i];
        out[k++] = (c < 32 || c == 127) ? '_' : (char)c;
    }
    out[k] = '\0';
    if (k == 0 || strcmp(out, ".") == 0 || strcmp(out, "..") == 0) return -1;
    return 0;
}

/* dir/name, or dir/name(1).ext, dir/name(2).ext ... if it already exists */
static void free_path(const char *dir, const char *name, char *out, size_t out_len)
{
    snprintf(out, out_len, "%s/%s", dir, name);
    if (access(out, F_OK) != 0) return;

    const char *dot = strrchr(name, '.');
    int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    const char *ext = dot && dot != name ? dot : "";
    for (int n = 1; n < 1000; n++) {
        snprintf(out, out_len, "%s/%.*s(%d)%s", dir, stem, name, n, ext);
        if (access(out, F_OK) != 0) return;
    }
}

static void rx_close(struct peer *p, int delete_file)
{
    if (!p->rx.active) return;
    if (p->rx.fp) fclose(p->rx.fp);
    if (delete_file) unlink(p->rx.path);
    p->rx.fp = NULL;
    p->rx.active = 0;
}

int fx_on_frame(struct peer *p, const struct frame *f, const char *dir)
{
    const uint8_t *d = f->payload;
    uint32_t len = f->payload_len;

    if (f->type == FT_FILE_START) {
        if (len < 16) return -1;
        uint32_t name_len = get_u32(d + 12);
        if (name_len == 0 || name_len > 255 || name_len != len - 16) return -1;

        char name[256];
        if (clean_name(d + 16, name_len, name, sizeof name) < 0) return -1;

        rx_close(p, 1);                       /* an older unfinished one */
        mkdir(dir, 0755);                     /* EEXIST is fine */
        free_path(dir, name, p->rx.path, sizeof p->rx.path);
        p->rx.fp = fopen(p->rx.path, "wb");
        if (!p->rx.fp) {
            say("*** cannot save %s: %s", p->rx.path, strerror(errno));
            return 0;                         /* keep the chat connection */
        }
        p->rx.active = 1;
        p->rx.file_id = get_u32(d);
        p->rx.size = get_u64(d + 4);
        p->rx.received = 0;
        p->rx.checksum = FNV_START;
        say("*** %s is sending %s (%llu bytes)", p->nick, name,
            (unsigned long long)p->rx.size);
        return 0;
    }

    if (f->type == FT_FILE_CHUNK) {
        if (len < 12) return -1;
        if (!p->rx.active || get_u32(d) != p->rx.file_id) return 0; /* not ours */
        uint64_t offset = get_u64(d + 4);
        uint32_t n = len - 12;
        if (offset != p->rx.received || p->rx.received + n > p->rx.size) {
            say("*** %s: chunk out of order, file dropped", p->rx.path);
            rx_close(p, 1);
            return 0;
        }
        if (fwrite(d + 12, 1, n, p->rx.fp) != n) {
            say("*** %s: write failed, file dropped", p->rx.path);
            rx_close(p, 1);
            return 0;
        }
        p->rx.checksum = fnv1a(p->rx.checksum, d + 12, n);
        p->rx.received += n;
        return 0;
    }

    if (f->type == FT_FILE_END) {
        if (len != 20) return -1;
        if (!p->rx.active || get_u32(d) != p->rx.file_id) return 0;
        uint64_t size = get_u64(d + 4);
        uint64_t sum = get_u64(d + 12);
        if (fflush(p->rx.fp) != 0 || size != p->rx.received ||
            size != p->rx.size || sum != p->rx.checksum) {
            say("*** %s: size or checksum wrong, file dropped", p->rx.path);
            rx_close(p, 1);
            return 0;
        }
        say("*** received %s from %s (%llu bytes, checksum %016llx OK)",
            p->rx.path, p->nick, (unsigned long long)size,
            (unsigned long long)sum);
        rx_close(p, 0);
        return 0;
    }
    return 0;
}

void fx_abort(struct peer *p)
{
    if (p->tx.active) {
        fclose(p->tx.fp);
        p->tx.fp = NULL;
        p->tx.active = 0;
    }
    rx_close(p, 1);   /* a half-received file is deleted */
}
