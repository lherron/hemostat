// What `ui` 0.0.26 cannot do for a floating panel: drag it from anywhere, reopen it where it was
// left, offer a right-click menu (Open Settings, Configure with Agent, Quit), and stay out of the Dock.
#import <AppKit/AppKit.h>

static NSString *const kOriginKey = @"panelTopLeft";
static const CGFloat kScreenInset = 12.0;
static const CGFloat kCornerRadius = 14.0;

static NSString *const kAgentPrompt =
    @"Help me customize hemostat, my macOS system monitor panel "
    @"(https://github.com/lherron/hemostat#settings).\n"
    @"\n"
    @"Read my current config at ~/.config/hemostat/settings.toml first, then ask what I'd like to "
    @"change (which cards to show and their order, core visualization style, process counts, "
    @"temperature unit, or color palette and load tint).\n"
    @"\n"
    @"Rules for ~/.config/hemostat/settings.toml:\n"
    @"- Saving the file hot-reloads the running panel within ~2 seconds (no restart needed). "
    @"Unknown keys or invalid values show an error line at the bottom of the panel.\n"
    @"- cards: non-empty list with no duplicates, chosen from: \"load\", \"cores\", \"cpu\", "
    @"\"gpu\", \"processes\", \"uptime\", \"memory\", \"disk\".\n"
    @"- cpu_processes, gpu_processes, memory_processes, disk_processes: 0 to 10 (0 hides that "
    @"list; cpu_processes and gpu_processes cannot both be 0 if \"processes\" is in cards).\n"
    @"- temperature: \"F\" or \"C\".\n"
    @"- cores_style: \"chip\", \"skyline\", \"threads\", or \"dials\".\n"
    @"- [colors]: #RRGGBB strings for panel, card, card_border, divider, title, text, muted, "
    @"track, series_1, series_1_full, series_2, series_2_full, series_3.\n"
    @"- [load_tint]: numbers from and full (full > from), plus #RRGGBB strings for panel, card, "
    @"card_border, divider, muted.\n"
    @"- Keep any comments in the file tidy and confirm when you've saved the changes.\n";

static NSPanel *g_panel;

static NSString *settings_path(void) {
    NSString *home = NSProcessInfo.processInfo.environment[@"HOME"];
    if (!home.length) home = NSHomeDirectory();
    return [home stringByAppendingPathComponent:@".config/hemostat/settings.toml"];
}

// The host asks for a regular (Dock) app and sends every event through NSApp, so owning NSApp
// is enough: no swizzling and no event monitors.
@interface HemostatApplication : NSApplication
@end

@implementation HemostatApplication
- (BOOL)setActivationPolicy:(NSApplicationActivationPolicy)policy {
    (void)policy;
    return [super setActivationPolicy:NSApplicationActivationPolicyAccessory];
}

- (void)openSettings:(id)sender {
    (void)sender;
    NSString *path = settings_path();
    NSWorkspace *ws = NSWorkspace.sharedWorkspace;
    if (![NSFileManager.defaultManager fileExistsAtPath:path]) {
        NSString *dir = path.stringByDeletingLastPathComponent;
        [ws openURL:[NSURL fileURLWithPath:dir]];
        return;
    }
    NSURL *url = [NSURL fileURLWithPath:path];
    if ([ws URLForApplicationToOpenURL:url]) {
        [ws openURL:url];
        return;
    }
    NSURL *textEdit = [ws URLForApplicationWithBundleIdentifier:@"com.apple.TextEdit"];
    if (textEdit) {
        [ws openURLs:@[url]
            withApplicationAtURL:textEdit
                   configuration:[NSWorkspaceOpenConfiguration configuration]
               completionHandler:nil];
    } else {
        [ws activateFileViewerSelectingURLs:@[url]];
    }
}

- (void)configureWithAgent:(id)sender {
    (void)sender;
    NSPasteboard *pb = NSPasteboard.generalPasteboard;
    [pb clearContents];
    [pb setString:kAgentPrompt forType:NSPasteboardTypeString];

    dispatch_async(dispatch_get_main_queue(), ^{
        [self activate];
        NSAlert *alert = [[NSAlert alloc] init];
        alert.alertStyle = NSAlertStyleInformational;
        alert.messageText = @"Configuration prompt copied";
        alert.informativeText =
            @"Paste it into Claude Code, Codex, or your favorite coding agent to customize "
            @"hemostat's cards, layout, and colors.\n\n"
            @"Changes saved to ~/.config/hemostat/settings.toml appear on the panel automatically.";
        [alert addButtonWithTitle:@"OK"];
        if (g_panel) alert.window.level = g_panel.level + 1;
        [alert runModal];
    });
}

- (void)sendEvent:(NSEvent *)event {
    if (g_panel && event.window == g_panel) {
        if (event.type == NSEventTypeLeftMouseDown) {
            [g_panel performWindowDragWithEvent:event];
            return;
        }
        if (event.type == NSEventTypeRightMouseDown) {
            NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
            [menu addItemWithTitle:@"Open Settings…" action:@selector(openSettings:) keyEquivalent:@""].target = self;
            [menu addItemWithTitle:@"Configure with Agent…" action:@selector(configureWithAgent:) keyEquivalent:@""].target = self;
            [menu addItem:[NSMenuItem separatorItem]];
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
