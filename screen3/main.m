// SPDX-License-Identifier: GPL-2.0-only
// Screen3: an extra desktop on a USB to HDMI/VGA adapter with the MacroSilicon chip 534d:6021
#import <AppKit/AppKit.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include "chip.h"
#include "frame.h"

static void speak(const char *fmt, ...) {
    char t[32]; time_t n = time(NULL); struct tm tm; localtime_r(&n, &tm); strftime(t, sizeof t, "%H:%M:%S ", &tm);
    char l[600]; va_list a; va_start(a, fmt); vsnprintf(l, sizeof l, fmt, a); va_end(a);
    fprintf(stderr, "%s%s\n", t, l);
}
void (*say)(const char *, ...) = speak;
static double now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

// ---- what the adapter says about itself and its screen
static int look(chip_screen *s) {
    uint8_t e[128] = {0};
    int port = chip_port(), in = chip_plugged(), r = chip_edid(e);
    if (port < 0 || in < 0 || r < 0) { say("the adapter does not answer (0x%x 0x%x 0x%x)", port, in, r); return -1; }
    chip_parse_edid(e, s);
    say("adapter: USB %d, port type %d, chip %02x%02x%02x, screen plugged in: %s", usb_speed(), port, chip_read(0xf000) & 255, chip_read(0xf001) & 255, chip_read(0xf002) & 255, in ? "yes" : "no");
    if (s->ok) say("screen: %s, %dx%d, %dx%d mm", s->name[0] ? s->name : "(no name)", s->w, s->h, s->mm_w, s->mm_h);
    else say("screen: sends no usable data (%02x %02x %02x %02x)", e[0], e[1], e[2], e[3]);
    return in;
}
static const chip_mode *best(const chip_screen *s) {
    const chip_mode *m = s->ok ? chip_find(s->w, s->h) : NULL;
    if (m) return m;
    if (s->ok && s->w >= 1920 && s->h >= 1080) return chip_find(1920, 1080);
    return chip_find(1024, 768);
}

// ---- test: colour bars straight to the adapter, without an extra desktop and without permission
static void bars(uint8_t *b, int w, int h, int at) {
    static const uint32_t c[8] = {0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000};
    for (int y = 0; y < h; y++) { uint32_t *p = (uint32_t *)(b + (size_t)y * w * 4);
        for (int x = 0; x < w; x++) p[x] = (y < 4 || y >= h - 4 || x < 4 || x >= w - 4) ? 0xffffff : (x >= at && x < at + 40 && y > h / 2) ? 0xff8000 : c[x * 8 / w]; }
}
static double run_test(const chip_mode *m, double secs, int whole) {
    frame f; if (frame_init(&f, m->w, m->h, 0)) return -1;
    uint8_t *b = malloc((size_t)m->w * m->h * 4), *o = malloc(frame_max(&f));
    int n = 0, bad = 0; double t0 = now(), t;
    while ((t = now() - t0) < secs && bad < 5) {
        bars(b, m->w, m->h, (int)(t * 200) % (m->w - 40));
        if (whole) frame_all(&f);
        frame_feed(&f, b, (size_t)m->w * 4);
        size_t len = frame_take(&f, o);
        if (!len) { usleep(3000); continue; }
        double s = now();
        if (usb_send(o, len)) { bad++; frame_failed(&f); } else n++;
        if ((s = 1 / 60. - (now() - s)) > 0) usleep((useconds_t)(s * 1e6));
    }
    t = now() - t0; free(b); free(o); frame_free(&f);
    return bad >= 5 ? -1 : n / t;
}
static int test(void) {
    int r = chip_reach();
    if (r) { say(r == 1 ? "TEST_STOP the adapter 534D:6021 is not seen. Is it plugged in?" : "TEST_STOP the adapter is seen but cannot be used"); return 1; }
    chip_screen s; int in = look(&s);
    if (in < 0) { usb_close(); say("TEST_STOP"); return 1; }
    if (!in) say("no screen found on the adapter. Trying a picture anyway");
    const chip_mode *m = best(&s), *l = chip_find(1280, 720);
    say("colour bars at %dx%d for 20 seconds: look at the screen on the adapter", m->w, m->h);
    if ((r = chip_start(m))) { say("TEST_STOP the resolution was refused (0x%x)", r); usb_close(); return 1; }
    double a = run_test(m, 6, 1), b = run_test(m, 14, 0), c = -1;
    if (m != l && (!s.ok || (s.w >= 1280 && s.h >= 720)) && !chip_start(l)) { say("the same at 1280x720 for 8 seconds"); c = run_test(l, 8, 1); }
    chip_stop(); usb_close();
    if (a < 0 || b < 0) { say("TEST_STOP the picture could not be sent"); return 1; }
    say("speed: whole picture %.1f a second at %dx%d, moving block %.1f, whole picture %.1f at 1280x720", a, m->w, m->h, b, c);
    say("TEST_SENT  The picture was sent. Only you can see if it arrived");
    return 0;
}

// ---- smoothness: moves windows by itself and reads the GTX driver's frame counters
#include <sys/sysctl.h>
static long long counter(const char *n) { char k[64]; snprintf(k, sizeof k, "debug.nvaccel_%s", n); long long v = 0; size_t s = sizeof v; return sysctlbyname(k, &v, &s, NULL, 0) ? -1 : s == 4 ? (int)v : v; }
static NSScreen *screen_of(int usb) {
    for (NSScreen *s in NSScreen.screens) {
        CGDirectDisplayID d = [s.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
        if (!CGDisplayIsBuiltin(d) && (CGDisplayVendorNumber(d) == 0x534d) == usb) return s;
    }
    return nil;
}
static NSWindow *mover(NSScreen *s, double part, NSColor *c) {
    NSRect f = s.frame;
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(f.origin.x, f.origin.y, f.size.width * part, f.size.height * part) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    w.releasedWhenClosed = NO; w.level = NSFloatingWindowLevel; w.backgroundColor = c; w.ignoresMouseEvents = YES; w.hasShadow = NO;
    [w orderFrontRegardless];
    return w;
}
static void place(NSWindow *w, NSScreen *s, double t) {
    NSRect f = s.frame, g = w.frame;
    [w setFrameOrigin:NSMakePoint(round(f.origin.x + (f.size.width - g.size.width) * (.5 + .5 * sin(t * 2.5))), round(f.origin.y + (f.size.height - g.size.height) * (.5 + .5 * cos(t * 2.5))))];
}
static int smooth(const char *name, int busy) {
    [NSApplication sharedApplication]; NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
    NSScreen *a = screen_of(0), *b = busy ? screen_of(1) : nil;
    if (!a || counter("show_frames") < 0) { say("SMOOTH_STOP no screen on the GTX"); return 1; }
    if (busy && !b) { say("SMOOTH_STOP the USB screen is not there"); return 1; }
    NSWindow *wa = mover(a, .4, NSColor.systemOrangeColor), *wb = b ? mover(b, .7, NSColor.systemBlueColor) : nil;
    static const char *n[5] = {"show_frames", "gap_1", "gap_2", "gap_3", "gap_more"};
    static long long c0[5], c1[5]; __block double t0 = now(), last = t0, worst = 0; __block int stage = 0;
    dispatch_source_t tm = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, DISPATCH_TIMER_STRICT, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(tm, DISPATCH_TIME_NOW, NSEC_PER_SEC / 120, 0);
    dispatch_source_set_event_handler(tm, ^{
        double t = now() - t0;
        place(wa, a, t); if (wb) place(wb, b, t);
        if (stage == 0 && t > 2) { stage = 1; for (int i = 0; i < 5; i++) c0[i] = counter(n[i]); last = now(); }      // two seconds to get going
        if (stage == 1) { if (now() - last > worst) worst = now() - last; last = now(); }
        if (stage == 1 && t > 12) {
            for (int i = 0; i < 5; i++) c1[i] = counter(n[i]);
            double g = 0; for (int i = 1; i < 5; i++) g += c1[i] - c0[i]; if (g < 1) g = 1;
            say("%-34s %.1f frames a second, on time %.1f%%, one late %lld, two late %lld, more %lld, longest wait of a program %.0f ms", name, (c1[0] - c0[0]) / (t - 2), 100 * (c1[1] - c0[1]) / g, c1[2] - c0[2], c1[3] - c0[3], c1[4] - c0[4], worst * 1000);
            exit(0);
        }
    });
    dispatch_resume(tm); [NSApp run];
    return 0;
}

// ---- private part of macOS that makes an extra desktop, looked up when the app runs
@protocol VDesc <NSObject>
@property(retain) dispatch_queue_t queue; @property(retain) NSString *name;
@property unsigned int maxPixelsWide, maxPixelsHigh, serialNum, productID, vendorID;
@property CGSize sizeInMillimeters; @property CGPoint redPrimary, greenPrimary, bluePrimary, whitePoint;
@end
@protocol VMode <NSObject> - (id)initWithWidth:(unsigned int)w height:(unsigned int)h refreshRate:(double)r; @end
@protocol VSet <NSObject> @property(retain) NSArray *modes; @property unsigned int hiDPI; @end
@protocol VDisp <NSObject> @property(readonly) unsigned int displayID; - (id)initWithDescriptor:(id)d; - (BOOL)applySettings:(id)s; @end

@interface App : NSObject <NSApplicationDelegate, SCStreamOutput, SCStreamDelegate>
@end
// shared between the capture, the USB thread and the menu; under mu
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cv = PTHREAD_COND_INITIALIZER;
static frame   fr;
static int     want_w, want_h, news, quitting, asleep;
static char    status[160] = "Starting";
static double  fps_now, send_now;                  // updates a second, average seconds one takes on USB
static int     turn;                               // 0, 90, 180, 270; changed on the main thread, under mu
static const chip_mode *signal_for(int w, int h) { return turn % 180 ? chip_find(h, w) : chip_find(w, h); }
static App    *app;
static void put_status(NSString *s) {
    pthread_mutex_lock(&mu); int same = !strcmp(status, s.UTF8String); if (!same) strlcpy(status, s.UTF8String, sizeof status); pthread_mutex_unlock(&mu);
    if (!same) say("%s", s.UTF8String);
}
static void cv_wait(double secs) { struct timespec d = {(time_t)secs, (long)((secs - (time_t)secs) * 1e9)}; pthread_cond_timedwait_relative_np(&cv, &mu, &d); }

@implementation App {
    NSStatusItem *item; NSMenuItem *line, *speed, *perm;
    id<VDisp> disp; SCStream *stream; dispatch_queue_t q; int starting, cw, ch; double again; chip_screen scr; NSMenu *turns; SCStreamConfiguration *conf; int rate, calm;
}
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    q = dispatch_queue_create("screen3.capture", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    item.button.image = [NSImage imageWithSystemSymbolName:@"display.2" accessibilityDescription:@"Screen3"];
    if (!item.button.image) item.button.title = @"S3";
    NSMenu *m = [NSMenu new]; m.autoenablesItems = NO;
    line = [m addItemWithTitle:@"Starting" action:nil keyEquivalent:@""]; line.enabled = NO;
    speed = [m addItemWithTitle:@"" action:nil keyEquivalent:@""]; speed.enabled = NO;
    [m addItem:NSMenuItem.separatorItem];
    perm = [m addItemWithTitle:@"Allow Screen Recording…" action:@selector(openPerm) keyEquivalent:@""]; perm.target = self;
    turns = [NSMenu new]; turns.autoenablesItems = NO;
    for (int a = 0; a < 360; a += 90) { NSMenuItem *i = [turns addItemWithTitle:a ? [NSString stringWithFormat:@"%d°", a] : @"Standard" action:@selector(turnTo:) keyEquivalent:@""]; i.tag = a; i.target = self; i.state = a == turn; }
    [m addItemWithTitle:@"Rotation" action:nil keyEquivalent:@""].submenu = turns;
    [m addItemWithTitle:@"Display Settings…" action:@selector(openDisplays) keyEquivalent:@""].target = self;
    [m addItemWithTitle:@"Quit" action:@selector(quit) keyEquivalent:@"q"].target = self;
    item.menu = m;
    if (!CGPreflightScreenCaptureAccess()) CGRequestScreenCaptureAccess();
    NSNotificationCenter *c = NSWorkspace.sharedWorkspace.notificationCenter;
    [c addObserver:self selector:@selector(sleeps) name:NSWorkspaceWillSleepNotification object:nil];
    [c addObserver:self selector:@selector(wakes) name:NSWorkspaceDidWakeNotification object:nil];
    [NSTimer scheduledTimerWithTimeInterval:1 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    pthread_t t; extern void *usb_thread(void *); pthread_create(&t, NULL, usb_thread, NULL);
}
- (void)openPerm { [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture"]]; }
- (void)openDisplays { [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.Displays-Settings.extension"]]; }
// asking macOS for more pictures than USB can carry only slows down the other screens
- (void)adapt {
    if (!stream || starting || !conf) return;
    pthread_mutex_lock(&mu); double t = send_now; pthread_mutex_unlock(&mu);
    int r = t > .075 ? 8 : t > .035 ? 15 : 30;
    if (r > rate) { if (++calm < 2) return; } else calm = 0;                           // slow down at once, speed up after two calm seconds
    if (r == rate) return;
    calm = 0; rate = r; conf.minimumFrameInterval = CMTimeMake(1, r);
    [stream updateConfiguration:conf completionHandler:^(NSError *e) { if (e) say("rate: %s", e.localizedDescription.UTF8String ?: "?"); }];
}
- (void)turnTo:(NSMenuItem *)i {
    int old = turn, a = (int)i.tag;
    if (a == old) return;
    say("rotation %d", a);
    [NSUserDefaults.standardUserDefaults setInteger:a forKey:@"turn"];
    for (int k = 0; k < 360; k += 90) [turns itemWithTag:k].state = k == a;
    pthread_mutex_lock(&mu); turn = a; pthread_mutex_unlock(&mu);
    if (disp && (a - old) % 180) { [self removeDesktop]; [self addDesktop:scr]; }      // upright and flat are two different desktops for macOS
    else if (disp) [self stopCapture];                                                  // starts again by itself and sends everything
}
- (void)quit { [NSApp terminate:nil]; }
- (void)applicationWillTerminate:(NSNotification *)n { pthread_mutex_lock(&mu); quitting = 1; pthread_cond_broadcast(&cv); for (int i = 0; i < 30 && quitting != 2; i++) cv_wait(.1); pthread_mutex_unlock(&mu); }
- (void)sleeps { say("Mac goes to sleep"); pthread_mutex_lock(&mu); asleep = 1; pthread_cond_broadcast(&cv); for (int i = 0; i < 15 && asleep != 2; i++) cv_wait(.1); pthread_mutex_unlock(&mu); }
- (void)wakes { say("Mac woke up"); pthread_mutex_lock(&mu); asleep = 0; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu); }
- (void)tick {
    pthread_mutex_lock(&mu); NSString *s = @(status); double f = fps_now; int sl = asleep; pthread_mutex_unlock(&mu);
    line.title = s; speed.title = [NSString stringWithFormat:@"%.0f updates a second", f]; speed.hidden = !disp; perm.hidden = CGPreflightScreenCaptureAccess();
    if (!disp || sl) return;
    [self adapt];
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(disp.displayID);
    if (!m) return;
    int w = (int)CGDisplayModeGetPixelWidth(m), h = (int)CGDisplayModeGetPixelHeight(m); CGDisplayModeRelease(m);
    if (stream && (w != cw || h != ch)) { say("resolution is now %dx%d", w, h); [self stopCapture]; }
    if (!stream && !starting && now() > again) [self startCapture:w :h];
}
// ---- the extra desktop
- (BOOL)addDesktop:(chip_screen)s {
    if (disp) return YES;
    scr = s; int side = turn % 180 != 0;
    Class D = NSClassFromString(@"CGVirtualDisplayDescriptor"), M = NSClassFromString(@"CGVirtualDisplayMode"), S = NSClassFromString(@"CGVirtualDisplaySettings"), V = NSClassFromString(@"CGVirtualDisplay");
    if (!D || !M || !S || !V) { put_status(@"This macOS cannot add a desktop"); return NO; }
    const chip_mode *b = best(&s);
    NSMutableArray *modes = [NSMutableArray arrayWithObject:[(id<VMode>)[M alloc] initWithWidth:side ? b->h : b->w height:side ? b->w : b->h refreshRate:30]];
    for (int i = 0; i < chip_mode_count; i++) if (&chip_modes[i] != b && chip_modes[i].w <= b->w && chip_modes[i].h <= b->h)
        [modes addObject:[(id<VMode>)[M alloc] initWithWidth:side ? chip_modes[i].h : chip_modes[i].w height:side ? chip_modes[i].w : chip_modes[i].h refreshRate:30]];
    id<VDesc> d = [D new];
    d.queue = dispatch_get_main_queue(); d.name = s.name[0] ? [NSString stringWithFormat:@"%s (USB)", s.name] : @"USB screen";
    d.maxPixelsWide = side ? b->h : b->w; d.maxPixelsHigh = side ? b->w : b->h; d.vendorID = 0x534d; d.productID = s.product ? s.product : 0x6021; d.serialNum = side ? 2 : 1;
    d.sizeInMillimeters = s.mm_w && s.mm_h ? CGSizeMake(s.mm_w, s.mm_h) : CGSizeMake(b->w / 3.78, b->h / 3.78);
    if (side) d.sizeInMillimeters = CGSizeMake(d.sizeInMillimeters.height, d.sizeInMillimeters.width);
    d.redPrimary = CGPointMake(.64, .33); d.greenPrimary = CGPointMake(.3, .6); d.bluePrimary = CGPointMake(.15, .06); d.whitePoint = CGPointMake(.3127, .329);
    disp = [(id<VDisp>)[V alloc] initWithDescriptor:d];
    id<VSet> set = [S new]; set.hiDPI = 0; set.modes = modes;
    if (!disp || !disp.displayID || ![disp applySettings:set]) { disp = nil; put_status(@"macOS refused the extra desktop"); return NO; }
    say("extra desktop %u added, signal %dx%d, rotation %d", disp.displayID, b->w, b->h, turn);
    again = now() + 1;
    return YES;
}
- (void)removeDesktop { if (!disp) return; [self stopCapture]; disp = nil; say("extra desktop removed"); }
- (void)stopCapture { SCStream *s = stream; stream = nil; starting = 0; cw = ch = 0; [s stopCaptureWithCompletionHandler:^(NSError *e) { (void)e; }]; again = now() + .5; }
- (void)failed:(NSError *)e { say("capture: %s (%ld)", e.localizedDescription.UTF8String ?: "?", (long)e.code); starting = 0; stream = nil; cw = ch = 0; again = now() + 3; }
- (void)startCapture:(int)w :(int)h {
    if (!signal_for(w, h)) { put_status([NSString stringWithFormat:@"%dx%d does not work on the adapter, choose another size", w, h]); again = now() + 2; return; }
    if (!CGPreflightScreenCaptureAccess()) { put_status(@"Needs Screen Recording. After allowing it, quit and open Screen3 again"); again = now() + 2; return; }
    starting = 1; unsigned int want = disp.displayID;
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:NO completionHandler:^(SCShareableContent *c, NSError *e) { dispatch_async(dispatch_get_main_queue(), ^{
        if (!self->starting || !self->disp || self->disp.displayID != want) { self->starting = 0; return; }
        SCDisplay *d = nil; for (SCDisplay *x in c.displays) if (x.displayID == want) d = x;
        if (!d) { [self failed:e ?: [NSError errorWithDomain:@"desktop not listed yet" code:1 userInfo:nil]]; return; }
        SCStreamConfiguration *g = [SCStreamConfiguration new];
        g.width = w; g.height = h; g.pixelFormat = kCVPixelFormatType_32BGRA; g.colorSpaceName = kCGColorSpaceSRGB; g.minimumFrameInterval = CMTimeMake(1, 30); g.queueDepth = 3; g.showsCursor = YES;
        SCStream *s = [[SCStream alloc] initWithFilter:[[SCContentFilter alloc] initWithDisplay:d excludingWindows:@[]] configuration:g delegate:self];
        NSError *err = nil;
        if (![s addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:self->q error:&err]) { [self failed:err]; return; }
        self->stream = s; self->cw = w; self->ch = h; self->conf = g; self->rate = 30; self->calm = 0;
        [s startCaptureWithCompletionHandler:^(NSError *e2) { dispatch_async(dispatch_get_main_queue(), ^{
            if (self->stream != s) return;
            if (e2) { [self failed:e2]; return; }
            self->starting = 0; say("capture runs at %dx%d", w, h);
        }); }];
    }); }];
}
- (void)stream:(SCStream *)s didStopWithError:(NSError *)e { dispatch_async(dispatch_get_main_queue(), ^{ if (self->stream == s) [self failed:e]; }); }
- (void)stream:(SCStream *)s didOutputSampleBuffer:(CMSampleBufferRef)b ofType:(SCStreamOutputType)t {
    CVPixelBufferRef p = CMSampleBufferIsValid(b) ? CMSampleBufferGetImageBuffer(b) : NULL;      // pictures without news have no buffer
    if (t != SCStreamOutputTypeScreen || !p || CVPixelBufferLockBaseAddress(p, kCVPixelBufferLock_ReadOnly)) return;
    int w = (int)CVPixelBufferGetWidth(p), h = (int)CVPixelBufferGetHeight(p);
    pthread_mutex_lock(&mu);
    if (signal_for(w, h) && (fr.sw != w || fr.sh != h || fr.turn != turn)) { frame_free(&fr); if (!frame_init(&fr, w, h, turn)) { want_w = fr.w; want_h = fr.h; } }
    if (fr.shadow && fr.sw == w && fr.sh == h && (frame_feed(&fr, CVPixelBufferGetBaseAddress(p), CVPixelBufferGetBytesPerRow(p)) || fr.fresh)) { news = 1; pthread_cond_broadcast(&cv); }
    pthread_mutex_unlock(&mu);
    CVPixelBufferUnlockBaseAddress(p, kCVPixelBufferLock_ReadOnly);
}
@end

// ---- the only thread that talks to the adapter
static int desktop(int on, chip_screen s) { __block int ok = 1; dispatch_sync(dispatch_get_main_queue(), ^{ if (on) ok = [app addDesktop:s]; else [app removeDesktop]; }); return ok; }
void *usb_thread(void *x) {
    pthread_setname_np("usb");
    int have = 0, w = 0, h = 0, off = 0, n = 0; double lost = 0, seen = 0, spent = 0, last = 0, t0 = now();
    uint8_t *out = malloc(1920 * 1200 * 2 + 16); chip_screen s = {0}; (void)x;
    while (1) { @autoreleasepool {
        pthread_mutex_lock(&mu); int q = quitting, sl = asleep; pthread_mutex_unlock(&mu);
        if (q || sl) {
            if (have) { chip_stop(); usb_close(); have = 0; }
            pthread_mutex_lock(&mu); if (quitting) quitting = 2; else if (asleep) asleep = 2; pthread_cond_broadcast(&cv);
            if (quitting) { pthread_mutex_unlock(&mu); return NULL; }
            while (asleep && !quitting) cv_wait(1);
            pthread_mutex_unlock(&mu); lost = now(); continue;
        }
        if (!have) {
            if (lost && now() - lost > 8) { desktop(0, s); lost = 0; }      // a short interruption keeps the windows where they are
            int r = chip_reach(), in = r ? 0 : look(&s);
            if (r || in < 0) { if (!r) usb_close(); put_status(r == 1 ? @"Adapter not plugged in" : @"Adapter does not answer, trying again"); usleep(1500000); continue; }
            have = 1; w = h = 0; seen = 0; off = in ? 0 : 2; lost = 0;
        }
        if (off >= 2) {                                                     // adapter there, screen not
            desktop(0, s); put_status(@"No screen on the adapter"); usleep(1000000);
            int in = chip_plugged();
            if (in < 0) { usb_close(); have = 0; } else if (in && !look(&s)) in = 0;
            if (in > 0) { off = 0; w = h = 0; seen = 0; }
            continue;
        }
        if (!seen) { if (!desktop(1, s)) { usleep(3000000); continue; } seen = now(); }
        pthread_mutex_lock(&mu);
        if (!news) cv_wait(.5);
        size_t len = 0; int nw = want_w, nh = want_h, full = nw != w || nh != h;
        if (nw && !full && !asleep && !quitting) { len = frame_take(&fr, out); news = 0; }
        pthread_mutex_unlock(&mu);
        int err = 0;
        if (nw && full) {
            const chip_mode *m = chip_find(nw, nh);
            if (m) { err = chip_start(m); if (!err) { w = nw; h = nh; pthread_mutex_lock(&mu); frame_all(&fr); news = 1; pthread_mutex_unlock(&mu); put_status([NSString stringWithFormat:@"Running, signal %dx%d", w, h]); } }
            else usleep(500000);
        }
        if (len) {
            double t = 1 / 60. - (now() - last); if (t > 0) usleep((useconds_t)(t * 1e6));      // it takes one update per picture of the screen
            last = now(); err = usb_send(out, len); n++; spent += now() - last;
        }
        if (now() - t0 >= 1) { pthread_mutex_lock(&mu); fps_now = n / (now() - t0); send_now = n ? spent / n : 0; spent = 0; pthread_mutex_unlock(&mu); n = 0; t0 = now(); }
        if (!err && now() - seen > 2) { int in = chip_plugged(); seen = now(); if (in < 0) err = in; else off = in ? 0 : off + 1; }
        if (err) { put_status(@"Adapter lost, trying again"); usb_close(); have = 0; lost = now(); pthread_mutex_lock(&mu); if (fr.shadow) frame_all(&fr); pthread_mutex_unlock(&mu); usleep(500000); }
    } }
}
int main(int argc, char **argv) { @autoreleasepool {
    if (argc > 1 && !strcmp(argv[1], "--test")) return test();
    if (argc > 3 && !strcmp(argv[1], "--smooth")) return smooth(argv[2], atoi(argv[3]));
    if (argc > 1 && !strcmp(argv[1], "--allowed")) return !CGPreflightScreenCaptureAccess();
    NSString *log = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/Screen3.log"];
    freopen(log.fileSystemRepresentation, "w", stderr); setvbuf(stderr, NULL, _IOLBF, 0);
    if ([NSRunningApplication runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier ?: @""].count > 1) { say("already running"); return 0; }
    say("Screen3 version 3");
    [NSApplication sharedApplication]; NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
    turn = (int)[NSUserDefaults.standardUserDefaults integerForKey:@"turn"]; if (turn != 90 && turn != 180 && turn != 270) turn = 0;
    app = [App new]; NSApp.delegate = app;
    signal(SIGTERM, SIG_IGN); dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(t, ^{ [NSApp terminate:nil]; }); dispatch_resume(t);
    [NSApp run];
} return 0; }
