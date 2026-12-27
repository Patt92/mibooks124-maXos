/* Helps fingers hit small controls. The touchscreen driver (malum-kext/mibooks/touch_sc8180x.cpp) tells through /dev/malum-touch where a finger went down.
 * If that is beside a button in the upper part of a window or in the menu bar, this program answers with a place on it, and the driver clicks there when the
 * finger leaves. No answer, or one too far away: the click stays where the finger was.
 *
 * Runs in the user's session (local.malum.touch.plist) and needs the permission under System Settings, Privacy & Security, Accessibility. Only the
 * window's top is searched: asking web pages for their controls would switch on Safari's accessibility tree, which slows every page down. */
#import <ApplicationServices/ApplicationServices.h>
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>

struct place { /* as in the driver: number of the touch, sixteenths of a point */
    uint32_t touch;
    int32_t x, y;
};
static const double kReach = 20, kTop = 56, kMenuBar = 40;

/* The point lies near the menu bar or the top of the window in front there. */
static bool at_a_top(CGPoint p) {
    if (p.y < kMenuBar) return true;
    NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    for (NSDictionary *w in windows) { /* front to back */
        CGRect r;
        if ([w[(id)kCGWindowLayer] intValue] != 0 || !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r)) continue;
        if (CGRectContainsPoint(CGRectInset(r, -kReach / 2, -kReach / 2), p)) return p.y < r.origin.y + kTop;
    }
    return false;
}

/* The control at a point, if there is one that a click triggers. */
static bool control_at(AXUIElementRef everything, CGPoint p, CGRect *frame) {
    static NSSet *roles;
    if (!roles)
        roles = [NSSet setWithArray:@[@"AXButton", @"AXMenuButton", @"AXPopUpButton", @"AXCheckBox", @"AXRadioButton", @"AXMenuBarItem", @"AXMenuItem", @"AXTextField"]];
    AXUIElementRef e = NULL;
    if (AXUIElementCopyElementAtPosition(everything, (float)p.x, (float)p.y, &e) != kAXErrorSuccess || !e) return false;
    CFTypeRef role = NULL, position = NULL, size = NULL;
    CGPoint at = CGPointZero;
    CGSize extent = CGSizeZero;
    const bool good = AXUIElementCopyAttributeValue(e, kAXRoleAttribute, &role) == kAXErrorSuccess && CFGetTypeID(role) == CFStringGetTypeID() &&
                      [roles containsObject:(__bridge NSString *)role] && AXUIElementCopyAttributeValue(e, kAXPositionAttribute, &position) == kAXErrorSuccess &&
                      AXUIElementCopyAttributeValue(e, kAXSizeAttribute, &size) == kAXErrorSuccess && CFGetTypeID(position) == AXValueGetTypeID() &&
                      CFGetTypeID(size) == AXValueGetTypeID() && AXValueGetValue(position, kAXValueTypeCGPoint, &at) && AXValueGetValue(size, kAXValueTypeCGSize, &extent) &&
                      extent.width > 0 && extent.height > 0;
    if (role) CFRelease(role);
    if (position) CFRelease(position);
    if (size) CFRelease(size);
    CFRelease(e);
    *frame = (CGRect){at, extent};
    return good;
}

/* The nearest place on a control within reach. False: the finger is on one already, or none is near. */
static bool aim(AXUIElementRef everything, CGPoint p, CGPoint *to) {
    CGRect r;
    if (control_at(everything, p, &r)) return false;
    double best = kReach;
    for (int ring = 1; ring <= 2 && best >= kReach; ++ring)
        for (int k = 0; k < 8; ++k) {
            const double angle = k * M_PI / 4, away = ring * kReach / 2;
            if (!control_at(everything, CGPointMake(p.x + cos(angle) * away, p.y + sin(angle) * away), &r)) continue;
            const double in_x = MIN(6, r.size.width / 2), in_y = MIN(6, r.size.height / 2);
            const CGPoint q = {MIN(MAX(p.x, CGRectGetMinX(r) + in_x), CGRectGetMaxX(r) - in_x), MIN(MAX(p.y, CGRectGetMinY(r) + in_y), CGRectGetMaxY(r) - in_y)};
            const double d = hypot(q.x - p.x, q.y - p.y);
            if (d < best) best = d, *to = q;
        }
    return best < kReach;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        AXUIElementRef everything = AXUIElementCreateSystemWide();
        AXUIElementSetMessagingTimeout(everything, 0.1f);
        if (argc == 3) { /* aim X Y: shows what a touch there would become */
            const CGPoint p = {atof(argv[1]), atof(argv[2])};
            CGPoint to = p;
            const bool top = at_a_top(p), found = top && aim(everything, p, &to);
            printf("trusted %d, top %d, moved %d: %.1f %.1f\n", AXIsProcessTrusted(), top, found, to.x, to.y);
            return 0;
        }
        if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) @{(__bridge id)kAXTrustedCheckOptionPrompt : @YES}))
            while (!AXIsProcessTrusted()) sleep(3);
        const int device = open("/dev/malum-touch", O_RDWR);
        if (device < 0) {
            perror("/dev/malum-touch");
            return 1;
        }
        struct place t;
        while (read(device, &t, sizeof(t)) == sizeof(t))
            @autoreleasepool {
                const CGPoint p = {t.x / 16.0, t.y / 16.0};
                CGPoint to;
                if (!at_a_top(p) || !aim(everything, p, &to)) continue;
                t.x = (int32_t)lround(to.x * 16);
                t.y = (int32_t)lround(to.y * 16);
                (void)write(device, &t, sizeof(t)); /* refused if the finger has left meanwhile */
            }
    }
    return 1;
}
