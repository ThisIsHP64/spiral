#ifndef SPIRALD_H
#define SPIRALD_H

#include <CoreFoundation/CoreFoundation.h>
#include <stdint.h>

#include "spiral.h"
#include "../shared/SpiralShared.h"
#include "messages.h"

#define SPIRALD_MANIFEST SPIRAL_ROOT_DIR "/manifest.spmf"
#define SPIRALD_LOCK SPIRAL_ROOT_DIR "/lock"
#define SPIRALD_LOG SPIRAL_ROOT_DIR "/spirald.log"
/* the marker moves here while removal runs, so a crash mid removal can be finished later */
#define SPIRALD_REMOVING SPIRAL_ROOT_DIR "/removing"
#define SPIRALD_STAGING_PREFIX SPIRAL_ROOT_DIR "/staging"
/* decrypted chunks go on the data partition, which has room; the root partition often does not */
#define SPIRALD_CACHE_DIR "/var/root/Library/Caches/Spiral"
#define SPIRALD_STORE SPIRALD_CACHE_DIR "/store"
#define SPIRALD_LAUNCHD_DIR "/Library/LaunchDaemons"
#define SPIRALD_LDID "/usr/bin/ldid"
#define SPIRALD_LAUNCHCTL "/bin/launchctl"

#define MOBILE_UID 501

typedef enum { FETCH_OK = 0, FETCH_FAILED, FETCH_CANCELLED } fetch_result;

/* spirald.c */
void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void status_set(const char *state, double progress, const char *detail, const char *error, int needs_respring);
/* non zero once a cancel request has arrived; checked often during long work */
int cancel_requested(void);
int run_tool(const char *path, const char *const argv[]);

/* fetch.c: feeds the rootfs member to the stream from apple's server or a local file */
fetch_result fetch_remote(const sp_manifest *m, sp_stream *s, char *err, size_t errlen);
fetch_result fetch_local(const sp_manifest *m, sp_stream *s, const char *ipsw, char *err, size_t errlen);

/* install.c */
int install_payload(const char *local_ipsw, char *err, size_t errlen);
int remove_payload(char *err, size_t errlen);
int payload_installed(void);
void cleanup_leftovers(void);

#endif
