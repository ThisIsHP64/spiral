/* prints what graphicsservices and mobilegestalt report, so a test can compare runs with and without the tweak */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

extern Boolean GSSystemHasCapability(CFStringRef capability);
/* resolved at runtime because the newer sdk stubs no longer list it */
static CFTypeRef (*GSSystemCopyCapability)(CFStringRef capability);
static CFTypeRef (*MGCopyAnswer)(CFStringRef question, CFDictionaryRef options);
static Boolean (*MGGetBoolAnswer)(CFStringRef question);

static const char *describe(CFTypeRef v)
{
    return v == NULL ? "null" : v == kCFBooleanTrue ? "true" : v == kCFBooleanFalse ? "false" : "other";
}

static void show(const char *name, CFStringRef key)
{
    CFTypeRef v = GSSystemCopyCapability(key);
    CFTypeRef g = MGCopyAnswer ? MGCopyAnswer(key, NULL) : NULL;
    printf("%s has=%d copy=%s mg=%s mgbool=%d\n", name, GSSystemHasCapability(key), describe(v),
           MGCopyAnswer ? describe(g) : "missing", MGGetBoolAnswer ? (int)MGGetBoolAnswer(key) : -1);
    if (v) CFRelease(v);
    if (g) CFRelease(g);
}

__attribute__((constructor)) static void capcheck(void)
{
    GSSystemCopyCapability = (CFTypeRef (*)(CFStringRef))dlsym(RTLD_DEFAULT, "GSSystemCopyCapability");
    if (!GSSystemCopyCapability) {
        printf("GSSystemCopyCapability missing\n");
        _exit(1);
    }
    MGCopyAnswer = (CFTypeRef (*)(CFStringRef, CFDictionaryRef))dlsym(RTLD_DEFAULT, "MGCopyAnswer");
    MGGetBoolAnswer = (Boolean (*)(CFStringRef))dlsym(RTLD_DEFAULT, "MGGetBoolAnswer");
    show("assistant", CFSTR("assistant"));
    show("dictation", CFSTR("dictation"));
    show("wifi", CFSTR("wifi"));
    show("front-facing-camera", CFSTR("front-facing-camera"));
    show("ipad", CFSTR("ipad"));
    fflush(stdout);
    _exit(0);
}
