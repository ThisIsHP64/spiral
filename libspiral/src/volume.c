#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

#include "internal.h"

/* recipe copies jump between a few cache regions, so a handful of expanded chunks avoids re-inflating */
#define CACHE_SLOTS 6

typedef struct {
    int64_t chunk;  /* index into m->chunks, -1 when empty */
    uint64_t used;  /* lru stamp */
    uint8_t *data;
    size_t len;
} slot;

struct sp_volume {
    const sp_manifest *m;
    int fd;
    slot slots[CACHE_SLOTS];
    uint64_t clock;
    uint8_t *comp;
    size_t comp_cap;
};

static sp_err read_all(int fd, uint8_t *p, size_t len, off_t at)
{
    while (len) {
        ssize_t n = pread(fd, p, len, at);
        if (n < 0) {
            if (errno == EINTR) continue;
            return SP_ERR_IO;
        }
        if (n == 0) return SP_ERR_IO;
        p += n;
        len -= (size_t)n;
        at += n;
    }
    return SP_OK;
}

sp_err sp_volume_open(const sp_manifest *m, const char *store_path, sp_volume **out)
{
    *out = NULL;
    sp_volume *v = calloc(1, sizeof(*v));
    if (!v) return SP_ERR_NOMEM;
    v->m = m;
    for (int i = 0; i < CACHE_SLOTS; i++) v->slots[i].chunk = -1;
    v->fd = open(store_path, O_RDONLY | O_NOFOLLOW);
    if (v->fd < 0) {
        free(v);
        return SP_ERR_IO;
    }
    off_t end = lseek(v->fd, 0, SEEK_END);
    if (end < 0 || (uint64_t)end != (uint64_t)m->wanted_count * m->blocksize) {
        sp_volume_free(v);
        return SP_ERR_IO;
    }
    *out = v;
    return SP_OK;
}

/* reads plaintext dmg bytes, which must lie entirely inside kept filevault chunks */
static sp_err read_plain(sp_volume *v, uint64_t offset, size_t len, uint8_t *out)
{
    const sp_manifest *m = v->m;
    while (len) {
        uint64_t index = offset / m->blocksize;
        uint32_t within = (uint32_t)(offset % m->blocksize);
        size_t take = m->blocksize - within;
        if (take > len) take = len;
        if (index > UINT32_MAX) return SP_ERR_RANGE;
        int64_t rank = sp_wanted_rank(m, (uint32_t)index);
        if (rank < 0) return SP_ERR_RANGE;
        sp_err err = read_all(v->fd, out, take, (off_t)((uint64_t)rank * m->blocksize + within));
        if (err) return err;
        out += take;
        len -= take;
        offset += take;
    }
    return SP_OK;
}

static sp_err expand(sp_volume *v, uint32_t ci, slot *s)
{
    const sp_udif_chunk *c = &v->m->chunks[ci];
    size_t size = (size_t)c->sector_count * 512;
    if (!s->data || s->len < size) {
        uint8_t *p = realloc(s->data, size);
        if (!p) return SP_ERR_NOMEM;
        s->data = p;
    }
    s->len = size;
    s->chunk = -1;
    if (c->kind == SP_UDIF_ZERO || c->kind == SP_UDIF_IGNORE) {
        memset(s->data, 0, size);
    } else if (c->kind == SP_UDIF_RAW) {
        sp_err err = read_plain(v, c->comp_offset, size, s->data);
        if (err) return err;
    } else {
        if (c->comp_length > SP_MAX_EXPANDED_CHUNK * 2ull) return SP_ERR_FORMAT;
        if (v->comp_cap < c->comp_length) {
            uint8_t *p = realloc(v->comp, (size_t)c->comp_length);
            if (!p) return SP_ERR_NOMEM;
            v->comp = p;
            v->comp_cap = (size_t)c->comp_length;
        }
        sp_err err = read_plain(v, c->comp_offset, (size_t)c->comp_length, v->comp);
        if (err) return err;
        uLongf dest = (uLongf)size;
        int zr = uncompress(s->data, &dest, v->comp, (uLong)c->comp_length);
        if (zr != Z_OK) return SP_ERR_ZLIB;
        /* a short chunk would leave stale bytes from an earlier chunk in the slot */
        if (dest != size) return SP_ERR_FORMAT;
    }
    s->chunk = ci;
    return SP_OK;
}

static sp_err chunk_data(sp_volume *v, uint32_t ci, const slot **out)
{
    slot *victim = &v->slots[0];
    for (int i = 0; i < CACHE_SLOTS; i++) {
        slot *s = &v->slots[i];
        if (s->chunk == (int64_t)ci) {
            s->used = ++v->clock;
            *out = s;
            return SP_OK;
        }
        if (s->chunk < 0 || s->used < victim->used) victim = s;
    }
    sp_err err = expand(v, ci, victim);
    if (err) return err;
    victim->used = ++v->clock;
    *out = victim;
    return SP_OK;
}

static int64_t find_chunk(const sp_manifest *m, uint64_t sector)
{
    uint32_t lo = 0, hi = m->chunk_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (m->chunks[mid].sector <= sector) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) return -1;
    const sp_udif_chunk *c = &m->chunks[lo - 1];
    return sector < c->sector + c->sector_count ? (int64_t)(lo - 1) : -1;
}

sp_err sp_volume_read(sp_volume *v, uint64_t offset, uint32_t length, uint8_t *out)
{
    if (offset > UINT64_MAX - v->m->volume_offset - length) return SP_ERR_RANGE;
    uint64_t pos = v->m->volume_offset + offset;
    uint64_t end = pos + length;
    while (pos < end) {
        int64_t ci = find_chunk(v->m, pos / 512);
        if (ci < 0) return SP_ERR_RANGE;
        const slot *s;
        sp_err err = chunk_data(v, (uint32_t)ci, &s);
        if (err) return err;
        uint64_t within = pos - v->m->chunks[ci].sector * 512;
        uint64_t take = s->len - within;
        if (take > end - pos) take = end - pos;
        memcpy(out, s->data + within, (size_t)take);
        out += take;
        pos += take;
    }
    return SP_OK;
}

void sp_volume_free(sp_volume *v)
{
    if (!v) return;
    if (v->fd >= 0) close(v->fd);
    for (int i = 0; i < CACHE_SLOTS; i++) free(v->slots[i].data);
    free(v->comp);
    free(v);
}
