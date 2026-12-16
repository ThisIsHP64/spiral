/*
 * host tests for libspiral.
 *
 *   spiral_test                       unit tests only
 *   spiral_test manifest.spmf         plus parser robustness against mutated manifests
 *   spiral_test manifest.spmf ipsw    plus the full device pipeline against the real firmware
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../src/internal.h"

static int failures;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                   \
        }                                                                 \
    } while (0)

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    struct stat st;
    if (fstat(fileno(f), &st) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)st.st_size + 1);
    if (buf && fread(buf, 1, (size_t)st.st_size, f) != (size_t)st.st_size) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *len = (size_t)st.st_size;
    return buf;
}

static void reseal(uint8_t *data, size_t len)
{
    sp_sha256 *h;
    if (sp_sha256_new(&h) != SP_OK) abort();
    sp_sha256_update(h, data, len - 32);
    sp_sha256_final(h, data + len - 32);
    sp_sha256_free(h);
}

static void test_paths(void)
{
    CHECK(sp_path_is_safe("/System/Library/Assistant"));
    CHECK(sp_path_is_safe("/Applications/Preferences.app/5.0~General Assistant.plist"));
    CHECK(!sp_path_is_safe(""));
    CHECK(!sp_path_is_safe("/"));
    CHECK(!sp_path_is_safe("relative/path"));
    CHECK(!sp_path_is_safe("/a//b"));
    CHECK(!sp_path_is_safe("/a/./b"));
    CHECK(!sp_path_is_safe("/a/../etc/passwd"));
    CHECK(!sp_path_is_safe("/a/.."));
    CHECK(!sp_path_is_safe("/a/b/"));
    CHECK(!sp_path_is_safe("/a/\nb"));
    CHECK(sp_path_is_safe("/a/..b/.c"));
}

static void test_garbage(void)
{
    sp_manifest *m = NULL;
    uint8_t junk[64] = {0};
    CHECK(sp_manifest_parse(junk, sizeof(junk), &m) == SP_ERR_FORMAT && m == NULL);
    memcpy(junk, "SPMF", 4);
    reseal(junk, sizeof(junk));
    CHECK(sp_manifest_parse(junk, sizeof(junk), &m) == SP_ERR_FORMAT && m == NULL);
    CHECK(sp_manifest_parse(junk, 10, &m) == SP_ERR_FORMAT);
}

/* the parser must reject or survive any resealed mutation without crashing; run under asan to mean anything */
static void test_mutations(const uint8_t *good, size_t len)
{
    sp_manifest *m = NULL;
    CHECK(sp_manifest_parse(good, len, &m) == SP_OK);
    sp_manifest_free(m);

    uint8_t *copy = malloc(len);
    memcpy(copy, good, len);
    copy[len / 2] ^= 1;
    CHECK(sp_manifest_parse(copy, len, &m) == SP_ERR_FORMAT);

    for (size_t cut = 0; cut < len; cut += len / 97 + 1) {
        memcpy(copy, good, cut);
        reseal(copy, cut < 40 ? 40 : cut);
        if (sp_manifest_parse(copy, cut < 40 ? 40 : cut, &m) == SP_OK) {
            failures++;
            fprintf(stderr, "truncated manifest of %zu bytes parsed\n", cut);
            sp_manifest_free(m);
        }
    }

    srand(1234);
    int accepted = 0;
    for (int i = 0; i < 4000; i++) {
        memcpy(copy, good, len);
        int flips = 1 + rand() % 4;
        for (int k = 0; k < flips; k++) {
            /* bias toward the header and tables, where lengths and counts live */
            size_t at = (i & 1) ? (size_t)rand() % (len - 32) : (size_t)rand() % (len < 4096 ? len - 32 : 4096);
            copy[at] = (uint8_t)rand();
        }
        reseal(copy, len);
        if (sp_manifest_parse(copy, len, &m) == SP_OK) {
            accepted++;
            for (uint32_t j = 0; j < sp_manifest_entry_count(m); j++) {
                const sp_entry *e = sp_manifest_entry(m, j);
                CHECK(sp_path_is_safe(e->path));
            }
            sp_manifest_free(m);
        }
    }
    printf("mutations: %d of 4000 still parsed (data bytes changed), none crashed\n", accepted);
    free(copy);
}

typedef struct {
    uint64_t bytes;
} count_ctx;

static sp_err count_sink(void *ctx, const uint8_t *data, size_t len)
{
    (void)data;
    ((count_ctx *)ctx)->bytes += len;
    return SP_OK;
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void test_pipeline(const uint8_t *mdata, size_t mlen, const char *ipsw, const char *store)
{
    sp_manifest *m = NULL;
    if (sp_manifest_parse(mdata, mlen, &m) != SP_OK) {
        CHECK(!"manifest parses");
        return;
    }
    const sp_source_info *src = sp_manifest_source(m);
    FILE *f = fopen(ipsw, "rb");
    CHECK(f != NULL);
    if (!f) {
        sp_manifest_free(m);
        return;
    }
    sp_stream *s = NULL;
    CHECK(sp_stream_open(m, store, &s) == SP_OK);
    double t0 = now();
    fseeko(f, (off_t)src->member_offset, SEEK_SET);
    static uint8_t buf[1 << 20];
    uint64_t left = src->member_compressed_size, read_total = 0;
    while (left && !sp_stream_complete(s)) {
        size_t want = left < sizeof(buf) ? (size_t)left : sizeof(buf);
        size_t n = fread(buf, 1, want, f);
        if (n == 0) break;
        left -= n;
        read_total += n;
        sp_err err = sp_stream_feed(s, buf, n);
        if (err) {
            fprintf(stderr, "feed: %s\n", sp_strerror(err));
            failures++;
            break;
        }
    }
    fclose(f);
    CHECK(sp_stream_finish(s) == SP_OK);
    printf("stream: read %llu of %llu compressed bytes, inflated %llu, %.1fs\n", (unsigned long long)read_total,
           (unsigned long long)src->member_compressed_size, (unsigned long long)sp_stream_inflated(s), now() - t0);
    sp_stream_free(s);

    /* the store must not be readable by other users since it holds decrypted firmware */
    struct stat st;
    CHECK(stat(store, &st) == 0 && (st.st_mode & 077) == 0);

    sp_volume *v = NULL;
    CHECK(sp_volume_open(m, store, &v) == SP_OK);
    if (!v) {
        sp_manifest_free(m);
        return;
    }
    t0 = now();
    uint32_t built = 0, dirs = 0;
    uint64_t total = 0;
    for (uint32_t i = 0; i < sp_manifest_entry_count(m); i++) {
        const sp_entry *e = sp_manifest_entry(m, i);
        if (e->type == SP_ENTRY_DIR) {
            dirs++;
            continue;
        }
        count_ctx c = {0};
        sp_err err = sp_build_entry(v, e, count_sink, &c);
        if (err) {
            fprintf(stderr, "%s: %s\n", e->path, sp_strerror(err));
            failures++;
            continue;
        }
        built++;
        total += c.bytes;
    }
    printf("build: %u entries verified (%llu bytes), %u dirs, %.1fs\n", built, (unsigned long long)total, dirs,
           now() - t0);
    sp_volume_free(v);

    /* corrupting one stored chunk must surface as a failure, never as silently wrong output */
    FILE *sf = fopen(store, "r+b");
    CHECK(sf != NULL);
    if (sf) {
        fseeko(sf, 0, SEEK_END);
        off_t size = ftello(sf);
        int caught = 0;
        for (off_t at = 0; at < size; at += size / 8) {
            int ch;
            fseeko(sf, at, SEEK_SET);
            ch = fgetc(sf);
            fseeko(sf, at, SEEK_SET);
            fputc(ch ^ 0x55, sf);
        }
        fclose(sf);
        CHECK(sp_volume_open(m, store, &v) == SP_OK);
        for (uint32_t i = 0; v && i < sp_manifest_entry_count(m); i++) {
            const sp_entry *e = sp_manifest_entry(m, i);
            if (e->type != SP_ENTRY_DIR && sp_build_entry(v, e, NULL, NULL) != SP_OK) caught++;
        }
        sp_volume_free(v);
        printf("tamper: %d entries rejected after corrupting the store\n", caught);
        CHECK(caught > 0);
    }
    unlink(store);
    sp_manifest_free(m);
}

int main(int argc, char **argv)
{
    test_paths();
    test_garbage();
    if (argc >= 2) {
        size_t len;
        uint8_t *data = slurp(argv[1], &len);
        CHECK(data != NULL && len > 40);
        if (data && len > 40) {
            test_mutations(data, len);
            if (argc >= 3) {
                char store[4096];
                const char *dir = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
                snprintf(store, sizeof(store), "%s/spiral-store-%d.bin", dir, (int)getpid());
                test_pipeline(data, len, argv[2], store);
            }
        }
        free(data);
    }
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("all libspiral tests passed\n");
    return 0;
}
