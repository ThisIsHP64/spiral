#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#include "internal.h"

#define OUT_BUF (256u << 10)

struct sp_stream {
    const sp_manifest *m;
    int fd;
    z_stream z;
    int z_ready;
    int z_done;
    uint8_t *out;
    uint8_t *chunk;          /* one encrypted chunk being collected */
    uint8_t *plain;
    uint64_t inflated;       /* bytes of the dmg produced so far */
    uint64_t fed;            /* bytes of the deflated member consumed so far */
    uint32_t next_wanted;    /* position in m->wanted of the next chunk to keep */
    sp_err failed;           /* sticky, so a later feed cannot pretend an earlier error did not happen */
};

static sp_err write_all(int fd, const uint8_t *p, size_t len, off_t at)
{
    while (len) {
        ssize_t n = pwrite(fd, p, len, at);
        if (n < 0) {
            if (errno == EINTR) continue;
            return SP_ERR_IO;
        }
        p += n;
        len -= (size_t)n;
        at += n;
    }
    return SP_OK;
}

sp_err sp_stream_open(const sp_manifest *m, const char *store_path, sp_stream **out)
{
    *out = NULL;
    sp_stream *s = calloc(1, sizeof(*s));
    if (!s) return SP_ERR_NOMEM;
    s->m = m;
    s->fd = -1;
    s->out = malloc(OUT_BUF);
    s->chunk = malloc(m->blocksize);
    s->plain = malloc(m->blocksize);
    if (!s->out || !s->chunk || !s->plain) {
        sp_stream_free(s);
        return SP_ERR_NOMEM;
    }
    if (inflateInit2(&s->z, -15) != Z_OK) {
        sp_stream_free(s);
        return SP_ERR_ZLIB;
    }
    s->z_ready = 1;
    /* nofollow and truncate: the store path lives in a root owned directory, but a stale symlink must never redirect writes */
    s->fd = open(store_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (s->fd < 0) {
        sp_stream_free(s);
        return SP_ERR_IO;
    }
    *out = s;
    return SP_OK;
}

static sp_err keep_chunk(sp_stream *s, uint32_t index)
{
    const sp_manifest *m = s->m;
    uint8_t be[4] = {(uint8_t)(index >> 24), (uint8_t)(index >> 16), (uint8_t)(index >> 8), (uint8_t)index};
    uint8_t iv[20];
    sp_err err = sp_hmac_sha1(m->key + 16, 20, be, 4, iv);
    if (err) return err;
    err = sp_aes128_cbc_decrypt(m->key, iv, s->chunk, s->plain, m->blocksize);
    if (err) return err;
    /* chunks are stored by rank so the store is exactly as large as the kept data */
    return write_all(s->fd, s->plain, m->blocksize, (off_t)s->next_wanted * m->blocksize);
}

/* routes freshly inflated bytes: header and unwanted chunks are dropped, wanted chunks decrypted and stored */
static sp_err consume(sp_stream *s, const uint8_t *p, size_t n)
{
    const sp_manifest *m = s->m;
    while (n && s->next_wanted < m->wanted_count) {
        uint64_t pos = s->inflated;
        size_t take;
        if (pos < m->vault_offset) {
            uint64_t gap = m->vault_offset - pos;
            take = gap < n ? (size_t)gap : n;
        } else {
            uint64_t rel = pos - m->vault_offset;
            uint64_t index = rel / m->blocksize;
            uint32_t within = (uint32_t)(rel % m->blocksize);
            take = m->blocksize - within;
            if (take > n) take = n;
            if (index == m->wanted[s->next_wanted]) {
                memcpy(s->chunk + within, p, take);
                if (within + take == m->blocksize) {
                    sp_err err = keep_chunk(s, (uint32_t)index);
                    if (err) return err;
                    s->next_wanted++;
                }
            } else if (index > m->wanted[s->next_wanted]) {
                /* only possible if the wanted list is unsorted, which the parser rejects */
                return SP_ERR_STATE;
            }
        }
        p += take;
        n -= take;
        s->inflated += take;
    }
    s->inflated += n;
    return SP_OK;
}

sp_err sp_stream_feed(sp_stream *s, const uint8_t *data, size_t len)
{
    if (s->failed) return s->failed;
    if (sp_stream_complete(s) || len == 0) return SP_OK;
    if (s->z_done || len > s->m->source.member_compressed_size - s->fed) {
        s->failed = SP_ERR_FORMAT;
        return s->failed;
    }
    s->fed += len;
    while (len) {
        uInt chunk = len > 0x40000000u ? 0x40000000u : (uInt)len;
        s->z.next_in = (Bytef *)data;
        s->z.avail_in = chunk;
        do {
            s->z.next_out = s->out;
            s->z.avail_out = OUT_BUF;
            int zr = inflate(&s->z, Z_NO_FLUSH);
            if (zr != Z_OK && zr != Z_STREAM_END && zr != Z_BUF_ERROR) {
                s->failed = SP_ERR_ZLIB;
                return s->failed;
            }
            size_t produced = OUT_BUF - s->z.avail_out;
            if (s->inflated + produced > s->m->source.member_size) {
                s->failed = SP_ERR_FORMAT;
                return s->failed;
            }
            sp_err err = consume(s, s->out, produced);
            if (err) {
                s->failed = err;
                return err;
            }
            if (zr == Z_STREAM_END) {
                s->z_done = 1;
                break;
            }
            if (sp_stream_complete(s)) return SP_OK;
            if (zr == Z_BUF_ERROR && produced == 0) break;
        } while (s->z.avail_in || s->z.avail_out == 0);
        if (s->z_done) break;
        data += chunk;
        len -= chunk;
    }
    return SP_OK;
}

int sp_stream_complete(const sp_stream *s)
{
    return s->next_wanted == s->m->wanted_count;
}

uint64_t sp_stream_inflated(const sp_stream *s)
{
    return s->inflated;
}

sp_err sp_stream_finish(sp_stream *s)
{
    if (s->failed) return s->failed;
    if (!sp_stream_complete(s)) return SP_ERR_FORMAT;
    if (fsync(s->fd) != 0) return SP_ERR_IO;
    return SP_OK;
}

void sp_stream_free(sp_stream *s)
{
    if (!s) return;
    if (s->z_ready) inflateEnd(&s->z);
    if (s->fd >= 0) close(s->fd);
    free(s->out);
    free(s->chunk);
    free(s->plain);
    free(s);
}
