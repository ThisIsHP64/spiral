#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define MAGIC "SPMF"
#define VERSION 1u
#define TRAILER 32u

typedef struct {
    const uint8_t *p;
    size_t left;
} reader;

static int take(reader *r, size_t n, const uint8_t **out)
{
    if (n > r->left) {
        return 0;
    }
    *out = r->p;
    r->p += n;
    r->left -= n;
    return 1;
}

static int u8(reader *r, uint8_t *v)
{
    const uint8_t *p;
    if (!take(r, 1, &p)) return 0;
    *v = p[0];
    return 1;
}

static int u16(reader *r, uint16_t *v)
{
    const uint8_t *p;
    if (!take(r, 2, &p)) return 0;
    *v = (uint16_t)(p[0] | p[1] << 8);
    return 1;
}

static int u32(reader *r, uint32_t *v)
{
    const uint8_t *p;
    if (!take(r, 4, &p)) return 0;
    *v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return 1;
}

static int u64(reader *r, uint64_t *v)
{
    uint32_t lo, hi;
    if (!u32(r, &lo) || !u32(r, &hi)) return 0;
    *v = (uint64_t)hi << 32 | lo;
    return 1;
}

const char *sp_strerror(sp_err err)
{
    switch (err) {
    case SP_OK: return "ok";
    case SP_ERR_FORMAT: return "malformed manifest or firmware data";
    case SP_ERR_IO: return "chunk store input or output failed";
    case SP_ERR_NOMEM: return "out of memory";
    case SP_ERR_HASH: return "rebuilt data does not match its expected hash";
    case SP_ERR_CRYPTO: return "decryption failed";
    case SP_ERR_ZLIB: return "decompression failed";
    case SP_ERR_RANGE: return "data needed that the manifest did not keep";
    case SP_ERR_STATE: return "call made in the wrong order";
    case SP_ERR_PATH: return "unsafe entry path";
    }
    return "unknown error";
}

int sp_path_is_safe(const char *path)
{
    size_t len = strlen(path);
    if (len < 2 || len >= SP_MAX_PATH || path[0] != '/' || path[len - 1] == '/') {
        return 0;
    }
    const char *seg = path + 1;
    for (const char *c = path + 1;; c++) {
        if (*c == '/' || *c == '\0') {
            size_t n = (size_t)(c - seg);
            /* empty, "." and ".." components could escape or alias the install location */
            if (n == 0 || (n == 1 && seg[0] == '.') || (n == 2 && seg[0] == '.' && seg[1] == '.')) {
                return 0;
            }
            if (*c == '\0') {
                return 1;
            }
            seg = c + 1;
        } else if ((unsigned char)*c < 0x20 || *c == 0x7f) {
            return 0;
        }
    }
}

int64_t sp_wanted_rank(const sp_manifest *m, uint32_t index)
{
    uint32_t lo = 0, hi = m->wanted_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (m->wanted[mid] < index) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return (lo < m->wanted_count && m->wanted[lo] == index) ? (int64_t)lo : -1;
}

static int chunk_cmp(const void *a, const void *b)
{
    const sp_udif_chunk *x = a, *y = b;
    return (x->sector > y->sector) - (x->sector < y->sector);
}

/* counts list sizes in a first pass so the second pass can fill fixed pools without reallocating */
typedef struct {
    uint64_t ranges;
    uint64_t ops;
    uint64_t path_bytes;
} counts;

static sp_err read_ranges(reader *r, sp_range *pool, uint64_t *used, counts *c, const sp_range **out, uint32_t *count)
{
    uint32_t n;
    if (!u32(r, &n) || n > SP_MAX_RANGES) return SP_ERR_FORMAT;
    if (pool) {
        *out = pool + *used;
        *count = n;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint64_t off;
        uint32_t len;
        if (!u64(r, &off) || !u32(r, &len)) return SP_ERR_FORMAT;
        if (off > UINT64_MAX - len) return SP_ERR_FORMAT;
        if (pool) {
            pool[*used].offset = off;
            pool[*used].length = len;
            (*used)++;
        }
    }
    if (!pool) c->ranges += n;
    return SP_OK;
}

static sp_err read_entries(sp_manifest *m, reader r, counts *c, int fill)
{
    uint64_t range_used = 0, op_used = 0, path_used = 0;
    for (uint32_t i = 0; i < m->entry_count; i++) {
        sp_entry *e = fill ? &m->entries[i] : NULL;
        uint8_t type, flags, kind;
        uint16_t mode, path_len;
        uint32_t uid, gid;
        const uint8_t *path;
        if (!u8(&r, &type) || !u8(&r, &flags) || !u16(&r, &mode) || !u32(&r, &uid) || !u32(&r, &gid) ||
            !u16(&r, &path_len) || !take(&r, path_len, &path)) {
            return SP_ERR_FORMAT;
        }
        if (type < SP_ENTRY_DIR || type > SP_ENTRY_SYMLINK || (flags & ~SP_FLAG_SIGN) || path_len >= SP_MAX_PATH) {
            return SP_ERR_FORMAT;
        }
        if (memchr(path, 0, path_len)) return SP_ERR_PATH;
        if (fill) {
            char *dst = m->paths + path_used;
            memcpy(dst, path, path_len);
            dst[path_len] = '\0';
            if (!sp_path_is_safe(dst)) return SP_ERR_PATH;
            e->type = type;
            e->flags = flags;
            e->mode = mode;
            e->uid = uid;
            e->gid = gid;
            e->path = dst;
        }
        path_used += (uint64_t)path_len + 1;
        if (!fill) c->path_bytes += (uint64_t)path_len + 1;
        if (type == SP_ENTRY_DIR) {
            continue;
        }
        uint64_t size;
        const uint8_t *digest;
        if (!u64(&r, &size) || !take(&r, 32, &digest) || !u8(&r, &kind)) return SP_ERR_FORMAT;
        if (size > SP_MAX_FILE_SIZE) return SP_ERR_FORMAT;
        if (fill) {
            e->size = size;
            memcpy(e->sha256, digest, 32);
            e->source = kind;
        }
        sp_err err;
        sp_range *rpool = fill ? m->range_pool : NULL;
        const sp_range *dummy_r;
        uint32_t dummy_n;
        switch (kind) {
        case SP_SRC_RANGES:
            err = read_ranges(&r, rpool, &range_used, c, fill ? &e->ranges : &dummy_r, fill ? &e->range_count : &dummy_n);
            if (err) return err;
            break;
        case SP_SRC_DECMPFS:
            err = read_ranges(&r, rpool, &range_used, c, fill ? &e->ranges : &dummy_r, fill ? &e->range_count : &dummy_n);
            if (err) return err;
            err = read_ranges(&r, rpool, &range_used, c, fill ? &e->rsrc : &dummy_r, fill ? &e->rsrc_count : &dummy_n);
            if (err) return err;
            break;
        case SP_SRC_RECIPE: {
            uint32_t n;
            if (!u32(&r, &n) || n > SP_MAX_OPS) return SP_ERR_FORMAT;
            if (fill) {
                e->ops = m->op_pool + op_used;
                e->op_count = n;
            } else {
                c->ops += n;
            }
            for (uint32_t j = 0; j < n; j++) {
                uint8_t tag;
                sp_op op = {0};
                if (!u8(&r, &tag)) return SP_ERR_FORMAT;
                op.tag = tag;
                if (tag == SP_OP_COPY) {
                    if (!u64(&r, &op.offset) || !u32(&r, &op.length)) return SP_ERR_FORMAT;
                } else if (tag == SP_OP_LIT) {
                    if (!u32(&r, &op.length) || op.length > SP_MAX_LITERAL || !take(&r, op.length, &op.literal)) {
                        return SP_ERR_FORMAT;
                    }
                } else {
                    return SP_ERR_FORMAT;
                }
                if (fill) m->op_pool[op_used++] = op;
            }
            break;
        }
        default:
            return SP_ERR_FORMAT;
        }
    }
    return r.left == 0 ? SP_OK : SP_ERR_FORMAT;
}

sp_err sp_manifest_parse(const uint8_t *data, size_t len, sp_manifest **out)
{
    *out = NULL;
    if (len < 8 + TRAILER) return SP_ERR_FORMAT;

    uint8_t digest[32];
    sp_sha256 *h;
    sp_err err = sp_sha256_new(&h);
    if (err) return err;
    sp_sha256_update(h, data, len - TRAILER);
    sp_sha256_final(h, digest);
    sp_sha256_free(h);
    if (memcmp(digest, data + len - TRAILER, 32) != 0) return SP_ERR_FORMAT;

    sp_manifest *m = calloc(1, sizeof(*m));
    if (!m) return SP_ERR_NOMEM;
    m->data = malloc(len);
    if (!m->data) {
        free(m);
        return SP_ERR_NOMEM;
    }
    memcpy(m->data, data, len);
    m->len = len;
    err = SP_ERR_FORMAT;

    reader r = {m->data, len - TRAILER};
    const uint8_t *p;
    uint32_t version;
    uint16_t url_len;
    if (!take(&r, 4, &p) || memcmp(p, MAGIC, 4) != 0 || !u32(&r, &version) || version != VERSION) goto fail;

    sp_source_info *s = &m->source;
    if (!u64(&r, &s->ipsw_size) || !take(&r, 20, &p)) goto fail;
    memcpy(s->ipsw_sha1, p, 20);
    if (!u16(&r, &url_len) || url_len > SP_MAX_URL || !take(&r, url_len, &p)) goto fail;
    {
        char *url = malloc((size_t)url_len + 1);
        if (!url) {
            err = SP_ERR_NOMEM;
            goto fail;
        }
        memcpy(url, p, url_len);
        url[url_len] = '\0';
        s->url = url;
    }
    if (!u64(&r, &s->member_offset) || !u64(&r, &s->member_compressed_size) || !u64(&r, &s->member_size) ||
        !u64(&r, &s->stream_end)) goto fail;
    if (s->member_offset > s->ipsw_size || s->member_compressed_size > s->ipsw_size - s->member_offset ||
        s->stream_end > s->member_size) goto fail;

    if (!take(&r, SP_KEY_SIZE, &p)) goto fail;
    memcpy(m->key, p, SP_KEY_SIZE);
    if (!u32(&r, &m->blocksize) || !u64(&r, &m->vault_offset) || !u64(&r, &m->vault_size)) goto fail;
    if (m->blocksize < 512 || m->blocksize > 65536 || (m->blocksize & (m->blocksize - 1)) ||
        m->vault_offset > s->member_size || m->vault_size > s->member_size - m->vault_offset) goto fail;

    if (!u32(&r, &m->run_count) || m->run_count > SP_MAX_RUNS) goto fail;
    m->runs = calloc(m->run_count ? m->run_count : 1, sizeof(sp_run));
    if (!m->runs) {
        err = SP_ERR_NOMEM;
        goto fail;
    }
    uint64_t wanted_total = 0;
    uint64_t chunk_limit = (m->vault_size + m->blocksize - 1) / m->blocksize;
    for (uint32_t i = 0; i < m->run_count; i++) {
        if (!u32(&r, &m->runs[i].first) || !u32(&r, &m->runs[i].count) || m->runs[i].count == 0) goto fail;
        uint64_t end = (uint64_t)m->runs[i].first + m->runs[i].count;
        /* runs must ascend without overlap, because the stream writes kept chunks in arrival order */
        if (end > chunk_limit || (i && m->runs[i].first < (uint64_t)m->runs[i - 1].first + m->runs[i - 1].count)) goto fail;
        wanted_total += m->runs[i].count;
    }
    if (wanted_total > SP_MAX_RUNS * 4ull) goto fail;
    m->wanted_count = (uint32_t)wanted_total;
    m->wanted = malloc(sizeof(uint32_t) * (wanted_total ? wanted_total : 1));
    if (!m->wanted) {
        err = SP_ERR_NOMEM;
        goto fail;
    }
    for (uint32_t i = 0, k = 0; i < m->run_count; i++) {
        for (uint32_t j = 0; j < m->runs[i].count; j++) m->wanted[k++] = m->runs[i].first + j;
    }
    {
        uint64_t last_needed = m->wanted_count ? m->vault_offset + ((uint64_t)m->wanted[m->wanted_count - 1] + 1) * m->blocksize : 0;
        if (last_needed > s->stream_end && m->wanted_count) goto fail;
    }

    if (!u32(&r, &m->chunk_count) || m->chunk_count > SP_MAX_CHUNKS) goto fail;
    m->chunks = calloc(m->chunk_count ? m->chunk_count : 1, sizeof(sp_udif_chunk));
    if (!m->chunks) {
        err = SP_ERR_NOMEM;
        goto fail;
    }
    for (uint32_t i = 0; i < m->chunk_count; i++) {
        sp_udif_chunk *c = &m->chunks[i];
        if (!u32(&r, &c->kind) || !u64(&r, &c->sector) || !u64(&r, &c->sector_count) || !u64(&r, &c->comp_offset) ||
            !u64(&r, &c->comp_length)) goto fail;
        if (c->kind != SP_UDIF_ZERO && c->kind != SP_UDIF_RAW && c->kind != SP_UDIF_IGNORE && c->kind != SP_UDIF_ZLIB) goto fail;
        if (c->sector_count == 0 || c->sector_count > SP_MAX_EXPANDED_CHUNK / 512 || c->sector > UINT64_MAX / 512 - c->sector_count) goto fail;
        if (c->comp_offset > m->vault_size || c->comp_length > m->vault_size - c->comp_offset) goto fail;
        if (c->kind == SP_UDIF_RAW && c->comp_length < c->sector_count * 512) goto fail;
    }
    qsort(m->chunks, m->chunk_count, sizeof(sp_udif_chunk), chunk_cmp);
    for (uint32_t i = 1; i < m->chunk_count; i++) {
        if (m->chunks[i].sector < m->chunks[i - 1].sector + m->chunks[i - 1].sector_count) goto fail;
    }
    if (!u64(&r, &m->volume_offset)) goto fail;

    if (!u32(&r, &m->entry_count) || m->entry_count > SP_MAX_ENTRIES) goto fail;
    counts c = {0, 0, 0};
    err = read_entries(m, r, &c, 0);
    if (err) goto fail;
    if (c.ranges > SP_MAX_RANGES * 4ull || c.ops > SP_MAX_OPS) {
        err = SP_ERR_FORMAT;
        goto fail;
    }
    m->entries = calloc(m->entry_count ? m->entry_count : 1, sizeof(sp_entry));
    m->paths = malloc(c.path_bytes ? c.path_bytes : 1);
    m->range_pool = calloc(c.ranges ? c.ranges : 1, sizeof(sp_range));
    m->op_pool = calloc(c.ops ? c.ops : 1, sizeof(sp_op));
    if (!m->entries || !m->paths || !m->range_pool || !m->op_pool) {
        err = SP_ERR_NOMEM;
        goto fail;
    }
    err = read_entries(m, r, &c, 1);
    if (err) goto fail;

    *out = m;
    return SP_OK;

fail:
    sp_manifest_free(m);
    return err ? err : SP_ERR_FORMAT;
}

void sp_manifest_free(sp_manifest *m)
{
    if (!m) return;
    free((char *)m->source.url);
    free(m->runs);
    free(m->wanted);
    free(m->chunks);
    free(m->entries);
    free(m->paths);
    free(m->range_pool);
    free(m->op_pool);
    free(m->data);
    free(m);
}

const sp_source_info *sp_manifest_source(const sp_manifest *m)
{
    return &m->source;
}

uint32_t sp_manifest_entry_count(const sp_manifest *m)
{
    return m->entry_count;
}

const sp_entry *sp_manifest_entry(const sp_manifest *m, uint32_t index)
{
    return index < m->entry_count ? &m->entries[index] : NULL;
}

uint64_t sp_manifest_store_size(const sp_manifest *m)
{
    return (uint64_t)m->wanted_count * m->blocksize;
}
