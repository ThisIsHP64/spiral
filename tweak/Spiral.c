/*
 * reports the siri and dictation capabilities so the stock ios 5.1.1 siri client turns on.
 * graphicsservices answers settings, assistantservices asks mobilegestalt directly, and springboard
 * keeps its own table read from the device plist, so all three are hooked. see docs/phase3-capabilities.md for the hook points.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <substrate.h>
#include <sys/stat.h>
#include <syslog.h>

#include "../shared/SpiralShared.h"

#define GS_PATH "/System/Library/PrivateFrameworks/GraphicsServices.framework/GraphicsServices"
#define MG_PATH "/usr/lib/libMobileGestalt.dylib"

extern Boolean GSSystemHasCapability(CFStringRef capability);

static CFTypeRef (*orig_getCapability)(CFStringRef);
static Boolean (*orig_hasCapability)(CFStringRef);
static CFTypeRef (*orig_copyCapability)(CFStringRef);
static CFTypeRef (*orig_mgCopyAnswer)(CFStringRef, CFDictionaryRef);
static Boolean (*orig_mgGetBoolAnswer)(CFStringRef);
static id (*orig_infoForCapability)(id, SEL, id);

static int spoofed(CFStringRef key)
{
    if (!key || CFGetTypeID(key) != CFStringGetTypeID()) return 0;
    return CFEqual(key, CFSTR("assistant")) || CFEqual(key, CFSTR("dictation"));
}

/*
 * a null key asks for the whole capability dictionary, which some callers filter against
 * instead of asking key by key. the patched copy is cached per source dictionary and never
 * freed, because callers of the internal getter hold it without retaining it.
 */
static CFTypeRef patched_all(CFTypeRef all)
{
    static CFTypeRef source;
    static CFDictionaryRef patched;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    if (!all || CFGetTypeID(all) != CFDictionaryGetTypeID()) return all;
    pthread_mutex_lock(&lock);
    if (all != source || !patched) {
        CFMutableDictionaryRef d = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, all);
        if (d) {
            CFDictionarySetValue(d, CFSTR("assistant"), kCFBooleanTrue);
            CFDictionarySetValue(d, CFSTR("dictation"), kCFBooleanTrue);
            source = all;
            patched = d;
        }
    }
    CFTypeRef out = patched && source == all ? patched : all;
    pthread_mutex_unlock(&lock);
    return out;
}

static CFTypeRef sp_getCapability(CFStringRef key)
{
    /* the true boolean constant is immortal, so callers that retain or ignore it are both safe */
    if (spoofed(key)) return kCFBooleanTrue;
    CFTypeRef v = orig_getCapability(key);
    return key ? v : patched_all(v);
}

static Boolean sp_hasCapability(CFStringRef key)
{
    return spoofed(key) ? true : orig_hasCapability(key);
}

static CFTypeRef sp_copyCapability(CFStringRef key)
{
    if (spoofed(key)) return CFRetain(kCFBooleanTrue);
    CFTypeRef v = orig_copyCapability(key);
    if (key || !v) return v;
    CFTypeRef p = patched_all(v);
    if (p != v) {
        CFRetain(p);
        CFRelease(v);
    }
    return p;
}

/* the support gate in assistantservices compares this answer with true before siri may turn on */
static CFTypeRef sp_mgCopyAnswer(CFStringRef key, CFDictionaryRef options)
{
    return spoofed(key) ? CFRetain(kCFBooleanTrue) : orig_mgCopyAnswer(key, options);
}

static Boolean sp_mgGetBoolAnswer(CFStringRef key)
{
    return spoofed(key) ? true : orig_mgGetBoolAnswer(key);
}

static void hook_gestalt(void)
{
    MSImageRef mg = MSGetImageByName(MG_PATH);
    void *copy = mg ? MSFindSymbol(mg, "_MGCopyAnswer") : NULL;
    if (!copy) {
        syslog(LOG_ERR, "spiral: mobilegestalt answers not found, the siri switch will not stay on");
        return;
    }
    MSHookFunction(copy, (void *)sp_mgCopyAnswer, (void **)&orig_mgCopyAnswer);
    /* optional, and may simply call the copy function, so its absence is not an error */
    void *boolean = MSFindSymbol(mg, "_MGGetBoolAnswer");
    if (boolean) MSHookFunction(boolean, (void *)sp_mgGetBoolAnswer, (void **)&orig_mgGetBoolAnswer);
}

static void hook_graphics(void)
{
    MSImageRef gs = MSGetImageByName(GS_PATH);
    void *get = gs ? MSFindSymbol(gs, "__getCapability") : NULL;
    if (get) {
        MSHookFunction(get, (void *)sp_getCapability, (void **)&orig_getCapability);
        return;
    }
    void *has = gs ? MSFindSymbol(gs, "_GSSystemHasCapability") : NULL;
    void *copy = gs ? MSFindSymbol(gs, "_GSSystemCopyCapability") : NULL;
    if (!has || !copy) {
        syslog(LOG_ERR, "spiral: graphicsservices capability functions not found, siri stays off");
        return;
    }
    MSHookFunction(has, (void *)sp_hasCapability, (void **)&orig_hasCapability);
    MSHookFunction(copy, (void *)sp_copyCapability, (void **)&orig_copyCapability);
}

/*
 * springboard decides between siri and voice control on a home button hold with
 * +[SBAssistantController deviceSupported], which reads this table instead of graphicsservices.
 * the true boolean is an immortal nsnumber, which is what the callers test for.
 */
static id sp_infoForCapability(id self, SEL cmd, id capability)
{
    return spoofed((CFStringRef)capability) ? (id)kCFBooleanTrue : orig_infoForCapability(self, cmd, capability);
}

static void hook_springboard(void)
{
    Class platform = objc_getClass("SBPlatformController");
    if (!platform) return;
    SEL sel = sel_registerName("infoForCapability:");
    if (!class_getInstanceMethod(platform, sel)) {
        syslog(LOG_ERR, "spiral: springboard capability table not found, the home button stays on voice control");
        return;
    }
    MSHookMessageEx(platform, sel, (IMP)sp_infoForCapability, (IMP *)&orig_infoForCapability);
}

static int version_supported(void)
{
    int ok = 0;
    CFURLRef url = CFURLCreateWithFileSystemPath(kCFAllocatorDefault,
        CFSTR("/System/Library/CoreServices/SystemVersion.plist"), kCFURLPOSIXPathStyle, false);
    CFReadStreamRef stream = url ? CFReadStreamCreateWithFile(kCFAllocatorDefault, url) : NULL;
    if (stream && CFReadStreamOpen(stream)) {
        CFPropertyListRef plist = CFPropertyListCreateWithStream(kCFAllocatorDefault, stream, 0,
            kCFPropertyListImmutable, NULL, NULL);
        if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
            CFTypeRef v = CFDictionaryGetValue(plist, CFSTR("ProductVersion"));
            ok = v && CFGetTypeID(v) == CFStringGetTypeID() && CFEqual(v, CFSTR(SPIRAL_SUPPORTED_VERSION));
        }
        if (plist) CFRelease(plist);
        CFReadStreamClose(stream);
    }
    if (stream) CFRelease(stream);
    if (url) CFRelease(url);
    return ok;
}

/* the marker is root owned so an unprivileged process cannot turn siri on before the files exist */
static int payload_installed(void)
{
    struct stat st;
    return lstat(SPIRAL_INSTALLED_MARKER, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0;
}

__attribute__((constructor)) static void spiral_init(void)
{
    if (!version_supported()) {
        syslog(LOG_NOTICE, "spiral: inactive, this build supports only ios " SPIRAL_SUPPORTED_VERSION);
        return;
    }
    /* no ipad ever had a siri ui on ios 5, so there is nothing for it to show */
    if (GSSystemHasCapability(CFSTR("ipad"))) return;
    if (!payload_installed()) return;

    hook_graphics();
    hook_gestalt();
    hook_springboard();
}
