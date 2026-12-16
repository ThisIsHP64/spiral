/*
 * the spiral pane in settings. it never touches system files itself: it writes a request
 * that launchd hands to the root installer, and shows the status file the installer writes.
 * built without arc because the ios 5 runtime lacks some entry points arc code calls.
 */
#import <Preferences/PSListController.h>
#import <Preferences/PSSpecifier.h>
#import <SystemConfiguration/SystemConfiguration.h>
#import <UIKit/UIKit.h>
#include <netinet/in.h>
#include <sys/stat.h>

#include "../shared/SpiralShared.h"

#define S(x) @x

/* every visible string comes from Resources/English.lproj/Spiral.strings, looked up by key */
static NSString *L(NSString *key)
{
    static NSBundle *bundle;
    if (!bundle) bundle = [[NSBundle bundleForClass:NSClassFromString(@"SpiralSettingsController")] retain];
    return bundle ? [bundle localizedStringForKey:key value:key table:@"Spiral"] : key;
}

/* an edited format with the wrong placeholders would crash settings, so it is checked before use */
static BOOL formatTakesOneInt(NSString *format)
{
    NSUInteger ints = 0, len = [format length];
    for (NSUInteger i = 0; i < len; i++) {
        if ([format characterAtIndex:i] != '%') continue;
        if (++i >= len) return NO;
        unichar c = [format characterAtIndex:i];
        if (c == '%') continue;
        if (c != 'd') return NO;
        ints++;
    }
    return ints == 1;
}

enum { kAlertInstall = 1, kAlertRemove = 2, kAlertCellular = 3 };

@interface SpiralSettingsController : PSListController <UIAlertViewDelegate> {
    NSDictionary *_status;
}
@end

static void statusChanged(CFNotificationCenterRef center, void *observer, CFStringRef name, const void *object,
                          CFDictionaryRef info)
{
    (void)center;
    (void)name;
    (void)object;
    (void)info;
    SpiralSettingsController *controller = (SpiralSettingsController *)observer;
    [controller performSelectorOnMainThread:@selector(refresh) withObject:nil waitUntilDone:NO];
}

static NSString *stringValue(NSDictionary *d, NSString *key)
{
    id v = [d objectForKey:key];
    return [v isKindOfClass:[NSString class]] ? v : nil;
}

@implementation SpiralSettingsController

- (id)init
{
    if ((self = [super init])) {
        CFNotificationCenterAddObserver(CFNotificationCenterGetDarwinNotifyCenter(), self, statusChanged,
                                        CFSTR(SPIRAL_STATUS_NOTIFICATION), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
    }
    return self;
}

- (void)dealloc
{
    CFNotificationCenterRemoveObserver(CFNotificationCenterGetDarwinNotifyCenter(), self,
                                       CFSTR(SPIRAL_STATUS_NOTIFICATION), NULL);
    [_status release];
    [super dealloc];
}

- (void)loadStatus
{
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:S(SPIRAL_STATUS_PATH)];
    if (![d isKindOfClass:[NSDictionary class]]) {
        struct stat st;
        BOOL installed = lstat(SPIRAL_INSTALLED_MARKER, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0;
        d = [NSDictionary dictionaryWithObject:installed ? S(SPIRAL_STATE_INSTALLED) : S(SPIRAL_STATE_IDLE)
                                        forKey:S(SPIRAL_KEY_STATE)];
    }
    [_status release];
    _status = [d retain];
}

- (NSString *)state
{
    return stringValue(_status, S(SPIRAL_KEY_STATE)) ?: S(SPIRAL_STATE_IDLE);
}

- (BOOL)busy
{
    NSString *s = [self state];
    return [s isEqualToString:S(SPIRAL_STATE_DOWNLOADING)] || [s isEqualToString:S(SPIRAL_STATE_INSTALLING)] ||
           [s isEqualToString:S(SPIRAL_STATE_REMOVING)];
}

- (NSString *)statusText
{
    NSString *s = [self state];
    id p = [_status objectForKey:S(SPIRAL_KEY_PROGRESS)];
    int pct = [p isKindOfClass:[NSNumber class]] ? (int)([p doubleValue] * 100.0) : -1;
    if (pct < 0 || pct > 100) pct = -1;
    if ([s isEqualToString:S(SPIRAL_STATE_DOWNLOADING)])
    {
        NSString *format = L(@"STATUS_DOWNLOADING_PERCENT");
        if (pct >= 0 && formatTakesOneInt(format)) return [NSString stringWithFormat:format, pct];
        return L(@"STATUS_DOWNLOADING");
    }
    if ([s isEqualToString:S(SPIRAL_STATE_INSTALLING)]) return L(@"STATUS_INSTALLING");
    if ([s isEqualToString:S(SPIRAL_STATE_REMOVING)]) return L(@"STATUS_REMOVING");
    if ([s isEqualToString:S(SPIRAL_STATE_INSTALLED)]) return L(@"STATUS_INSTALLED");
    if ([s isEqualToString:S(SPIRAL_STATE_FAILED)]) return L(@"STATUS_FAILED");
    return L(@"STATUS_NOT_INSTALLED");
}

- (PSSpecifier *)button:(NSString *)title action:(SEL)action
{
    PSSpecifier *b = [PSSpecifier preferenceSpecifierNamed:title target:self set:NULL get:NULL detail:Nil
                                                      cell:PSButtonCell edit:Nil];
    b->action = action;
    return b;
}

- (id)specifiers
{
    if (!_specifiers) {
        [self loadStatus];
        NSMutableArray *list = [NSMutableArray array];
        NSString *state = [self state];

        PSSpecifier *group = [PSSpecifier groupSpecifierWithName:L(@"SIRI_GROUP_TITLE")];
        NSString *footer = L(@"ABOUT_FOOTER");
        NSString *detail = stringValue(_status, S(SPIRAL_KEY_DETAIL));
        NSString *error = stringValue(_status, S(SPIRAL_KEY_ERROR));
        if ([state isEqualToString:S(SPIRAL_STATE_FAILED)] && error) {
            footer = [NSString stringWithFormat:@"%@\n\n%@", error, footer];
        } else if ([self busy] && detail) {
            footer = [NSString stringWithFormat:@"%@\n\n%@", detail, footer];
        }
        [group setProperty:footer forKey:@"footerText"];
        [list addObject:group];

        PSSpecifier *status = [PSSpecifier preferenceSpecifierNamed:L(@"STATUS_LABEL") target:self set:NULL
                                                                get:@selector(statusValue:) detail:Nil
                                                               cell:PSTitleValueCell edit:Nil];
        [list addObject:status];

        [list addObject:[PSSpecifier emptyGroupSpecifier]];
        if ([state isEqualToString:S(SPIRAL_STATE_INSTALLED)]) {
            [list addObject:[self button:L(@"BUTTON_REMOVE") action:@selector(confirmRemove)]];
        } else if ([state isEqualToString:S(SPIRAL_STATE_DOWNLOADING)] ||
                   [state isEqualToString:S(SPIRAL_STATE_INSTALLING)]) {
            [list addObject:[self button:L(@"BUTTON_CANCEL") action:@selector(cancel)]];
        } else if (![state isEqualToString:S(SPIRAL_STATE_REMOVING)]) {
            [list addObject:[self button:L(@"BUTTON_INSTALL") action:@selector(confirmInstall)]];
        }

        if ([[_status objectForKey:S(SPIRAL_KEY_NEEDS_RESPRING)] boolValue] && ![self busy]) {
            PSSpecifier *g = [PSSpecifier emptyGroupSpecifier];
            [g setProperty:L(@"RESPRING_FOOTER") forKey:@"footerText"];
            [list addObject:g];
            [list addObject:[self button:L(@"BUTTON_RESPRING") action:@selector(respring)]];
        }
        _specifiers = [list retain];
    }
    return _specifiers;
}

- (id)statusValue:(PSSpecifier *)specifier
{
    (void)specifier;
    return [self statusText];
}

- (void)refresh
{
    [self reloadSpecifiers];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self reloadSpecifiers];
}

- (BOOL)onCellular
{
    struct sockaddr_in zero;
    memset(&zero, 0, sizeof(zero));
    zero.sin_len = sizeof(zero);
    zero.sin_family = AF_INET;
    SCNetworkReachabilityRef r = SCNetworkReachabilityCreateWithAddress(NULL, (const struct sockaddr *)&zero);
    SCNetworkReachabilityFlags flags = 0;
    BOOL known = r && SCNetworkReachabilityGetFlags(r, &flags);
    if (r) CFRelease(r);
    return known && (flags & kSCNetworkReachabilityFlagsReachable) && (flags & kSCNetworkReachabilityFlagsIsWWAN);
}

- (void)alert:(NSString *)title message:(NSString *)message tag:(NSInteger)tag confirm:(NSString *)confirm
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:title message:message delegate:confirm ? self : nil
                                      cancelButtonTitle:confirm ? L(@"ALERT_CANCEL") : L(@"ALERT_OK")
                                      otherButtonTitles:confirm, nil];
    a.tag = tag;
    [a show];
    [a release];
}

- (void)confirmInstall
{
    if ([self onCellular]) {
        [self alert:L(@"WIFI_TITLE") message:L(@"WIFI_MESSAGE")
                tag:kAlertCellular confirm:nil];
        return;
    }
    [self alert:L(@"INSTALL_TITLE") message:L(@"INSTALL_MESSAGE") tag:kAlertInstall confirm:L(@"INSTALL_CONFIRM")];
}

- (void)confirmRemove
{
    [self alert:L(@"REMOVE_TITLE") message:L(@"REMOVE_MESSAGE") tag:kAlertRemove confirm:L(@"REMOVE_CONFIRM")];
}

- (void)alertView:(UIAlertView *)alertView clickedButtonAtIndex:(NSInteger)index
{
    if (index == alertView.cancelButtonIndex) return;
    if (alertView.tag == kAlertInstall) [self request:S(SPIRAL_ACTION_INSTALL)];
    if (alertView.tag == kAlertRemove) [self request:S(SPIRAL_ACTION_REMOVE)];
}

- (void)cancel
{
    [self request:S(SPIRAL_ACTION_CANCEL)];
}

- (void)respring
{
    [self request:S(SPIRAL_ACTION_RESPRING)];
}

- (void)request:(NSString *)action
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDictionary *attrs = [NSDictionary dictionaryWithObject:[NSNumber numberWithShort:0755] forKey:NSFilePosixPermissions];
    NSError *err = nil;
    if (![fm createDirectoryAtPath:S(SPIRAL_REQUEST_DIR) withIntermediateDirectories:YES attributes:attrs error:&err]) {
        [self alert:L(@"ERROR_TITLE") message:[err localizedDescription] tag:0 confirm:nil];
        return;
    }
    CFUUIDRef uuid = CFUUIDCreate(NULL);
    NSString *nonce = [(NSString *)CFUUIDCreateString(NULL, uuid) autorelease];
    CFRelease(uuid);
    NSDictionary *req = [NSDictionary dictionaryWithObjectsAndKeys:action, S(SPIRAL_KEY_ACTION), nonce,
                                                                   S(SPIRAL_KEY_NONCE), nil];
    /* atomic so launchd never hands the daemon a half written request */
    if (![req writeToFile:S(SPIRAL_REQUEST_PATH) atomically:YES]) {
        [self alert:L(@"ERROR_TITLE") message:L(@"REQUEST_FAILED") tag:0 confirm:nil];
    }
}

@end
