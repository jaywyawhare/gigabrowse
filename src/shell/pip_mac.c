#include "shell.h"
#include "media.h"
#define FontVariation MacFontVariation
#define Point MacPoint
#define Rect MacRect
#include <CoreVideo/CoreVideo.h>
#undef FontVariation
#undef Point
#undef Rect
#undef MIN
#undef MAX
#include "video_mac.h"
#include "motion.h"
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#define EDGE 16.0
#define SNAP 90.0

static struct {
    id panel, view, over;
    CGPoint grab;
    bool dragging, moved;
    f64 painted;
    bool blank;
} win;

/**
 * Tell the shared code where the window is.
 * @return (void)
 */
static void placed(void) {
    const CGRect r = MSG_RECT(win.panel, "frame");
    pip_placed((Rect){(f32)r.origin.x, (f32)r.origin.y, (f32)r.size.width, (f32)r.size.height});
}

/**
 * Turn painted pixels into an image; released by the caller.
 * @param s (Surface*)
 * @return (CGImageRef)
 */
static CGImageRef image_of(Surface* s) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef cx    = CGBitmapContextCreate(
        s->px, (size_t)s->w, (size_t)s->h, 8, (size_t)s->stride * 4, cs,
        (u32)kCGImageAlphaPremultipliedFirst | (u32)kCGBitmapByteOrder32Little);
    CGImageRef im = cx ? CGBitmapContextCreateImage(cx) : NULL;
    CGContextRelease(cx);
    CGColorSpaceRelease(cs);
    return im;
}

/**
 * Change layers without the animations that they have by default.
 * @param on (bool) begin or end
 * @return (void)
 */
static void still(bool on) {
    if (on) {
        MSG(void, CLS("CATransaction"), "begin");
        MSG(void, CLS("CATransaction"), "setDisableActions:", (BOOL)YES);
    } else
        MSG(void, CLS("CATransaction"), "commit");
}

/**
 * Paint the buttons anew, and plan when to do it again.
 * @return (void)
 */
static void paint_over(void) {
    if (!win.panel)
        return;
    const CGRect b = MSG_RECT(win.view, "bounds");
    const f64 dpr  = MSG(f64, win.panel, "backingScaleFactor");
    f64 next       = INFINITY;
    Surface* s     = surface_new((int)ceil(b.size.width * dpr), (int)ceil(b.size.height * dpr));
    if (!s)
        return;
    Canvas* c = canvas_new(s);
    canvas_set_transform(c, (Mat){(f32)dpr, 0, 0, (f32)dpr, 0, 0});
    pip_paint(c, &next);
    canvas_free(c);
    win.painted   = now_ms();
    win.blank     = !isfinite(next);
    CGImageRef im = image_of(s);
    surface_free(s);
    still(true);
    MSG(void, win.over, "setFrame:", b);
    MSG(void, win.over, "setContentsScale:", dpr);
    MSG(void, win.over, "setContents:", (id)im);
    still(false);
    CGImageRelease(im);
    MSG(void, CLS("NSObject"), "cancelPreviousPerformRequestsWithTarget:", win.view);
    if (isfinite(next) && next > win.painted)
        MSG(void, win.view, "performSelector:withObject:afterDelay:", sel_registerName("cbPaint:"),
            (id)NULL, (next - win.painted) / 1000 + .02);
}

/**
 * CBPip cbPaint: the buttons may have to go.
 * @param self (id)
 * @param c (SEL)
 * @param arg (id)
 * @return (void)
 */
static void view_paint(id self, SEL c, id arg) { paint_over(); }

/**
 * Return the visible part of the screen that the window is on.
 * @return (CGRect)
 */
static CGRect screen_now(void) {
    id screen = MSG(id, win.panel, "screen");
    screen    = screen ? screen : MSG(id, CLS("NSScreen"), "mainScreen");
    return screen ? MSG_RECT(screen, "visibleFrame") : CGRectMake(0, 0, 1440, 900);
}

/**
 * Return the size of the window for a picture, so that all of it is on the screen.
 * @param w (f32) wanted
 * @param ratio (f32) width to height
 * @return (Rect)
 */
static Rect fitted(f32 w, f32 ratio) {
    const CGRect all = screen_now();
    return pip_fit(
        w, ratio,
        (Rect){0, 0, (f32)(all.size.width - 2 * EDGE), (f32)(all.size.height - 2 * EDGE)});
}

/**
 * Bring the window into the corner that it was dropped near, and in any case onto the screen.
 * @return (void)
 */
static void snap(void) {
    const CGRect all = screen_now();
    CGRect r         = MSG_RECT(win.panel, "frame");
    const f64 left = all.origin.x + EDGE, low = all.origin.y + EDGE,
              right = all.origin.x + all.size.width - r.size.width - EDGE,
              high  = all.origin.y + all.size.height - r.size.height - EDGE;
    const bool nx   = fabs(r.origin.x - left) < SNAP || fabs(r.origin.x - right) < SNAP;
    const bool ny   = fabs(r.origin.y - low) < SNAP || fabs(r.origin.y - high) < SNAP;
    if (nx && ny) {
        r.origin.x = fabs(r.origin.x - left) < fabs(r.origin.x - right) ? left : right;
        r.origin.y = fabs(r.origin.y - low) < fabs(r.origin.y - high) ? low : high;
    }
    r.origin.x = MAX(left - EDGE, MIN(r.origin.x, right + EDGE));
    r.origin.y = MAX(low - EDGE, MIN(r.origin.y, high + EDGE));
    MSG(void, win.panel, "setFrame:display:animate:", r, (BOOL)YES,
        (BOOL)!app_home()->reduce_motion);
}

/**
 * NSResponder: all that the mouse does on the window, by selector.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void view_mouse(id self, SEL c, id ev) {
    const char* n    = sel_getName(c);
    const CGPoint at = MSG(CGPoint, ev, "locationInWindow");
    const CGRect b   = MSG_RECT(win.view, "bounds");
    const f32 x = (f32)at.x, y = (f32)(b.size.height - at.y);
    if (!win.panel)
        return;
    if (!strcmp(n, "mouseDown:")) {
        win.grab     = at;
        win.moved    = false;
        win.dragging = !pip_mouse(PIP_DOWN, x, y);
    } else if (!strcmp(n, "mouseDragged:")) {
        if (!win.dragging) {
            pip_mouse(PIP_DRAG, x, y);
            return;
        }
        const CGPoint p = MSG(CGPoint, CLS("NSEvent"), "mouseLocation");
        win.moved       = true;
        MSG(void, win.panel, "setFrameOrigin:", CGPointMake(p.x - win.grab.x, p.y - win.grab.y));
    } else if (!strcmp(n, "mouseUp:")) {
        if (win.dragging && win.moved)
            snap();
        else if (win.dragging && MSG(long, ev, "clickCount") == 2)
            pip_press(PIP_BACK);
        win.dragging = false;
        pip_mouse(PIP_UP, x, y);
    } else
        pip_mouse(!strcmp(n, "mouseExited:") ? PIP_LEAVE : PIP_MOVE, x, y);
}

/**
 * NSView acceptsFirstMouse: a click works at once, though the window is never in front.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (BOOL)
 */
static BOOL view_first(id self, SEL c, id ev) { return YES; }

/**
 * NSWindowDelegate windowDidMove: and windowDidResize:.
 * @param self (id)
 * @param c (SEL)
 * @param note (id)
 * @return (void)
 */
static void view_moved(id self, SEL c, id note) {
    if (!win.panel)
        return;
    placed();
    paint_over();
}

/**
 * Make the class of the view, once.
 * @return (Class)
 */
static Class view_class(void) {
    static Class k;
    if (k)
        return k;
    k                                = objc_allocateClassPair((Class)CLS("NSView"), "CBPip", 0);
    static const char* const mouse[] = {
        "mouseDown:", "mouseDragged:", "mouseUp:", "mouseEntered:", "mouseExited:", "mouseMoved:"};
    for (size_t i = 0; i < ARRAY_LEN(mouse); i++)
        class_addMethod(k, sel_registerName(mouse[i]), (IMP)view_mouse, "v@:@");
    class_addMethod(k, sel_registerName("acceptsFirstMouse:"), (IMP)view_first, "c@:@");
    class_addMethod(k, sel_registerName("cbPaint:"), (IMP)view_paint, "v@:@");
    class_addMethod(k, sel_registerName("windowDidMove:"), (IMP)view_moved, "v@:@");
    class_addMethod(k, sel_registerName("windowDidResize:"), (IMP)view_moved, "v@:@");
    objc_registerClassPair(k);
    return k;
}

/**
 * Make the view with its two layers.
 * @param b (CGRect)
 * @return (void)
 */
static void make_view(CGRect b) {
    win.view         = MSG(id, MSG(id, (id)view_class(), "alloc"), "initWithFrame:", b);
    id root          = MSG(id, CLS("CALayer"), "layer");
    win.over         = MSG(id, MSG(id, CLS("CALayer"), "layer"), "retain");
    CGColorRef black = CGColorCreateGenericGray(0, 1);
    MSG(void, root, "setBackgroundColor:", black);
    CGColorRelease(black);
    MSG(void, win.view, "setLayer:", root);
    MSG(void, win.view, "setWantsLayer:", (BOOL)YES);
    MSG(void, root, "setCornerRadius:", 10.0);
    MSG(void, root, "setMasksToBounds:", (BOOL)YES);
    MSG(void, root, "addSublayer:", win.over);
    id area = MSG(id, MSG(id, CLS("NSTrackingArea"), "alloc"),
                  "initWithRect:options:owner:userInfo:", CGRectZero, 0x1UL | 0x2 | 0x80 | 0x200,
                  win.view, (id)NULL);
    MSG(void, win.view, "addTrackingArea:", area);
    MSG(void, area, "release");
}

/**
 * Change how much of a window shows.
 * @param panel (id)
 * @param to (f64)
 * @param kind (MotionKind)
 * @return (void)
 */
static void fade(id panel, f64 to, MotionKind kind) {
    id how = CLS("NSAnimationContext");
    MSG(void, how, "beginGrouping");
    MSG(void, MSG(id, how, "currentContext"), "setDuration:", (f64)motion_ms[kind] / 1000);
    MSG(void, MSG(id, panel, "animator"), "setAlphaValue:", to);
    MSG(void, how, "endGrouping");
}

/**
 * Open the small window; it is not shown when a script drives the browser out of sight.
 * @param r (Rect) its size, and its place on the screen if at_place
 * @param at_place (bool)
 * @return (void)
 */
void plat_pip_open(Rect r, bool at_place) {
    if (win.panel || !MSG(BOOL, CLS("NSApplication"),
                          "respondsToSelector:", sel_registerName("sharedApplication")))
        return;
    void* pool     = objc_autoreleasePoolPush();
    const Rect fit = fitted(r.w, r.w / MAX(r.h, 1));
    if (rect_empty(fit)) {
        objc_autoreleasePoolPop(pool);
        pip_failed();
        return;
    }
    CGRect f = CGRectMake(r.x, r.y, fit.w, fit.h);
    if (!at_place) {
        const CGRect all = screen_now();
        f.origin.x       = all.origin.x + all.size.width - f.size.width - EDGE;
        f.origin.y       = all.origin.y + EDGE;
    }
    win.panel =
        MSG(id, MSG(id, CLS("NSPanel"), "alloc"), "initWithContentRect:styleMask:backing:defer:", f,
            1UL << 3 | 1UL << 7, 2UL, (BOOL)NO);
    MSG(void, win.panel, "setReleasedWhenClosed:", (BOOL)NO);
    MSG(void, win.panel, "setLevel:", 25L);
    MSG(void, win.panel, "setCollectionBehavior:", 1UL | 1UL << 4 | 1UL << 8 | 1UL << 6);
    MSG(void, win.panel, "setHidesOnDeactivate:", (BOOL)NO);
    MSG(void, win.panel, "setOpaque:", (BOOL)NO);
    MSG(void, win.panel, "setBackgroundColor:", MSG(id, CLS("NSColor"), "clearColor"));
    MSG(void, win.panel, "setHasShadow:", (BOOL)YES);
    MSG(void, win.panel, "setAcceptsMouseMovedEvents:", (BOOL)YES);
    MSG(void, win.panel, "setBecomesKeyOnlyIfNeeded:", (BOOL)YES);
    make_view(CGRectMake(0, 0, f.size.width, f.size.height));
    MSG(void, win.panel, "setContentView:", win.view);
    plat_pip_shape(fit.w / MAX(fit.h, 1));
    MSG(void, win.panel, "setDelegate:", win.view);
    if (!drive_asks()) {
        MSG(void, win.panel, "setAlphaValue:", 0.);
        MSG(void, win.panel, "orderFrontRegardless");
        fade(win.panel, 1, MOTION_ENTER);
    }
    placed();
    objc_autoreleasePoolPop(pool);
}

/**
 * Give the window the proportions of the picture, which it keeps when it is resized.
 * @param ratio (f32) width by height
 * @return (void)
 */
void plat_pip_shape(f32 ratio) {
    if (!win.panel || !(ratio > .05f && ratio < 20))
        return;
    CGRect r        = MSG_RECT(win.panel, "frame");
    const Rect size = fitted((f32)r.size.width, ratio);
    if (rect_empty(size))
        return;
    r.origin.y += r.size.height - size.h;
    r.size = CGSizeMake(size.w, size.h);
    MSG(void, win.panel, "setContentAspectRatio:", CGSizeMake(ratio * 1000, 1000));
    MSG(void, win.panel,
        "setContentMinSize:", CGSizeMake(MIN(180, size.w), MIN(180 / ratio, size.h)));
    MSG(void, win.panel, "setFrame:display:", r, (BOOL)YES);
    snap();
}

/**
 * Show a picture.
 * @param f (const MediaFrame*) stays alive until the next one is shown
 * @return (void)
 */
void plat_pip_frame(const MediaFrame* f) {
    if (!win.panel || !f->native)
        return;
    id root = MSG(id, win.view, "layer");
    still(true);
    video_layer_picture(root, f);
    MSG(void, root,
        "setContentsGravity:", MSG(id, CLS("NSString"), "stringWithUTF8String:", "resizeAspect"));
    still(false);
    if (!win.blank && now_ms() - win.painted > 250)
        paint_over();
}

/**
 * What lies over the picture has changed.
 * @return (void)
 */
void plat_pip_dirty(void) { paint_over(); }

/**
 * Close the small window.
 * @return (void)
 */
void plat_pip_close(void) {
    if (!win.panel)
        return;
    id panel  = win.panel;
    win.panel = NULL;
    MSG(void, CLS("NSObject"), "cancelPreviousPerformRequestsWithTarget:", win.view);
    MSG(void, panel, "setDelegate:", (id)NULL);
    fade(panel, 0, MOTION_LEAVE);
    MSG(void, panel, "setIgnoresMouseEvents:", (BOOL)YES);
    MSG(void, panel, "performSelector:withObject:afterDelay:", sel_registerName("orderOut:"),
        (id)NULL, (f64)motion_ms[MOTION_LEAVE] / 1000);
    MSG(id, win.over, "autorelease");
    MSG(id, win.view, "autorelease");
    MSG(id, panel, "autorelease");
    win.view = win.over = NULL;
}
