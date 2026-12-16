#include <CFNetwork/CFNetwork.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "spirald.h"

#define READ_SIZE (256u << 10)
#define STALL_SECONDS 90
#define PROGRESS_STEP 0.005

typedef struct {
    const sp_manifest *m;
    sp_stream *s;
    uint8_t *buf;
    int headers_checked;
    uint64_t skip;        /* bytes to discard when the server ignored the range request */
    uint64_t received;
    time_t last_data;
    double last_progress;
    const char *detail;
    int done;
    int failed;
    char *err;
    size_t errlen;
} fetch_ctx;

static void report(fetch_ctx *c)
{
    const sp_source_info *src = sp_manifest_source(c->m);
    double p = src->stream_end ? (double)sp_stream_inflated(c->s) / (double)src->stream_end : 0;
    if (p > 1) p = 1;
    if (p - c->last_progress >= PROGRESS_STEP) {
        c->last_progress = p;
        status_set(SPIRAL_STATE_DOWNLOADING, p, c->detail, NULL, 0);
    }
}

static void fail(fetch_ctx *c, const char *msg)
{
    if (!c->failed) snprintf(c->err, c->errlen, "%s", msg);
    c->failed = 1;
    c->done = 1;
}

/* the server must answer with exactly the byte range asked for, of a file with the expected size */
static void check_headers(fetch_ctx *c, CFReadStreamRef stream)
{
    const sp_source_info *src = sp_manifest_source(c->m);
    CFHTTPMessageRef resp = (CFHTTPMessageRef)CFReadStreamCopyProperty(stream, kCFStreamPropertyHTTPResponseHeader);
    CFURLRef final_url = (CFURLRef)CFReadStreamCopyProperty(stream, kCFStreamPropertyHTTPFinalURL);
    c->headers_checked = 1;
    if (!resp) {
        fail(c, MSG_NO_HEADERS);
        goto out;
    }
    if (final_url) {
        CFStringRef scheme = CFURLCopyScheme(final_url);
        int https = scheme && CFStringCompare(scheme, CFSTR("https"), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
        if (scheme) CFRelease(scheme);
        if (!https) {
            fail(c, MSG_REDIRECT_NOT_HTTPS);
            goto out;
        }
    }
    CFIndex code = CFHTTPMessageGetResponseStatusCode(resp);
    if (code == 200) {
        /* a full response still works, it just costs the bytes before the member */
        c->skip = src->member_offset;
        log_line("server ignored the range request, skipping %llu bytes", (unsigned long long)c->skip);
    } else if (code == 206) {
        CFStringRef range = CFHTTPMessageCopyHeaderFieldValue(resp, CFSTR("Content-Range"));
        char want[96], got[160] = "";
        snprintf(want, sizeof(want), "bytes %llu-", (unsigned long long)src->member_offset);
        if (range) CFStringGetCString(range, got, sizeof(got), kCFStringEncodingASCII);
        if (range) CFRelease(range);
        char total[40];
        snprintf(total, sizeof(total), "/%llu", (unsigned long long)src->ipsw_size);
        size_t gl = strlen(got), tl = strlen(total);
        if (strncmp(got, want, strlen(want)) != 0 || gl < tl || strcmp(got + gl - tl, total) != 0) {
            log_line("unexpected content-range '%s'", got);
            fail(c, MSG_WRONG_FILE);
        }
    } else {
        char msg[80];
        snprintf(msg, sizeof(msg), MSG_HTTP_STATUS, (long)code);
        fail(c, msg);
    }
out:
    if (resp) CFRelease(resp);
    if (final_url) CFRelease(final_url);
}

static void on_event(CFReadStreamRef stream, CFStreamEventType type, void *info)
{
    fetch_ctx *c = info;
    if (c->done) return;
    if (type == kCFStreamEventHasBytesAvailable) {
        if (!c->headers_checked) {
            check_headers(c, stream);
            if (c->done) return;
        }
        CFIndex n = CFReadStreamRead(stream, c->buf, READ_SIZE);
        if (n < 0) {
            fail(c, MSG_CONNECTION_LOST);
            return;
        }
        c->last_data = time(NULL);
        const uint8_t *p = c->buf;
        size_t len = (size_t)n;
        if (c->skip) {
            size_t drop = c->skip < len ? (size_t)c->skip : len;
            c->skip -= drop;
            p += drop;
            len -= drop;
        }
        c->received += len;
        if (len) {
            sp_err e = sp_stream_feed(c->s, p, len);
            if (e) {
                log_line("stream feed: %s", sp_strerror(e));
                fail(c, MSG_DATA_UNREADABLE);
                return;
            }
        }
        if (sp_stream_complete(c->s)) {
            /* everything needed has arrived, so the rest of the 750 MB need not be downloaded */
            c->done = 1;
            return;
        }
        report(c);
    } else if (type == kCFStreamEventEndEncountered) {
        if (!sp_stream_complete(c->s)) fail(c, MSG_DOWNLOAD_SHORT);
        c->done = 1;
    } else if (type == kCFStreamEventErrorOccurred) {
        CFErrorRef e = CFReadStreamCopyError(stream);
        char domain[64] = "?";
        if (e) CFStringGetCString(CFErrorGetDomain(e), domain, sizeof(domain), kCFStringEncodingUTF8);
        log_line("stream error %s %ld", domain, e ? (long)CFErrorGetCode(e) : 0L);
        if (e) CFRelease(e);
        fail(c, MSG_CONNECT_FAILED);
    }
}

fetch_result fetch_remote(const sp_manifest *m, sp_stream *s, char *err, size_t errlen)
{
    const sp_source_info *src = sp_manifest_source(m);
    if (strncmp(src->url, "https://", 8) != 0) {
        snprintf(err, errlen, MSG_URL_NOT_HTTPS);
        return FETCH_FAILED;
    }
    fetch_ctx c = {0};
    c.m = m;
    c.s = s;
    c.err = err;
    c.errlen = errlen;
    c.detail = MSG_DETAIL_STREAMING;
    c.buf = malloc(READ_SIZE);
    c.last_data = time(NULL);
    if (!c.buf) {
        snprintf(err, errlen, MSG_OUT_OF_MEMORY);
        return FETCH_FAILED;
    }

    CFStringRef url_str = CFStringCreateWithCString(NULL, src->url, kCFStringEncodingUTF8);
    CFURLRef url = url_str ? CFURLCreateWithString(NULL, url_str, NULL) : NULL;
    CFHTTPMessageRef req = url ? CFHTTPMessageCreateRequest(NULL, CFSTR("GET"), url, kCFHTTPVersion1_1) : NULL;
    CFReadStreamRef stream = NULL;
    fetch_result result = FETCH_FAILED;
    if (!req) {
        snprintf(err, errlen, MSG_URL_INVALID);
        goto out;
    }
    char range[64];
    snprintf(range, sizeof(range), "bytes=%llu-", (unsigned long long)src->member_offset);
    CFStringRef range_str = CFStringCreateWithCString(NULL, range, kCFStringEncodingASCII);
    CFHTTPMessageSetHeaderFieldValue(req, CFSTR("Range"), range_str);
    CFRelease(range_str);
    CFHTTPMessageSetHeaderFieldValue(req, CFSTR("User-Agent"), CFSTR("spirald"));
    /* compressed transfer would make the byte offsets meaningless */
    CFHTTPMessageSetHeaderFieldValue(req, CFSTR("Accept-Encoding"), CFSTR("identity"));

    stream = CFReadStreamCreateForHTTPRequest(NULL, req);
    if (!stream) {
        snprintf(err, errlen, MSG_REQUEST_FAILED);
        goto out;
    }
    CFReadStreamSetProperty(stream, kCFStreamPropertyHTTPShouldAutoredirect, kCFBooleanTrue);
    CFStreamClientContext ctx = {0, &c, NULL, NULL, NULL};
    CFReadStreamSetClient(stream,
                          kCFStreamEventHasBytesAvailable | kCFStreamEventEndEncountered | kCFStreamEventErrorOccurred,
                          on_event, &ctx);
    CFReadStreamScheduleWithRunLoop(stream, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    if (!CFReadStreamOpen(stream)) {
        snprintf(err, errlen, MSG_OPEN_FAILED);
        goto out;
    }
    status_set(SPIRAL_STATE_DOWNLOADING, 0, MSG_DETAIL_CONNECTING, NULL, 0);
    while (!c.done) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, true);
        if (cancel_requested()) {
            result = FETCH_CANCELLED;
            break;
        }
        if (!c.done && time(NULL) - c.last_data > STALL_SECONDS) fail(&c, MSG_STALLED);
    }
    if (c.done && !c.failed) result = FETCH_OK;
    log_line("fetch finished: result %d, %llu member bytes received", (int)result, (unsigned long long)c.received);

out:
    if (stream) {
        CFReadStreamSetClient(stream, kCFStreamEventNone, NULL, NULL);
        CFReadStreamUnscheduleFromRunLoop(stream, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
        CFReadStreamClose(stream);
        CFRelease(stream);
    }
    if (req) CFRelease(req);
    if (url) CFRelease(url);
    if (url_str) CFRelease(url_str);
    free(c.buf);
    return result;
}

fetch_result fetch_local(const sp_manifest *m, sp_stream *s, const char *ipsw, char *err, size_t errlen)
{
    const sp_source_info *src = sp_manifest_source(m);
    int fd = open(ipsw, O_RDONLY | O_NOFOLLOW);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        snprintf(err, errlen, MSG_LOCAL_OPEN, ipsw);
        return FETCH_FAILED;
    }
    if ((uint64_t)st.st_size != src->ipsw_size) {
        close(fd);
        snprintf(err, errlen, MSG_LOCAL_WRONG_FILE, ipsw);
        return FETCH_FAILED;
    }
    uint8_t *buf = malloc(READ_SIZE);
    fetch_ctx c = {0};
    c.m = m;
    c.s = s;
    c.detail = MSG_DETAIL_READING_LOCAL;
    fetch_result result = FETCH_OK;
    off_t at = (off_t)src->member_offset;
    while (buf && !sp_stream_complete(s)) {
        ssize_t n = pread(fd, buf, READ_SIZE, at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            snprintf(err, errlen, MSG_LOCAL_SHORT);
            result = FETCH_FAILED;
            break;
        }
        at += n;
        sp_err e = sp_stream_feed(s, buf, (size_t)n);
        if (e) {
            snprintf(err, errlen, MSG_LOCAL_UNREADABLE, sp_strerror(e));
            result = FETCH_FAILED;
            break;
        }
        report(&c);
        if (cancel_requested()) {
            result = FETCH_CANCELLED;
            break;
        }
    }
    if (!buf) {
        snprintf(err, errlen, MSG_OUT_OF_MEMORY);
        result = FETCH_FAILED;
    }
    free(buf);
    close(fd);
    return result;
}
