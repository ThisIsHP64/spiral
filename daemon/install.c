#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>

#include "spirald.h"

#define MAX_SYMLINK 1024
#define SPACE_MARGIN (16ull << 20)
#define FETCH_ATTEMPTS 3

/* every path spirald creates goes in this record, so removal deletes exactly those and nothing else */
typedef struct {
    char kind;   /* D directory, F file, L symlink, J launchd job */
    char *path;
} rec_item;

typedef struct {
    rec_item *items;
    size_t count;
    size_t cap;
} record;

typedef struct {
    const char *label;
    const char *program;
    const char *extra_arg;
    const char *const *mach_services;
    int run_at_load;
    int interactive;
} job_def;

/* mirrors the 4s jobs; spiral authors these instead of copying apple's plists */
static const char *const assistantd_services[] = {"com.apple.assistant.client", "com.apple.assistant.dictation",
                                                  "com.apple.assistant.settings", "com.apple.assistant.sync", NULL};
static const char *const service_services[] = {"com.apple.assistant_service", NULL};
static const char *const analyzer_services[] = {"com.apple.assistant.analyzer", NULL};

static const job_def jobs[] = {
    {"com.apple.assistantd", "/System/Library/PrivateFrameworks/AssistantServices.framework/assistantd", NULL,
     assistantd_services, 1, 1},
    {"com.apple.assistant_service", "/System/Library/PrivateFrameworks/AssistantServices.framework/assistant_service",
     NULL, service_services, 0, 1},
    {"com.apple.assistant.analyzer", "/System/Library/PrivateFrameworks/AssistantServices.framework/assistant_analyzer",
     "-s", analyzer_services, 0, 0},
};
#define JOB_COUNT (sizeof(jobs) / sizeof(jobs[0]))

static void job_path(const job_def *j, char *out, size_t len)
{
    snprintf(out, len, "%s/%s.plist", SPIRALD_LAUNCHD_DIR, j->label);
}

static int rec_add(record *r, char kind, const char *path)
{
    if (r->count == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 256;
        rec_item *p = realloc(r->items, cap * sizeof(rec_item));
        if (!p) return -1;
        r->items = p;
        r->cap = cap;
    }
    r->items[r->count].kind = kind;
    r->items[r->count].path = strdup(path);
    if (!r->items[r->count].path) return -1;
    r->count++;
    return 0;
}

static void rec_free(record *r)
{
    for (size_t i = 0; i < r->count; i++) free(r->items[i].path);
    free(r->items);
    memset(r, 0, sizeof(*r));
}

static int write_file_atomic(const char *path, const void *data, size_t len, mode_t mode)
{
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
    if (fd < 0) return -1;
    const uint8_t *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            unlink(tmp);
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    if (fchmod(fd, mode) != 0 || fchown(fd, 0, 0) != 0 || fsync(fd) != 0 || close(fd) != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int rec_save(const record *r, const char *path)
{
    size_t len = 0;
    for (size_t i = 0; i < r->count; i++) len += strlen(r->items[i].path) + 3;
    char *buf = malloc(len + 1);
    if (!buf) return -1;
    char *p = buf;
    for (size_t i = 0; i < r->count; i++) p += sprintf(p, "%c %s\n", r->items[i].kind, r->items[i].path);
    int rc = write_file_atomic(path, buf, (size_t)(p - buf), 0644);
    free(buf);
    return rc;
}

static int rec_load(const char *path, record *r)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || st.st_size > (8 << 20)) {
        close(fd);
        return -1;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    ssize_t n = buf ? read(fd, buf, (size_t)st.st_size) : -1;
    close(fd);
    if (n != st.st_size) {
        free(buf);
        return -1;
    }
    buf[n] = '\0';
    int rc = 0;
    for (char *line = buf, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        if (strlen(line) < 3 || line[1] != ' ' || !strchr("DFLJ", line[0]) || rec_add(r, line[0], line + 2) != 0) {
            rc = -1;
            break;
        }
    }
    free(buf);
    return rc;
}

static int exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static int is_dir(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int payload_installed(void)
{
    struct stat st;
    return lstat(SPIRAL_INSTALLED_MARKER, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0;
}

static void remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *de;
        while (d && (de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char child[1100];
            snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
            remove_tree(child);
        }
        if (d) closedir(d);
        rmdir(path);
    } else {
        unlink(path);
    }
}

void cleanup_leftovers(void)
{
    DIR *d = opendir(SPIRAL_ROOT_DIR);
    struct dirent *de;
    while (d && (de = readdir(d))) {
        if (strncmp(de->d_name, "staging", 7) == 0 || strstr(de->d_name, ".tmp")) {
            char p[1100];
            snprintf(p, sizeof(p), "%s/%s", SPIRAL_ROOT_DIR, de->d_name);
            remove_tree(p);
        }
    }
    if (d) closedir(d);
    unlink(SPIRALD_STORE);
}

static int load_manifest(sp_manifest **out, char *err, size_t errlen)
{
    int fd = open(SPIRALD_MANIFEST, O_RDONLY | O_NOFOLLOW);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || st.st_size > (16 << 20)) {
        if (fd >= 0) close(fd);
        snprintf(err, errlen, MSG_MANIFEST_MISSING);
        return -1;
    }
    uint8_t *buf = malloc((size_t)st.st_size);
    ssize_t n = buf ? read(fd, buf, (size_t)st.st_size) : -1;
    close(fd);
    sp_err e = n == st.st_size ? sp_manifest_parse(buf, (size_t)n, out) : SP_ERR_IO;
    free(buf);
    if (e) {
        snprintf(err, errlen, MSG_MANIFEST_INVALID, sp_strerror(e));
        return -1;
    }
    return 0;
}

static uint64_t free_bytes(const char *path)
{
    struct statfs fs;
    if (statfs(path, &fs) != 0) return 0;
    return (uint64_t)fs.f_bavail * (uint64_t)fs.f_bsize;
}

static int dirname_of(const char *path, char *out, size_t len)
{
    const char *slash = strrchr(path, '/');
    if (!slash || (size_t)(slash - path) >= len) return -1;
    size_t n = slash == path ? 1 : (size_t)(slash - path);
    memcpy(out, path, n);
    out[n] = '\0';
    return 0;
}

/* refuses to start unless every file and job is absent and every needed parent exists */
static int preflight(const sp_manifest *m, int check_space, char *err, size_t errlen)
{
    uint64_t payload = 0;
    uint32_t count = sp_manifest_entry_count(m);
    for (uint32_t i = 0; i < count; i++) {
        const sp_entry *e = sp_manifest_entry(m, i);
        if (e->type == SP_ENTRY_DIR) {
            if (exists(e->path) && !is_dir(e->path)) {
                snprintf(err, errlen, MSG_NOT_A_FOLDER, e->path);
                return -1;
            }
            continue;
        }
        payload += e->size + 4096;
        if (exists(e->path)) {
            snprintf(err, errlen, MSG_FILE_EXISTS, e->path);
            return -1;
        }
        char parent[1100];
        if (dirname_of(e->path, parent, sizeof(parent)) != 0) {
            snprintf(err, errlen, MSG_BAD_PATH, e->path);
            return -1;
        }
        int parent_in_payload = 0;
        for (uint32_t j = 0; j < i && !parent_in_payload; j++) {
            const sp_entry *p = sp_manifest_entry(m, j);
            parent_in_payload = p->type == SP_ENTRY_DIR && strcmp(p->path, parent) == 0;
        }
        if (!parent_in_payload && !is_dir(parent)) {
            snprintf(err, errlen, MSG_PARENT_MISSING, parent);
            return -1;
        }
    }
    for (size_t j = 0; j < JOB_COUNT; j++) {
        char p[256];
        job_path(&jobs[j], p, sizeof(p));
        if (exists(p)) {
            snprintf(err, errlen, MSG_JOB_EXISTS, p);
            return -1;
        }
    }
    if (!check_space) return 0;
    if (free_bytes("/") < payload * 2 + SPACE_MARGIN) {
        snprintf(err, errlen, MSG_NO_SPACE_SYSTEM,
                 (unsigned long long)((payload * 2 + SPACE_MARGIN) >> 20));
        return -1;
    }
    if (free_bytes("/var") < sp_manifest_store_size(m) + SPACE_MARGIN) {
        snprintf(err, errlen, MSG_NO_SPACE,
                 (unsigned long long)((sp_manifest_store_size(m) + SPACE_MARGIN) >> 20));
        return -1;
    }
    return 0;
}

static int ensure_private_dir(const char *path)
{
    if (mkdir(path, 0700) != 0 && errno != EEXIST) return -1;
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0) return -1;
    return chmod(path, 0700);
}

static fetch_result stream_payload(const sp_manifest *m, const char *local_ipsw, char *err, size_t errlen)
{
    if (ensure_private_dir("/var/root/Library/Caches") != 0 && !is_dir("/var/root/Library/Caches")) {
        snprintf(err, errlen, MSG_CACHE_CREATE);
        return FETCH_FAILED;
    }
    if (ensure_private_dir(SPIRALD_CACHE_DIR) != 0) {
        snprintf(err, errlen, MSG_CACHE_CREATE);
        return FETCH_FAILED;
    }
    fetch_result r = FETCH_FAILED;
    for (int attempt = 1; attempt <= (local_ipsw ? 1 : FETCH_ATTEMPTS); attempt++) {
        sp_stream *s = NULL;
        sp_err e = sp_stream_open(m, SPIRALD_STORE, &s);
        if (e) {
            snprintf(err, errlen, MSG_CACHE_CREATE_REASON, sp_strerror(e));
            return FETCH_FAILED;
        }
        r = local_ipsw ? fetch_local(m, s, local_ipsw, err, errlen) : fetch_remote(m, s, err, errlen);
        if (r == FETCH_OK && (e = sp_stream_finish(s)) != SP_OK) {
            snprintf(err, errlen, MSG_DOWNLOAD_INCOMPLETE, sp_strerror(e));
            r = FETCH_FAILED;
        }
        sp_stream_free(s);
        if (r != FETCH_FAILED) break;
        log_line("attempt %d failed: %s", attempt, err);
        if (attempt < FETCH_ATTEMPTS && !local_ipsw) sleep(5);
    }
    return r;
}

typedef struct {
    int fd;
    uint8_t *mem;
    size_t len;
    size_t cap;
} sink_ctx;

static sp_err file_sink(void *ctx, const uint8_t *data, size_t len)
{
    sink_ctx *c = ctx;
    if (c->mem) {
        if (len > c->cap - c->len) return SP_ERR_FORMAT;
        memcpy(c->mem + c->len, data, len);
        c->len += len;
        return SP_OK;
    }
    while (len) {
        ssize_t n = write(c->fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return SP_ERR_IO;
        data += n;
        len -= (size_t)n;
    }
    return SP_OK;
}

static int apply_owner(const char *path, const sp_entry *e, int symlink_entry)
{
    if (symlink_entry) return lchown(path, e->uid, e->gid);
    if (chown(path, e->uid, e->gid) != 0) return -1;
    return chmod(path, e->mode & 07777 & ~06000);
}

/* builds every file into a private staging folder; nothing outside it changes yet */
static int stage(const sp_manifest *m, const char *staging, char *err, size_t errlen)
{
    sp_volume *v = NULL;
    sp_err e = sp_volume_open(m, SPIRALD_STORE, &v);
    if (e) {
        snprintf(err, errlen, MSG_CACHE_READ, sp_strerror(e));
        return -1;
    }
    uint32_t count = sp_manifest_entry_count(m);
    int rc = 0;
    for (uint32_t i = 0; i < count && rc == 0; i++) {
        const sp_entry *ent = sp_manifest_entry(m, i);
        if (ent->type == SP_ENTRY_DIR) continue;
        if (i % 50 == 0) status_set(SPIRAL_STATE_INSTALLING, (double)i / count * 0.8, MSG_DETAIL_UNPACKING, NULL, 0);
        char path[1100];
        snprintf(path, sizeof(path), "%s/%u", staging, i);
        sink_ctx c = {-1, NULL, 0, 0};
        if (ent->type == SP_ENTRY_SYMLINK) {
            if (ent->size == 0 || ent->size >= MAX_SYMLINK) {
                snprintf(err, errlen, MSG_BAD_SYMLINK, ent->path);
                rc = -1;
                break;
            }
            uint8_t target[MAX_SYMLINK];
            c.mem = target;
            c.cap = sizeof(target) - 1;
            e = sp_build_entry(v, ent, file_sink, &c);
            if (!e) {
                target[c.len] = '\0';
                if (memchr(target, 0, c.len) || symlink((char *)target, path) != 0 || apply_owner(path, ent, 1) != 0) e = SP_ERR_IO;
            }
        } else {
            c.fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            e = c.fd < 0 ? SP_ERR_IO : sp_build_entry(v, ent, file_sink, &c);
            if (c.fd >= 0 && (fsync(c.fd) != 0 || close(c.fd) != 0) && !e) e = SP_ERR_IO;
            if (!e && (ent->flags & SP_FLAG_SIGN)) {
                /* the hash covered the unsigned image; ldid adds the pseudo signature ios needs to load it */
                const char *const argv[] = {"ldid", "-S", path, NULL};
                if (run_tool(SPIRALD_LDID, argv) != 0) {
                    snprintf(err, errlen, MSG_SIGN_FAILED, ent->path);
                    rc = -1;
                    break;
                }
            }
            if (!e && apply_owner(path, ent, 0) != 0) e = SP_ERR_IO;
        }
        if (e) {
            log_line("stage %s: %s", ent->path, sp_strerror(e));
            snprintf(err, errlen, MSG_REBUILD_FAILED, ent->path, sp_strerror(e));
            rc = -1;
        }
        if (cancel_requested()) {
            snprintf(err, errlen, MSG_CANCELLED);
            rc = -1;
        }
    }
    sp_volume_free(v);
    return rc;
}

static void rollback(record *r)
{
    for (size_t i = r->count; i-- > 0;) {
        const rec_item *it = &r->items[i];
        if (it->kind == 'D') {
            if (rmdir(it->path) != 0) log_line("rollback: keeping non-empty %s", it->path);
        } else {
            unlink(it->path);
        }
    }
    rec_free(r);
}

static int write_job(const job_def *j, const char *path)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef services = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                &kCFTypeDictionaryValueCallBacks);
    CFMutableArrayRef args = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFStringRef label = CFStringCreateWithCString(NULL, j->label, kCFStringEncodingUTF8);
    CFStringRef prog = CFStringCreateWithCString(NULL, j->program, kCFStringEncodingUTF8);
    CFArrayAppendValue(args, prog);
    if (j->extra_arg) {
        CFStringRef a = CFStringCreateWithCString(NULL, j->extra_arg, kCFStringEncodingUTF8);
        CFArrayAppendValue(args, a);
        CFRelease(a);
    }
    for (const char *const *s = j->mach_services; *s; s++) {
        CFStringRef name = CFStringCreateWithCString(NULL, *s, kCFStringEncodingUTF8);
        CFDictionarySetValue(services, name, kCFBooleanTrue);
        CFRelease(name);
    }
    CFDictionarySetValue(d, CFSTR("Label"), label);
    CFDictionarySetValue(d, CFSTR("ProgramArguments"), args);
    CFDictionarySetValue(d, CFSTR("MachServices"), services);
    CFDictionarySetValue(d, CFSTR("UserName"), CFSTR("mobile"));
    if (j->run_at_load) CFDictionarySetValue(d, CFSTR("RunAtLoad"), kCFBooleanTrue);
    if (j->interactive) {
        int zero = 0;
        CFNumberRef z = CFNumberCreate(NULL, kCFNumberIntType, &zero);
        CFDictionarySetValue(d, CFSTR("POSIXSpawnType"), CFSTR("Interactive"));
        CFDictionarySetValue(d, CFSTR("ThrottleInterval"), z);
        CFRelease(z);
    }
    CFDataRef xml = CFPropertyListCreateData(NULL, d, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    int rc = xml ? write_file_atomic(path, CFDataGetBytePtr(xml), (size_t)CFDataGetLength(xml), 0644) : -1;
    if (xml) CFRelease(xml);
    CFRelease(label);
    CFRelease(prog);
    CFRelease(args);
    CFRelease(services);
    CFRelease(d);
    return rc;
}

static int plan_record(const sp_manifest *m, record *plan)
{
    uint32_t count = sp_manifest_entry_count(m);
    for (uint32_t i = 0; i < count; i++) {
        const sp_entry *e = sp_manifest_entry(m, i);
        if (e->type == SP_ENTRY_DIR && is_dir(e->path)) continue;
        char kind = e->type == SP_ENTRY_DIR ? 'D' : e->type == SP_ENTRY_SYMLINK ? 'L' : 'F';
        if (rec_add(plan, kind, e->path) != 0) return -1;
    }
    for (size_t j = 0; j < JOB_COUNT; j++) {
        char p[256];
        job_path(&jobs[j], p, sizeof(p));
        if (rec_add(plan, 'J', p) != 0) return -1;
    }
    return 0;
}

/*
 * jailbreaks move /Applications to the data partition, so a staged file may sit on another
 * filesystem than its target. it is then copied next to the target and renamed there, which
 * keeps the final step atomic.
 */
static int copy_across(const char *src, const sp_entry *e)
{
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.spiral-tmp", e->path);
    if (e->type == SP_ENTRY_SYMLINK) {
        char target[MAX_SYMLINK];
        ssize_t n = readlink(src, target, sizeof(target) - 1);
        if (n <= 0) return -1;
        target[n] = '\0';
        unlink(tmp);
        if (symlink(target, tmp) != 0) return -1;
        if (apply_owner(tmp, e, 1) != 0 || rename(tmp, e->path) != 0) {
            unlink(tmp);
            return -1;
        }
        unlink(src);
        return 0;
    }
    int in = open(src, O_RDONLY | O_NOFOLLOW);
    unlink(tmp);
    int out = in < 0 ? -1 : open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    int ok = in >= 0 && out >= 0;
    uint8_t buf[64 << 10];
    while (ok) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        for (ssize_t done = 0; ok && done < n;) {
            ssize_t w = write(out, buf + done, (size_t)(n - done));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) ok = 0;
            else done += w;
        }
    }
    if (out >= 0 && (fsync(out) != 0 || close(out) != 0)) ok = 0;
    if (in >= 0) close(in);
    if (ok && apply_owner(tmp, e, 0) == 0 && rename(tmp, e->path) == 0) {
        unlink(src);
        return 0;
    }
    unlink(tmp);
    return -1;
}

static int place(const char *src, const sp_entry *e)
{
    if (rename(src, e->path) == 0) return 0;
    return errno == EXDEV ? copy_across(src, e) : -1;
}

/* moves staged files into place in manifest order, so every parent exists before its children */
static int commit(const sp_manifest *m, const char *staging, record *r, char *err, size_t errlen)
{
    uint32_t count = sp_manifest_entry_count(m);
    for (uint32_t i = 0; i < count; i++) {
        const sp_entry *e = sp_manifest_entry(m, i);
        if (e->type == SP_ENTRY_DIR) {
            if (is_dir(e->path)) continue;
            if (mkdir(e->path, 0700) != 0 || rec_add(r, 'D', e->path) != 0 || apply_owner(e->path, e, 0) != 0) {
                snprintf(err, errlen, MSG_CREATE_FAILED, e->path, strerror(errno));
                return -1;
            }
            continue;
        }
        char src[1100];
        snprintf(src, sizeof(src), "%s/%u", staging, i);
        /* rename replaces silently, so the absence check runs again right before it */
        if (exists(e->path)) {
            snprintf(err, errlen, MSG_APPEARED, e->path);
            return -1;
        }
        if (place(src, e) != 0 || rec_add(r, e->type == SP_ENTRY_SYMLINK ? 'L' : 'F', e->path) != 0) {
            snprintf(err, errlen, MSG_PLACE_FAILED, e->path, strerror(errno));
            return -1;
        }
        if (i % 50 == 0) status_set(SPIRAL_STATE_INSTALLING, 0.8 + (double)i / count * 0.15, MSG_DETAIL_PLACING, NULL, 0);
    }
    for (size_t j = 0; j < JOB_COUNT; j++) {
        char p[256];
        job_path(&jobs[j], p, sizeof(p));
        if (exists(p) || write_job(&jobs[j], p) != 0 || rec_add(r, 'J', p) != 0) {
            snprintf(err, errlen, MSG_WRITE_FAILED, p);
            return -1;
        }
    }
    return 0;
}

int install_payload(const char *local_ipsw, char *err, size_t errlen)
{
    sp_manifest *m = NULL;
    record r = {0}, plan = {0};
    char staging[256];
    int rc = -1;
    if (payload_installed()) {
        status_set(SPIRAL_STATE_INSTALLED, 1, NULL, NULL, 0);
        return 0;
    }
    if (exists(SPIRALD_REMOVING) && remove_payload(err, errlen) != 0) return -1;
    if (load_manifest(&m, err, errlen) != 0) return -1;
    if (preflight(m, 1, err, errlen) != 0) goto out;

    fetch_result f = stream_payload(m, local_ipsw, err, errlen);
    if (f == FETCH_CANCELLED) {
        snprintf(err, errlen, MSG_CANCELLED);
        rc = 1;
        goto out;
    }
    if (f != FETCH_OK) goto out;

    status_set(SPIRAL_STATE_INSTALLING, 0, MSG_DETAIL_UNPACKING, NULL, 0);
    snprintf(staging, sizeof(staging), "%s.%d", SPIRALD_STAGING_PREFIX, (int)getpid());
    if (mkdir(staging, 0700) != 0) {
        snprintf(err, errlen, MSG_STAGING_FAILED);
        goto out;
    }
    if (stage(m, staging, err, errlen) != 0) goto out;
    if (preflight(m, 0, err, errlen) != 0) goto out;
    /* the journal lists every path about to be created; a crash mid commit is undone by the next run */
    if (plan_record(m, &plan) != 0 || rec_save(&plan, SPIRALD_REMOVING) != 0) {
        snprintf(err, errlen, MSG_JOURNAL_FAILED);
        goto out;
    }
    sigset_t block, old;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGHUP);
    sigprocmask(SIG_BLOCK, &block, &old);
    int committed = commit(m, staging, &r, err, errlen) == 0 && rec_save(&r, SPIRAL_INSTALLED_MARKER) == 0;
    if (!committed) {
        if (!*err) snprintf(err, errlen, MSG_RECORD_FAILED);
        log_line("commit failed, rolling back %zu paths: %s", r.count, err);
        rollback(&r);
        unlink(SPIRAL_INSTALLED_MARKER);
    }
    unlink(SPIRALD_REMOVING);
    sigprocmask(SIG_SETMASK, &old, NULL);
    if (!committed) goto out;
    /* jobs load only now that the marker exists, so assistantd starts with the capability hook active */
    for (size_t j = 0; j < JOB_COUNT; j++) {
        char p[256];
        job_path(&jobs[j], p, sizeof(p));
        const char *const argv[] = {"launchctl", "load", p, NULL};
        if (run_tool(SPIRALD_LAUNCHCTL, argv) != 0) log_line("launchctl load %s failed", p);
    }
    log_line("installed %zu paths", r.count);
    rc = 0;

out:
    rec_free(&r);
    rec_free(&plan);
    cleanup_leftovers();
    sp_manifest_free(m);
    return rc;
}

static int path_allowed(const sp_manifest *m, char kind, const char *path)
{
    if (!sp_path_is_safe(path)) return 0;
    if (kind == 'J') {
        for (size_t j = 0; j < JOB_COUNT; j++) {
            char p[256];
            job_path(&jobs[j], p, sizeof(p));
            if (!strcmp(p, path)) return 1;
        }
        return 0;
    }
    uint32_t count = sp_manifest_entry_count(m);
    for (uint32_t i = 0; i < count; i++) {
        const sp_entry *e = sp_manifest_entry(m, i);
        if (strcmp(e->path, path) != 0) continue;
        return (kind == 'D' && e->type == SP_ENTRY_DIR) || (kind == 'F' && e->type == SP_ENTRY_FILE) ||
               (kind == 'L' && e->type == SP_ENTRY_SYMLINK);
    }
    return 0;
}

int remove_payload(char *err, size_t errlen)
{
    if (payload_installed() && rename(SPIRAL_INSTALLED_MARKER, SPIRALD_REMOVING) != 0) {
        snprintf(err, errlen, MSG_REMOVE_START_FAILED, strerror(errno));
        return -1;
    }
    if (!exists(SPIRALD_REMOVING)) return 0;
    sp_manifest *m = NULL;
    record r = {0};
    if (load_manifest(&m, err, errlen) != 0) return -1;
    if (rec_load(SPIRALD_REMOVING, &r) != 0) {
        snprintf(err, errlen, MSG_RECORD_DAMAGED);
        sp_manifest_free(m);
        return -1;
    }
    /* the record is checked against the manifest so a tampered record cannot delete other files */
    for (size_t i = 0; i < r.count; i++) {
        if (!path_allowed(m, r.items[i].kind, r.items[i].path)) {
            snprintf(err, errlen, MSG_RECORD_FOREIGN,
                     r.items[i].path);
            rec_free(&r);
            sp_manifest_free(m);
            return -1;
        }
    }
    for (size_t i = 0; i < r.count; i++) {
        if (r.items[i].kind != 'J' || !exists(r.items[i].path)) continue;
        const char *const argv[] = {"launchctl", "unload", r.items[i].path, NULL};
        run_tool(SPIRALD_LAUNCHCTL, argv);
    }
    size_t kept = 0;
    for (size_t i = r.count; i-- > 0;) {
        const rec_item *it = &r.items[i];
        struct stat st;
        if (lstat(it->path, &st) != 0) continue;
        if (it->kind == 'D') {
            if (!S_ISDIR(st.st_mode) || rmdir(it->path) != 0) {
                log_line("remove: keeping %s", it->path);
                kept++;
            }
        } else if ((it->kind == 'L') == (S_ISLNK(st.st_mode) != 0) && (it->kind == 'L' || S_ISREG(st.st_mode))) {
            if (unlink(it->path) != 0) kept++;
        } else {
            log_line("remove: %s changed type, leaving it", it->path);
            kept++;
        }
        if (i % 100 == 0) status_set(SPIRAL_STATE_REMOVING, 1.0 - (double)i / r.count, NULL, NULL, 0);
    }
    if (kept) log_line("remove: %zu paths left in place because they changed or are not empty", kept);
    unlink(SPIRALD_REMOVING);
    log_line("removed %zu paths", r.count - kept);
    rec_free(&r);
    sp_manifest_free(m);
    return 0;
}
