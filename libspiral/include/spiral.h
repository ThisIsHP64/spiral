/*
 * libspiral: the on-device half of the spiral installer.
 *
 * it parses the binary manifest (spmf, see host/spiral_host/binmanifest.py),
 * consumes the deflated rootfs member of the ipsw in one forward pass while
 * keeping only the encrypted chunks the manifest lists, then rebuilds each
 * payload entry and checks its sha256. it does no networking and writes no
 * files except the chunk store, so the installer decides where bytes go.
 */
#ifndef SPIRAL_H
#define SPIRAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SP_OK = 0,
    SP_ERR_FORMAT,  /* manifest or firmware data is malformed */
    SP_ERR_IO,      /* the chunk store could not be read or written */
    SP_ERR_NOMEM,
    SP_ERR_HASH,    /* a rebuilt entry does not match its manifest hash */
    SP_ERR_CRYPTO,
    SP_ERR_ZLIB,
    SP_ERR_RANGE,   /* a read needs data the manifest did not ask to keep */
    SP_ERR_STATE,   /* call made in the wrong order, such as reading before the stream finished */
    SP_ERR_PATH,    /* an entry path is not a safe absolute path */
} sp_err;

const char *sp_strerror(sp_err err);

enum { SP_ENTRY_DIR = 1, SP_ENTRY_FILE = 2, SP_ENTRY_SYMLINK = 3 };
enum { SP_SRC_NONE = 0, SP_SRC_RANGES = 1, SP_SRC_DECMPFS = 2, SP_SRC_RECIPE = 3 };
enum { SP_OP_COPY = 0, SP_OP_LIT = 1 };
#define SP_FLAG_SIGN 0x1

typedef struct {
    uint64_t offset;
    uint32_t length;
} sp_range;

typedef struct {
    uint8_t tag;
    uint32_t length;
    uint64_t offset;         /* volume offset for copy ops */
    const uint8_t *literal;  /* points into the manifest for literal ops */
} sp_op;

typedef struct {
    uint8_t type;
    uint8_t flags;
    uint16_t mode;
    uint32_t uid;
    uint32_t gid;
    const char *path;
    uint64_t size;
    uint8_t sha256[32];
    uint8_t source;
    const sp_range *ranges;  /* plain ranges, or the decmpfs attribute */
    uint32_t range_count;
    const sp_range *rsrc;    /* decmpfs resource fork, empty for inline data */
    uint32_t rsrc_count;
    const sp_op *ops;
    uint32_t op_count;
} sp_entry;

typedef struct {
    uint64_t ipsw_size;
    uint8_t ipsw_sha1[20];
    const char *url;
    uint64_t member_offset;          /* where the deflated rootfs starts inside the ipsw */
    uint64_t member_compressed_size;
    uint64_t member_size;
    uint64_t stream_end;             /* inflated bytes after which every wanted chunk has been seen */
} sp_source_info;

typedef struct sp_manifest sp_manifest;

/* copies the buffer, so the caller may free it after the call */
sp_err sp_manifest_parse(const uint8_t *data, size_t len, sp_manifest **out);
void sp_manifest_free(sp_manifest *m);
const sp_source_info *sp_manifest_source(const sp_manifest *m);
uint32_t sp_manifest_entry_count(const sp_manifest *m);
const sp_entry *sp_manifest_entry(const sp_manifest *m, uint32_t index);
/* bytes the chunk store will hold once streaming completes, for free space checks */
uint64_t sp_manifest_store_size(const sp_manifest *m);

typedef struct sp_stream sp_stream;

/* the store is created with mode 0600 and receives only the wanted decrypted chunks */
sp_err sp_stream_open(const sp_manifest *m, const char *store_path, sp_stream **out);
/* feed the raw deflated member bytes in order, starting at member_offset */
sp_err sp_stream_feed(sp_stream *s, const uint8_t *data, size_t len);
/* non zero once every wanted chunk is in the store, so the download can stop */
int sp_stream_complete(const sp_stream *s);
uint64_t sp_stream_inflated(const sp_stream *s);
sp_err sp_stream_finish(sp_stream *s);
void sp_stream_free(sp_stream *s);

typedef struct sp_volume sp_volume;

sp_err sp_volume_open(const sp_manifest *m, const char *store_path, sp_volume **out);
sp_err sp_volume_read(sp_volume *v, uint64_t offset, uint32_t length, uint8_t *out);
void sp_volume_free(sp_volume *v);

/* receives rebuilt bytes in order; a non zero return aborts the build with that error */
typedef sp_err (*sp_sink)(void *ctx, const uint8_t *data, size_t len);

/* streams an entry's bytes to the sink, then fails with a hash error if the result does not match.
 * the sink sees every byte before the hash is known, so callers must stage output and only
 * commit it after success. */
sp_err sp_build_entry(sp_volume *v, const sp_entry *e, sp_sink sink, void *ctx);

/* absolute, no empty, "." or ".." components, no control bytes, shorter than 1024 bytes */
int sp_path_is_safe(const char *path);

#ifdef __cplusplus
}
#endif

#endif
