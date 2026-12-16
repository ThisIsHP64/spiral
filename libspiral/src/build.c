#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "internal.h"

#define DECMPFS_MAGIC 0x636d7066u
#define DECMPFS_HEADER 16u
#define DECMPFS_INLINE 3u
#define DECMPFS_RESOURCE 4u
#define RSRC_HEADER 16u
#define PIECE (64u << 10)

/* wraps the caller's sink so every byte is hashed and counted on its way out */
typedef struct {
    sp_sink sink;
    void *ctx;
    sp_sha256 *hash;
    uint64_t written;
    uint64_t limit;
} out_t;

static sp_err emit(out_t *o, const uint8_t *p, size_t n)
{
    if (n > o->limit - o->written) return SP_ERR_HASH;
    o->written += n;
    sp_sha256_update(o->hash, p, n);
    return o->sink ? o->sink(o->ctx, p, n) : SP_OK;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24;
}

static sp_err gather(sp_volume *v, const sp_range *r, uint32_t count, uint64_t cap, uint8_t **out, size_t *len)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        total += r[i].length;
        if (total > cap) return SP_ERR_FORMAT;
    }
    uint8_t *buf = malloc(total ? (size_t)total : 1);
    if (!buf) return SP_ERR_NOMEM;
    size_t at = 0;
    for (uint32_t i = 0; i < count; i++) {
        sp_err err = sp_volume_read(v, r[i].offset, r[i].length, buf + at);
        if (err) {
            free(buf);
            return err;
        }
        at += r[i].length;
    }
    *out = buf;
    *len = (size_t)total;
    return SP_OK;
}

/* one decmpfs block: zlib, or stored raw behind a marker byte whose low nibble is 0xf */
static sp_err emit_block(out_t *o, const uint8_t *p, size_t n, uint8_t *scratch, size_t scratch_cap)
{
    if (n == 0) return SP_OK;
    if (p[0] == 0xff || (p[0] & 0x0f) == 0x0f) return emit(o, p + 1, n - 1);
    uLongf dest = (uLongf)scratch_cap;
    if (uncompress(scratch, &dest, p, (uLong)n) != Z_OK) return SP_ERR_ZLIB;
    return emit(o, scratch, dest);
}

static sp_err build_decmpfs(sp_volume *v, const sp_entry *e, out_t *o)
{
    uint8_t *xattr = NULL, *rsrc = NULL, *scratch = NULL;
    size_t xlen = 0, rlen = 0;
    sp_err err = gather(v, e->ranges, e->range_count, SP_MAX_XATTR, &xattr, &xlen);
    if (err) return err;
    err = SP_ERR_FORMAT;
    if (xlen < DECMPFS_HEADER || le32(xattr) != DECMPFS_MAGIC) goto done;
    uint32_t kind = le32(xattr + 4);
    uint64_t size = (uint64_t)le32(xattr + 8) | (uint64_t)le32(xattr + 12) << 32;
    if (size != e->size) goto done;

    if (kind == DECMPFS_INLINE) {
        if (e->rsrc_count) goto done;
        /* an inline payload cannot exceed the attribute, so the attribute size bounds the output too */
        scratch = malloc(e->size ? (size_t)e->size : 1);
        if (!scratch) {
            err = SP_ERR_NOMEM;
            goto done;
        }
        err = emit_block(o, xattr + DECMPFS_HEADER, xlen - DECMPFS_HEADER, scratch, (size_t)e->size);
    } else if (kind == DECMPFS_RESOURCE) {
        err = gather(v, e->rsrc, e->rsrc_count, SP_MAX_FILE_SIZE, &rsrc, &rlen);
        if (err) goto done;
        err = SP_ERR_FORMAT;
        if (rlen < RSRC_HEADER) goto done;
        uint64_t table = (uint64_t)be32(rsrc) + 4;
        if (table + 4 > rlen) goto done;
        uint32_t count = le32(rsrc + table);
        if (count > (rlen - table - 4) / 8) goto done;
        scratch = malloc(SP_DECMPFS_BLOCK);
        if (!scratch) {
            err = SP_ERR_NOMEM;
            goto done;
        }
        err = SP_OK;
        for (uint32_t i = 0; i < count && !err; i++) {
            const uint8_t *ent = rsrc + table + 4 + 8ull * i;
            uint64_t start = table + le32(ent);
            uint64_t blen = le32(ent + 4);
            if (start > rlen || blen > rlen - start) {
                err = SP_ERR_FORMAT;
                break;
            }
            err = emit_block(o, rsrc + start, (size_t)blen, scratch, SP_DECMPFS_BLOCK);
        }
    }

done:
    free(xattr);
    free(rsrc);
    free(scratch);
    return err;
}

static sp_err copy_ranges(sp_volume *v, const sp_range *r, uint32_t count, out_t *o, uint8_t *buf)
{
    for (uint32_t i = 0; i < count; i++) {
        uint64_t off = r[i].offset;
        uint32_t left = r[i].length;
        while (left) {
            uint32_t n = left > PIECE ? PIECE : left;
            sp_err err = sp_volume_read(v, off, n, buf);
            if (err) return err;
            err = emit(o, buf, n);
            if (err) return err;
            off += n;
            left -= n;
        }
    }
    return SP_OK;
}

static sp_err build_recipe(sp_volume *v, const sp_entry *e, out_t *o, uint8_t *buf)
{
    for (uint32_t i = 0; i < e->op_count; i++) {
        const sp_op *op = &e->ops[i];
        sp_err err;
        if (op->tag == SP_OP_LIT) {
            err = emit(o, op->literal, op->length);
        } else {
            sp_range r = {op->offset, op->length};
            err = copy_ranges(v, &r, 1, o, buf);
        }
        if (err) return err;
    }
    return SP_OK;
}

sp_err sp_build_entry(sp_volume *v, const sp_entry *e, sp_sink sink, void *ctx)
{
    if (e->type == SP_ENTRY_DIR) return SP_OK;
    out_t o = {sink, ctx, NULL, 0, e->size};
    sp_err err = sp_sha256_new(&o.hash);
    if (err) return err;
    uint8_t *buf = malloc(PIECE);
    if (!buf) {
        sp_sha256_free(o.hash);
        return SP_ERR_NOMEM;
    }
    switch (e->source) {
    case SP_SRC_RANGES:
        err = copy_ranges(v, e->ranges, e->range_count, &o, buf);
        break;
    case SP_SRC_DECMPFS:
        err = build_decmpfs(v, e, &o);
        break;
    case SP_SRC_RECIPE:
        err = build_recipe(v, e, &o, buf);
        break;
    default:
        err = SP_ERR_FORMAT;
    }
    uint8_t digest[32];
    sp_sha256_final(o.hash, digest);
    sp_sha256_free(o.hash);
    free(buf);
    if (err) return err;
    if (o.written != e->size || memcmp(digest, e->sha256, 32) != 0) return SP_ERR_HASH;
    return SP_OK;
}
