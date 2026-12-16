/*
 * device check for libspiral. executables linked by this toolchain need an ios 7 loader,
 * so the harness is a dylib whose constructor runs inside a stock binary:
 *
 *   SPIRAL_SPMF=/path/m.spmf SPIRAL_STORE=/path/store DYLD_INSERT_LIBRARIES=harness.dylib /bin/sh -c true < member.bin
 *
 * stdin carries the raw ipsw bytes starting at the rootfs member.
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "spiral.h"

static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

static sp_err null_sink(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
    return SP_OK;
}

static int run(const char *spmf, const char *store)
{
    FILE *f = fopen(spmf, "rb");
    if (!f) return 2;
    struct stat st;
    fstat(fileno(f), &st);
    uint8_t *data = malloc((size_t)st.st_size);
    size_t got = fread(data, 1, (size_t)st.st_size, f);
    fclose(f);
    sp_manifest *m = NULL;
    sp_err err = sp_manifest_parse(data, got, &m);
    free(data);
    if (err) {
        printf("parse: %s\n", sp_strerror(err));
        return 1;
    }
    sp_stream *s = NULL;
    if ((err = sp_stream_open(m, store, &s))) {
        printf("open store: %s\n", sp_strerror(err));
        return 1;
    }
    static uint8_t buf[1 << 18];
    double t0 = now();
    unsigned long long total = 0;
    while (!sp_stream_complete(s)) {
        ssize_t n = read(0, buf, sizeof(buf));
        if (n <= 0) break;
        total += (unsigned long long)n;
        if ((err = sp_stream_feed(s, buf, (size_t)n))) break;
    }
    if (!err) err = sp_stream_finish(s);
    sp_stream_free(s);
    printf("stream: %s, %llu bytes in %.1fs\n", sp_strerror(err), total, now() - t0);
    if (err) return 1;

    sp_volume *v = NULL;
    if ((err = sp_volume_open(m, store, &v))) {
        printf("volume: %s\n", sp_strerror(err));
        return 1;
    }
    t0 = now();
    unsigned ok = 0, bad = 0;
    for (uint32_t i = 0; i < sp_manifest_entry_count(m); i++) {
        const sp_entry *e = sp_manifest_entry(m, i);
        if (e->type == SP_ENTRY_DIR) continue;
        if ((err = sp_build_entry(v, e, null_sink, NULL))) {
            printf("%s: %s\n", e->path, sp_strerror(err));
            bad++;
        } else {
            ok++;
        }
    }
    printf("build: %u verified, %u failed, %.1fs\n", ok, bad, now() - t0);
    sp_volume_free(v);
    sp_manifest_free(m);
    unlink(store);
    return bad ? 1 : 0;
}

__attribute__((constructor)) static void harness(void)
{
    const char *spmf = getenv("SPIRAL_SPMF");
    const char *store = getenv("SPIRAL_STORE");
    if (!spmf || !store) return;
    int rc = run(spmf, store);
    fflush(stdout);
    _exit(rc);
}
