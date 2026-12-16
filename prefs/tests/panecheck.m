/* loads the pane outside settings and prints the rows it builds for each status the daemon can report */
#import <Foundation/Foundation.h>
#import <Preferences/PSSpecifier.h>
#include <dlfcn.h>

@interface NSObject (PaneCheck)
- (NSArray *)specifiers;
@end
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

__attribute__((constructor)) static void panecheck(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    const char *bundle = getenv("PANE_BUNDLE");
    if (!bundle) return;
    /* the test writes and deletes the real status file, so it must never run beside a live install */
    struct stat st;
    if (lstat("/Library/Spiral", &st) == 0) {
        printf("refusing to run: /Library/Spiral exists, so spiral is installed on this device\n");
        _exit(1);
    }
    if (mkdir("/Library/Spiral", 0755) != 0) {
        printf("cannot create /Library/Spiral\n");
        _exit(1);
    }
    if (!dlopen("/System/Library/Frameworks/UIKit.framework/UIKit", RTLD_NOW) ||
        !dlopen("/System/Library/PrivateFrameworks/Preferences.framework/Preferences", RTLD_NOW)) {
        printf("framework load failed\n");
        _exit(1);
    }
    NSBundle *b = [NSBundle bundleWithPath:[NSString stringWithUTF8String:bundle]];
    if (![b load]) {
        printf("bundle load failed\n");
        _exit(1);
    }
    NSArray *cases = [NSArray arrayWithObjects:
        [NSDictionary dictionary],
        [NSDictionary dictionaryWithObjectsAndKeys:@"downloading", @"State", [NSNumber numberWithDouble:0.42], @"Progress", @"Streaming the restore image", @"Detail", nil],
        [NSDictionary dictionaryWithObjectsAndKeys:@"installing", @"State", nil],
        [NSDictionary dictionaryWithObjectsAndKeys:@"installed", @"State", [NSNumber numberWithBool:YES], @"NeedsRespring", nil],
        [NSDictionary dictionaryWithObjectsAndKeys:@"failed", @"State", @"The download stopped early.", @"Error", nil],
        [NSDictionary dictionaryWithObjectsAndKeys:@"removing", @"State", [NSNumber numberWithDouble:7], @"Progress", nil],
        nil];
    for (NSDictionary *c in cases) {
        if ([c count]) [c writeToFile:@"/Library/Spiral/status.plist" atomically:YES];
        else unlink("/Library/Spiral/status.plist");
        id controller = [[[b principalClass] alloc] init];
        printf("== %s\n", [[c objectForKey:@"State"] ?: @"(no status file)" UTF8String]);
        for (PSSpecifier *s in [controller specifiers]) {
            NSString *footer = [s propertyForKey:@"footerText"];
            NSString *value = [s.name isEqualToString:@"Status"] ? [controller performSelector:@selector(statusValue:) withObject:s] : nil;
            printf("  %s%s%s%s\n", [s.name ?: @"<group>" UTF8String], value ? " = " : "", value ? [value UTF8String] : "",
                   footer ? [[@" | " stringByAppendingString:[footer substringToIndex:MIN([footer length], (NSUInteger)60)]] UTF8String] : "");
        }
        [controller release];
    }
    [pool release];
    /* only the folder this test created, holding only its status file, is removed */
    unlink("/Library/Spiral/status.plist");
    rmdir("/Library/Spiral");
    fflush(stdout);
    _exit(0);
}
