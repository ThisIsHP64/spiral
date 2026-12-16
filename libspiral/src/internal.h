#ifndef SPIRAL_INTERNAL_H
#define SPIRAL_INTERNAL_H

#include "spiral.h"

/* limits sit far above what 9b206 needs; they exist so a corrupt manifest cannot drive huge allocations */
#define SP_MAX_ENTRIES 200000u
#define SP_MAX_RANGES (1u << 20)
#define SP_MAX_OPS (1u << 22)
#define SP_MAX_LITERAL (1u << 20)
#define SP_MAX_CHUNKS (1u << 20)
#define SP_MAX_RUNS (1u << 20)
#define SP_MAX_URL 2048u
#define SP_MAX_PATH 1024u
#define SP_MAX_FILE_SIZE (64ull << 20)
#define SP_MAX_EXPANDED_CHUNK (4u << 20)
#define SP_MAX_XATTR (64u << 10)
#define SP_DECMPFS_BLOCK (64u << 10)
#define SP_KEY_SIZE 36

#define SP_UDIF_ZERO 0x00000000u
#define SP_UDIF_RAW 0x00000001u
#define SP_UDIF_IGNORE 0x00000002u
#define SP_UDIF_ZLIB 0x80000005u

typedef struct {
    uint32_t kind;
    uint64_t sector;
    uint64_t sector_count;
    uint64_t comp_offset;
    uint64_t comp_length;
} sp_udif_chunk;

typedef struct {
    uint32_t first;
    uint32_t count;
} sp_run;

struct sp_manifest {
    uint8_t *data;
    size_t len;
    sp_source_info source;
    uint8_t key[SP_KEY_SIZE];
    uint32_t blocksize;
    uint64_t vault_offset;
    uint64_t vault_size;
    sp_run *runs;
    uint32_t run_count;
    uint32_t *wanted;       /* every wanted chunk index, ascending, flattened from runs */
    uint32_t wanted_count;
    sp_udif_chunk *chunks;  /* sorted by sector */
    uint32_t chunk_count;
    uint64_t volume_offset;
    sp_entry *entries;
    uint32_t entry_count;
    char *paths;
    sp_range *range_pool;
    sp_op *op_pool;
};

/* crypto backends: commoncrypto on apple platforms, openssl elsewhere */
sp_err sp_aes128_cbc_decrypt(const uint8_t key[16], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len);
sp_err sp_hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len, uint8_t out[20]);

typedef struct sp_sha256 sp_sha256;
sp_err sp_sha256_new(sp_sha256 **out);
void sp_sha256_update(sp_sha256 *h, const uint8_t *data, size_t len);
void sp_sha256_final(sp_sha256 *h, uint8_t out[32]);
void sp_sha256_free(sp_sha256 *h);

/* rank of a chunk index among the wanted chunks, or -1 when it was not kept */
int64_t sp_wanted_rank(const sp_manifest *m, uint32_t index);

#endif
