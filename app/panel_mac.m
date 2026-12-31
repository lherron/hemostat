// What `ui` 0.0.26 cannot do for a floating panel: drag it from anywhere, reopen it where it was
// left, offer a right-click Quit, and stay out of the Dock.
#import <AppKit/AppKit.h>

static NSString *const kOriginKey = @"panelTopLeft";
static const CGFloat kScreenInset = 12.0;
static const CGFloat kCornerRadius = 14.0;

static NSPanel *g_panel;

// The host asks for a regular (Dock) app and sends every event through NSApp, so owning NSApp
// is enough: no swizzling and no event monitors.
@interface HemostatApplication : NSApplication
@end

@implementation HemostatApplication
- (BOOL)setActivationPolicy:(NSApplicationActivationPolicy)policy {
    (void)policy;
    return [super setActivationPolicy:NSApplicationActivationPolicyAccessory];
}

- (void)sendEvent:(NSEvent *)event {
    if (g_panel && event.window == g_panel) {
        if (event.type == NSEventTypeLeftMouseDown) {
            [g_panel performWindowDragWithEvent:event];
            return;
        }
        if (event.type == NSEventTypeRightMouseDown) {
            NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
            [menu addItemWithTitle:@"Quit hemostat" action:@selector(terminate:) keyEquivalent:@""].target = self;
            [NSMenu popUpContextMenu:menu withEvent:event forView:g_panel.contentView];
            return;
        }
    }
    [super sendEvent:event];
}
@end

static NSPoint default_top_left(NSSize size) {
    NSRect vf = NSScreen.screens.firstObject.visibleFrame;
    return NSMakePoint(NSMaxX(vf) - size.width - kScreenInset, NSMaxY(vf) - kScreenInset);
}

// A saved spot counts only if the whole panel's top edge would still be on one screen.
static bool on_screen(NSPoint top_left, NSSize size) {
    NSRect top = NSMakeRect(top_left.x, top_left.y - 40.0, size.width, 40.0);
    for (NSScreen *screen in NSScreen.screens) {
        if (NSContainsRect(screen.frame, top)) return true;
    }
    return false;
}

static void save_origin(void) {
    NSRect f = g_panel.frame;
    [NSUserDefaults.standardUserDefaults setObject:NSStringFromPoint(NSMakePoint(NSMinX(f), NSMaxY(f)))
                                            forKey:kOriginKey];
}

// Call before the first `ui` window opens.
void hemostat_panel_prepare(void) {
    [HemostatApplication sharedApplication];
}

// Adopts the open (still hidden) panel. Returns 0 if there is none.
uint32_t hemostat_panel_attach(void) {
    @autoreleasepool {
        for (NSWindow *w in NSApp.windows) {
            if ([w isKindOfClass:NSPanel.class]) g_panel = (NSPanel *)w;
        }
        if (!g_panel) return 0;
        g_panel.contentView.layer.cornerRadius = kCornerRadius;
        g_panel.contentView.layer.masksToBounds = YES;

        NSSize size = g_panel.frame.size;
        NSString *saved = [NSUserDefaults.standardUserDefaults stringForKey:kOriginKey];
        NSPoint spot = saved ? NSPointFromString(saved) : NSZeroPoint;
        if (!saved || !on_screen(spot, size)) spot = default_top_left(size);
        [g_panel setFrameTopLeftPoint:spot];

        [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidMoveNotification
                                                        object:g_panel
                                                         queue:nil
                                                    usingBlock:^(NSNotification *n) { (void)n; save_origin(); }];
        return 1;
    }
}
