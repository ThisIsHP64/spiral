/*
 * spirald: the root side of spiral. launchd starts it when the settings pane drops a request
 * into a mobile owned folder; dpkg runs it with --remove before the package goes away.
 * it acts only on the fixed actions in SpiralShared.h and never takes paths from a request.
 */
#include <errno.h>
#include <fcntl.h>
#include <notify.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "spirald.h"

#define MAX_REQUEST 4096
#define MAX_NONCE 64

extern char **environ;

/* iokit power management, declared here because the sdk ships no ios headers for it */
typedef uint32_t IOPMAssertionID;
extern int IOPMAssertionCreateWithName(CFStringRef type, uint32_t level, CFStringRef name, IOPMAssertionID *id);
extern int IOPMAssertionRelease(IOPMAssertionID id);
extern Boolean GSSystemHasCapability(CFStringRef capability);

static int log_fd = -1;
static char handled_nonce[MAX_NONCE + 1];
static int cancelled;
static time_t last_request_check;

void log_line(const char *fmt, ...)
{
    if (log_fd < 0) return;
    char line[1024];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    size_t n = strftime(line, sizeof(line), "%Y-%m-%d %H:%M:%S ", &tm);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);
    strcat(line, "\n");
    if (write(log_fd, line, strlen(line)) < 0) {
        /* logging must never stop an install, so a full disk simply loses log lines */
    }
}

static void set_str(CFMutableDictionaryRef d, CFStringRef key, const char *value)
{
    if (!value) return;
    CFStringRef s = CFStringCreateWithCString(NULL, value, kCFStringEncodingUTF8);
    if (s) {
        CFDictionarySetValue(d, key, s);
        CFRelease(s);
    }
}

void status_set(const char *state, double progress, const char *detail, const char *error, int needs_respring)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFNumberRef p = CFNumberCreate(NULL, kCFNumberDoubleType, &progress);
    set_str(d, CFSTR(SPIRAL_KEY_STATE), state);
    CFDictionarySetValue(d, CFSTR(SPIRAL_KEY_PROGRESS), p);
    set_str(d, CFSTR(SPIRAL_KEY_DETAIL), detail);
    set_str(d, CFSTR(SPIRAL_KEY_ERROR), error);
    set_str(d, CFSTR(SPIRAL_KEY_HANDLED_NONCE), handled_nonce[0] ? handled_nonce : NULL);
    if (needs_respring) CFDictionarySetValue(d, CFSTR(SPIRAL_KEY_NEEDS_RESPRING), kCFBooleanTrue);
    CFDataRef xml = CFPropertyListCreateData(NULL, d, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    CFRelease(p);
    CFRelease(d);
    if (!xml) return;
    const char *tmp = SPIRAL_STATUS_PATH ".tmp";
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd >= 0) {
        ssize_t want = CFDataGetLength(xml);
        int ok = write(fd, CFDataGetBytePtr(xml), (size_t)want) == want && fchmod(fd, 0644) == 0;
        close(fd);
        if (ok && rename(tmp, SPIRAL_STATUS_PATH) == 0) {
            notify_post(SPIRAL_STATUS_NOTIFICATION);
        } else {
            unlink(tmp);
        }
    }
    CFRelease(xml);
}

int run_tool(const char *path, const char *const argv[])
{
    static char *const env[] = {"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
    pid_t pid;
    int st = 0;
    if (posix_spawn(&pid, path, NULL, NULL, (char *const *)argv, env) != 0) return -1;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/*
 * reads and consumes the pending request. the folder belongs to mobile, so every check here
 * assumes its contents are hostile: no symlinks, regular file only, written by mobile, small.
 */
static int read_request(char *action, size_t alen, char *nonce, size_t nlen)
{
    struct stat st;
    if (lstat(SPIRAL_REQUEST_DIR, &st) != 0 || !S_ISDIR(st.st_mode) || (st.st_uid != MOBILE_UID && st.st_uid != 0)) {
        return 0;
    }
    int fd = open(SPIRAL_REQUEST_PATH, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    int ok = 0;
    uint8_t buf[MAX_REQUEST];
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == MOBILE_UID && st.st_nlink == 1 &&
        st.st_size > 0 && st.st_size <= MAX_REQUEST) {
        n = read(fd, buf, sizeof(buf));
    }
    close(fd);
    unlink(SPIRAL_REQUEST_PATH);
    if (n <= 0) return 0;

    CFDataRef data = CFDataCreate(NULL, buf, n);
    CFPropertyListRef plist = data ? CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL) : NULL;
    if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
        CFTypeRef a = CFDictionaryGetValue(plist, CFSTR(SPIRAL_KEY_ACTION));
        CFTypeRef o = CFDictionaryGetValue(plist, CFSTR(SPIRAL_KEY_NONCE));
        ok = a && o && CFGetTypeID(a) == CFStringGetTypeID() && CFGetTypeID(o) == CFStringGetTypeID() &&
             CFStringGetCString(a, action, (CFIndex)alen, kCFStringEncodingASCII) &&
             CFStringGetCString(o, nonce, (CFIndex)nlen, kCFStringEncodingASCII);
    }
    if (plist) CFRelease(plist);
    if (data) CFRelease(data);
    return ok;
}

int cancel_requested(void)
{
    if (cancelled) return 1;
    time_t now = time(NULL);
    if (now == last_request_check) return 0;
    last_request_check = now;
    char action[32], nonce[MAX_NONCE + 1];
    if (read_request(action, sizeof(action), nonce, sizeof(nonce))) {
        if (!strcmp(action, SPIRAL_ACTION_CANCEL)) {
            log_line("cancel requested");
            cancelled = 1;
        } else {
            log_line("ignoring %s while busy", action);
        }
    }
    return cancelled;
}

static int version_supported(void)
{
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, CFSTR("/System/Library/CoreServices/SystemVersion.plist"),
                                                 kCFURLPOSIXPathStyle, false);
    CFReadStreamRef s = url ? CFReadStreamCreateWithFile(NULL, url) : NULL;
    int ok = 0;
    if (s && CFReadStreamOpen(s)) {
        CFPropertyListRef p = CFPropertyListCreateWithStream(NULL, s, 0, kCFPropertyListImmutable, NULL, NULL);
        if (p && CFGetTypeID(p) == CFDictionaryGetTypeID()) {
            CFTypeRef v = CFDictionaryGetValue(p, CFSTR("ProductVersion"));
            ok = v && CFGetTypeID(v) == CFStringGetTypeID() && CFEqual(v, CFSTR(SPIRAL_SUPPORTED_VERSION));
        }
        if (p) CFRelease(p);
        CFReadStreamClose(s);
    }
    if (s) CFRelease(s);
    if (url) CFRelease(url);
    return ok;
}

static int do_install(const char *local_ipsw)
{
    char err[512] = "";
    if (!version_supported() || GSSystemHasCapability(CFSTR("ipad"))) {
        status_set(SPIRAL_STATE_FAILED, 0, NULL, MSG_UNSUPPORTED_DEVICE, 0);
        return 1;
    }
    IOPMAssertionID power = 0;
    /* a sleeping device drops wi-fi, which would abort a long download */
    int have_power = IOPMAssertionCreateWithName(CFSTR("PreventUserIdleSystemSleep"), 255, CFSTR("Spiral install"),
                                                 &power) == 0;
    log_line("install start%s%s", local_ipsw ? " from " : "", local_ipsw ? local_ipsw : "");
    int rc = install_payload(local_ipsw, err, sizeof(err));
    if (have_power) IOPMAssertionRelease(power);
    if (rc == 0) {
        status_set(SPIRAL_STATE_INSTALLED, 1, NULL, NULL, 1);
    } else if (rc > 0) {
        status_set(SPIRAL_STATE_IDLE, 0, NULL, NULL, 0);
    } else {
        log_line("install failed: %s", err);
        status_set(SPIRAL_STATE_FAILED, 0, NULL, err, 0);
    }
    return rc < 0;
}

static int do_remove(void)
{
    char err[512] = "";
    status_set(SPIRAL_STATE_REMOVING, 0, NULL, NULL, 0);
    log_line("remove start");
    if (remove_payload(err, sizeof(err)) != 0) {
        log_line("remove failed: %s", err);
        status_set(SPIRAL_STATE_FAILED, 0, NULL, err, 0);
        return 1;
    }
    status_set(SPIRAL_STATE_IDLE, 0, NULL, NULL, 1);
    return 0;
}

static int do_respring(void)
{
    const char *const argv[] = {"launchctl", "stop", "com.apple.SpringBoard", NULL};
    status_set(payload_installed() ? SPIRAL_STATE_INSTALLED : SPIRAL_STATE_IDLE, 1, NULL, NULL, 0);
    return run_tool(SPIRALD_LAUNCHCTL, argv) != 0;
}

static int handle_request(void)
{
    char action[32], nonce[MAX_NONCE + 1];
    if (!read_request(action, sizeof(action), nonce, sizeof(nonce))) return 0;
    snprintf(handled_nonce, sizeof(handled_nonce), "%s", nonce);
    log_line("request %s", action);
    if (!strcmp(action, SPIRAL_ACTION_INSTALL)) return do_install(NULL);
    if (!strcmp(action, SPIRAL_ACTION_REMOVE)) return do_remove();
    if (!strcmp(action, SPIRAL_ACTION_RESPRING)) return do_respring();
    if (!strcmp(action, SPIRAL_ACTION_CANCEL)) return 0;
    log_line("unknown action ignored");
    return 0;
}

static int prepare_root_dir(void)
{
    struct stat st;
    if (mkdir(SPIRAL_ROOT_DIR, 0755) != 0 && errno != EEXIST) return -1;
    if (lstat(SPIRAL_ROOT_DIR, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) return -1;
    return 0;
}

int main(int argc, char **argv)
{
    if (getuid() != 0 || geteuid() != 0) {
        fprintf(stderr, "spirald must run as root\n");
        return 1;
    }
    umask(022);
    if (prepare_root_dir() != 0) {
        fprintf(stderr, "%s is missing or not owned by root\n", SPIRAL_ROOT_DIR);
        return 1;
    }
    log_fd = open(SPIRALD_LOG, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0644);

    /* package removal must not be skipped, so it waits for a running instance; launchd runs do not */
    int removing = argc == 2 && !strcmp(argv[1], "--remove");
    int lock = open(SPIRALD_LOCK, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, removing ? LOCK_EX : LOCK_EX | LOCK_NB) != 0) {
        /* another instance is working and polls for requests itself */
        return removing ? 1 : 0;
    }

    int rc;
    if (removing) {
        rc = do_remove();
    } else if (argc == 3 && !strcmp(argv[1], "--install-local")) {
        rc = do_install(argv[2]);
    } else if (argc == 1) {
        rc = handle_request();
    } else {
        fprintf(stderr, "usage: spirald [--remove | --install-local IPSW]\n");
        rc = 2;
    }
    close(lock);
    if (log_fd >= 0) close(log_fd);
    return rc;
}
