#include "keeps.h"
#include "cocoa.h"
#include "dev.h"
#include "dragout_mac.h"
#include "marks.h"
#include "vault.h"
#include "access.h"
#include "keydown.h"
#include "layers.h"
#include "objc.h"
#include "palette.h"
#include "pick.h"
#include "power.h"
#include "same.h"
#include "media.h"
#include "quick_cocoa.h"
#include "video_mac.h"
#include "webax_cocoa.h"
#include "parts_mac.h"
#include "release.h"
#include "remove.h"
#include "spell.h"
#include "motion.h"
#include "mirror.h"
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#define NBUF 3
#define MAX_HZ 120L

typedef struct LayerBuf {
    id surf[NBUF];
    int w, h, cur;
    int tab;
    CanvasSum shown[NBUF];
} LayerBuf;

typedef struct PWin {
    Win* w;
    id window, view, root, layer[L__N], link;
    f32 fade[L__N];
    bool waits;
    id face[L__N];
    VideoLayers video[L__N];
    PartLayers parts[L__N];
    u32 video_due;
    id frame;
    Map ax;
    WebTree* web;
    LayerBuf buf[L__N];
    bool rendering, full;
    f64 pinch;
    CGPoint pinch_at;
    id last_equiv;
    f64 last_equiv_t;
    bool marked;
    bool wants_code;
    NSRange_ marked_sel;
    f64 ticked, period;
    bool awake, silent;
} PWin;

extern id const NSTextContentTypeOneTimeCode;
BOOL handoff_arrived(id self, SEL c, id app_, id activity, id restore);
static void look_for_code(PWin* p);

static bool running, launched, show_windows = true;
static id ns_app, delegate;
static CFRunLoopTimerRef pump_timer;
static f64 due;
static bool pumping;
static id hist_menu, mark_menu_;
static long hist_fixed, mark_fixed;
static id share_menu;
static Buf fake_clip;

/**
 * Return an autoreleased NSString; an empty one when s is not valid UTF-8.
 * @param s (Str)
 * @return (id)
 */
static id nsn(Str s) {
    id o = MSG(id, MSG(id, CLS("NSString"), "alloc"),
               "initWithBytes:length:encoding:", (const void*)(s.p ? s.p : ""), (unsigned long)s.n,
               4UL);
    if (!o)
        return MSG(id, CLS("NSString"), "string");
    return MSG(id, o, "autorelease");
}

/**
 * Return an autoreleased NSString for a C string.
 * @param z (const char*)
 * @return (id)
 */
static id ns(const char* z) { return nsn(str_c(z)); }

/**
 * Return the UTF-8 of an NSString, valid as long as AppKit keeps it; empty for NULL.
 * @param s (id)
 * @return (Str)
 */
static Str from_ns(id s) {
    const char* z = s ? MSG(const char*, s, "UTF8String") : NULL;
    return str_c(z);
}

/**
 * Return the NSString of a string that may be an attributed one.
 * @param s (id)
 * @return (id)
 */
static id plain(id s) {
    return MSG(BOOL, s, "isKindOfClass:", CLS("NSAttributedString")) ? MSG(id, s, "string") : s;
}

/**
 * Return an autoreleased NSArray of up to two objects; NULL ends it.
 * @param a (id)
 * @param b (id)
 * @return (id)
 */
static id arr(id a, id b) {
    id v[2] = {a, b};
    return MSG(id, CLS("NSArray"), "arrayWithObjects:count:", (const id*)v,
               (unsigned long)(b   ? 2
                               : a ? 1
                                   : 0));
}

/**
 * Return the window data behind a view, or NULL once it is detached.
 * @param view (id)
 * @return (PWin*)
 */
static PWin* pw_of(id view) {
    void* p = NULL;
    object_getInstanceVariable(view, "cb", &p);
    if (p && ((PWin*)p)->w)
        app_enter(((PWin*)p)->w->owner);
    return p;
}

/**
 * Return the window in front, or NULL when none is open.
 * @return (Win*)
 */
static Win* front(void) {
    app_enter(app_ahead());
    return app.wins.n ? app_front() : NULL;
}

/**
 * Release the surfaces of a layer.
 * @param b (LayerBuf*)
 * @return (void)
 */
static void buf_drop(LayerBuf* b) {
    for (int i = 0; i < NBUF; i++) {
        if (b->surf[i])
            MSG(void, b->surf[i], "release");
        b->surf[i] = NULL;
        canvas_sum_free(&b->shown[i]);
    }
    b->w = b->h = 0;
}

/**
 * Return the next surface the window server is not reading, of w by h pixels, or NULL.
 * @param b (LayerBuf*)
 * @param w (int)
 * @param h (int)
 * @return (id)
 */
static id buf_next(LayerBuf* b, int w, int h) {
    if (b->w != w || b->h != h) {
        buf_drop(b);
        b->w   = w;
        b->h   = h;
        b->cur = 0;
    }
    int pick = -1;
    for (int k = 1; k <= NBUF && pick < 0; k++) {
        int i = (b->cur + k) % NBUF;
        if (!b->surf[i] || (i != b->cur && !MSG(BOOL, b->surf[i], "isInUse")))
            pick = i;
    }
    if (pick < 0) {
        pick = (b->cur + 1) % NBUF;
        MSG(void, b->surf[pick], "release");
        b->surf[pick] = NULL;
    }
    if (!b->surf[pick]) {
        b->surf[pick]    = mac_surface(w, h);
        b->shown[pick].w = 0;
    }
    b->cur = pick;
    return b->surf[pick];
}

/**
 * Move a layer to r, given in window points with y down.
 * @param p (PWin*)
 * @param l (int)
 * @param r (Rect)
 * @return (void)
 */
static void place(PWin* p, int l, Rect r) {
    MSG(void, p->layer[l], "setFrame:", CGRectMake(r.x, p->w->h - r.y - r.h, r.w, r.h));
    if (p->face[l] != p->layer[l])
        MSG(void, p->face[l], "setFrame:", CGRectMake(0, 0, r.w, r.h));
}

/**
 * Set how much of a layer shows.
 * @param p (PWin*)
 * @param l (int)
 * @param a (f32)
 * @return (void)
 */
static void fade(PWin* p, int l, f32 a) {
    if (p->fade[l] == 1 - a)
        return;
    p->fade[l] = 1 - a;
    MSG(void, p->layer[l], "setOpacity:", a);
}

/**
 * Look at an IOSurface as one of ours.
 * @param s (id) locked
 * @param w (int)
 * @param h (int)
 * @return (Surface)
 */
static Surface pixels_of(id s, int w, int h) {
    return (Surface){.px     = MSG(void*, s, "baseAddress"),
                     .w      = w,
                     .h      = h,
                     .stride = (int)(MSG(long, s, "bytesPerRow") / 4)};
}

/**
 * Bring the next surface of a page up to date, with what the one on show has of it.
 * @param b (LayerBuf*)
 * @param page (Page*)
 * @param t (Surface*) the pixels of the next one
 * @param before (int) the one on show, or -1
 * @return (void)
 */
static void paint_page_layer(LayerBuf* b, Page* page, Surface* t, int before) {
    CanvasSum* shown = &b->shown[b->cur];
    id s             = before >= 0 && before != b->cur ? b->surf[before] : NULL;
    bool done        = false;
    if (s && MSG(int, s, "lockWithOptions:seed:", 1U, (unsigned*)NULL) == 0) {
        const Surface front = pixels_of(s, b->w, b->h);
        done                = page_paint_moved(page, t, shown, &front, &b->shown[before]);
        MSG(int, s, "unlockWithOptions:seed:", 1U, (unsigned*)NULL);
    }
    if (!done)
        page_paint_over(page, t, shown);
}

/**
 * Paint a layer into its next surface and show that.
 * @param p (PWin*)
 * @param l (LayerId)
 * @param r (Rect)
 * @return (void)
 */
static void paint_layer(PWin* p, LayerId l, Rect r) {
    Win* w        = p->w;
    const f32 dpr = layer_dpr(w, l);
    int pw = (int)lroundf(r.w * dpr), ph = (int)lroundf(r.h * dpr);
    if (pw <= 0 || ph <= 0 || pw > 16384 || ph > 16384)
        return;
    LayerBuf* b = &p->buf[l];
    if (chrome_opaque(l)) {
        const CanvasSum* now = layer_sum(w, l, pw, ph);
        const Tab* tab       = win_shown(w, l);
        if (layer_veiled(w, l, NULL))
            b->tab = 0;
        else if (tab && tab->page)
            b->tab = tab->id;
        if (now && b->surf[b->cur] && canvas_sum_eq(&b->shown[b->cur], now))
            return;
    }
    const int before = b->surf[b->cur] && b->w == pw && b->h == ph ? b->cur : -1;
    id s             = buf_next(b, pw, ph);
    if (!s || MSG(int, s, "lockWithOptions:seed:", 0U, (unsigned*)NULL) != 0) {
        b->shown[b->cur].w = 0;
        b->tab             = 0;
        w->dirty |= DIRTY(l);
        return;
    }
    Surface t = pixels_of(s, pw, ph);
    if (chrome_opaque(l) && win_shown(w, l)->page && !layer_veiled(w, l, NULL)) {
        app.in_page++;
        paint_page_layer(b, win_shown(w, l)->page, &t, before);
        app.in_page--;
    } else {
        layer_paint(w, l, r, &t, &b->shown[b->cur]);
        if (chrome_opaque(l) && win_shown(w, l)->away)
            b->tab = 0;
    }
    MSG(int, s, "unlockWithOptions:seed:", 0U, (unsigned*)NULL);
    MSG(void, p->face[l], "setContentsScale:", (f64)dpr / layer_shrunk(w, l));
    MSG(void, p->face[l], "setContents:", s);
}

/**
 * Show no videos and no moving parts with the page of a layer.
 * @param p (PWin*)
 * @param l (int)
 * @return (void)
 */
static void drop_extras(PWin* p, int l) {
    video_layers_show(&p->video[l], NULL, NULL, NULL, 0, 1);
    part_layers_show(&p->parts[l], NULL, 0, NULL, 0, 1);
}

/**
 * Bring the videos beneath a page and what moves on it up to date with what was painted of it.
 * @param p (PWin*)
 * @param l (LayerId)
 * @param t (Tab*) with a page
 * @return (void)
 */
static void show_extras(PWin* p, LayerId l, Tab* t) {
    int n              = 0;
    int moving         = 0;
    const bool veil    = reader_veil(t, NULL);
    const PageVideo* v = veil ? NULL : page_videos(t->page, &n);
    const PagePart* q  = veil ? NULL : page_parts(t->page, &moving);
    video_layers_show(&p->video[l], p->layer[l], p->face[l], v, n, p->w->dpr);
    part_layers_show(&p->parts[l], p->layer[l], MSG_RECT(p->face[l], "bounds").size.height, q,
                     moving, p->w->dpr);
    p->video_due &= ~DIRTY(l);
}

/**
 * Give every page layer the picture of its page when another one has it: the input has gone to
 * another page of the view, or their places have changed.
 * @param p (PWin*)
 * @return (void)
 */
static void sort_pages(PWin* p) {
    for (int l = L_PAGE6; l <= L_PAGE; l++) {
        const Tab* t = win_shown(p->w, (LayerId)l);
        for (int k = L_PAGE6; t && p->buf[l].tab != t->id && k <= L_PAGE; k++) {
            if (!p->buf[k].w || p->buf[k].tab != t->id)
                continue;
            LayerBuf other = p->buf[k];
            p->buf[k]      = p->buf[l];
            p->buf[l]      = other;
            int both[]     = {l, k};
            for (int i = 0; i < 2; i++) {
                LayerBuf* b = &p->buf[both[i]];
                MSG(void, p->face[both[i]], "setContents:", b->w ? b->surf[b->cur] : NULL);
                p->video_due |= DIRTY(both[i]);
            }
        }
    }
}

/**
 * Show the frame around the page of a view that has the input.
 * @param p (PWin*)
 * @return (void)
 */
static void place_frame(PWin* p) {
    Color c = {0};
    Rect r  = panes_frame(p->w, &c);
    MSG(void, p->frame, "setHidden:", (BOOL)rect_empty(r));
    if (rect_empty(r))
        return;
    CGColorRef color = CGColorCreateSRGB(c.r, c.g, c.b, c.a);
    MSG(void, p->frame, "setFrame:", CGRectMake(r.x, p->w->h - r.y - r.h, r.w, r.h));
    MSG(void, p->frame, "setCornerRadius:", (f64)FRAME_ROUND);
    MSG(void, p->frame, "setBorderWidth:", 2.0);
    MSG(void, p->frame, "setBorderColor:", color);
    CGColorRelease(color);
}

static void place_lights(PWin* p);

/**
 * Tell whether the picture of a page has to be made again.
 * @param p (PWin*)
 * @param l (int) its layer
 * @param t (Tab*) with a page
 * @param r (Rect*) the place of the layer; gets the size of the page, which can still be the one it
 *                  had before a divider was moved
 * @return (bool)
 */
static bool page_is_old(PWin* p, int l, Tab* t, Rect* r) {
    const LayerBuf* b = &p->buf[l];
    r->w              = (f32)t->pw;
    r->h              = (f32)t->ph;
    return tab_needs_paint(t) || b->tab != (reader_veil(t, NULL) ? 0 : t->id) ||
           b->w != (int)lroundf(r->w * t->pdpr) || b->h != (int)lroundf(r->h * t->pdpr);
}

/**
 * Bring the layer of a page and the videos beneath it up to date.
 * @param p (PWin*)
 * @param l (LayerId)
 * @param r (Rect)
 * @param t (Tab*) may be NULL
 * @param want (bool) it has to be painted, whatever the page says
 * @return (f64) how long the painting took, in ms
 */
static f64 render_page(PWin* p, LayerId l, Rect r, Tab* t, bool want) {
    MSG(void, p->layer[l], "setCornerRadius:", (f64)chrome_radius(p->w, l));
    if (t && t->away && (want || !p->buf[l].w || p->buf[l].tab)) {
        paint_layer(p, l, r);
        video_layers_show(&p->video[l], NULL, NULL, NULL, 0, 1);
    }
    if (!t || !t->page)
        return 0;
    if (app.in_page) {
        if (want)
            p->w->dirty |= DIRTY(l);
        return 0;
    }
    const f64 start = now_ms();
    want            = page_is_old(p, l, t, &r) || want || !p->buf[l].w;
    if (want)
        paint_layer(p, l, r);
    const f64 took = now_ms() - start;
    if (want || tab_video_news(t) || p->video_due & DIRTY(l))
        show_extras(p, l, t);
    if (want)
        page_painted(t->page);
    return took;
}

/**
 * Draw a frame of a window: update the model, then every layer that is dirty.
 * @param p (PWin*)
 * @return (void)
 */
static void render(PWin* p) {
    Win* w = p->w;
    if (!w || p->rendering || !win_tab(w))
        return;
    f64 t0 = frame_log.on ? now_ms() : 0, page_ms = 0;
    p->rendering = true;
    MSG(void, CLS("CATransaction"), "begin");
    MSG(void, CLS("CATransaction"), "setDisableActions:", (BOOL)YES);
    win_frame(w, now_ms());
    u32 dirty = w->dirty;
    w->dirty  = 0;
    sort_pages(p);
    place_frame(p);
    for (int l = 0; l < L__N; l++) {
        const LayerLook look = motion_look(w, (LayerId)l);
        Rect r               = look.r;
        bool show            = r.w > 0 && r.h > 0 && (!look.going || p->buf[l].w),
             is_page         = chrome_opaque((LayerId)l);
        Tab* t               = is_page ? win_shown(w, (LayerId)l) : NULL;
        MSG(void, p->layer[l], "setHidden:", (BOOL)!show);
        if (!show) {
            if (l != L_PAGE && p->buf[l].w) {
                buf_drop(&p->buf[l]);
                drop_extras(p, l);
            }
            continue;
        }
        if (l != L_PAGE || !(p->pinch > 0))
            place(p, l, r);
        fade(p, l, look.a);
        if (look.going)
            continue;
        const bool want = dirty & DIRTY(l);
        if (is_page)
            page_ms += render_page(p, (LayerId)l, r, t, want);
        else if (want || !p->buf[l].w)
            paint_layer(p, (LayerId)l, chrome_layer_rect(w, (LayerId)l));
    }
    place_lights(p);
    MSG(void, CLS("CATransaction"), "commit");
    p->rendering = false;
    app_painted(w);
    if (frame_log.on && frame_log.n < (int)ARRAY_LEN(frame_log.p)) {
        frame_log.p[frame_log.n].t      = t0;
        frame_log.p[frame_log.n].work   = now_ms() - t0;
        frame_log.p[frame_log.n++].page = page_ms;
    }
}

/**
 * Show a new window, with its first picture in it: an empty one is never seen.
 * @param p (PWin*)
 * @return (void)
 */
static void show_first(PWin* p) {
    if (!p->waits || !win_tab(p->w))
        return;
    render(p);
    p->waits = false;
    MSG(void, p->window, drive_file ? "orderFrontRegardless" : "makeKeyAndOrderFront:", (id)NULL);
}

/**
 * Put a page, the videos beneath it and what moves on it into one picture, to be freed.
 * @param p (const PWin*)
 * @param l (int)
 * @param face (const Surface*) the page
 * @return (Surface*) NULL: there are none
 */
static Surface* join_extras(const PWin* p, int l, const Surface* face) {
    Surface* out = p->video[l].v.n || p->parts[l].v.n ? surface_new(face->w, face->h) : NULL;
    if (!out)
        return NULL;
    Canvas* c      = canvas_new(out);
    const Rect all = {0, 0, (f32)face->w, (f32)face->h};
    video_layers_draw(&p->video[l], c, 0, 0);
    canvas_draw_image(c, face, all, all, false);
    part_layers_draw(&p->parts[l], c, 0, 0);
    canvas_free(c);
    return out;
}

/**
 * Lend out the page of a tab as it was painted last, if a layer still has it.
 * @param t (Tab*)
 * @param use (void (*)(Tab*, const Surface*))
 * @return (void)
 */
void plat_last_frame(Tab* t, void (*use)(Tab*, const Surface*)) {
    PWin* p = t->win ? t->win->plat : NULL;
    for (int l = 0; p && l < L__N; l++) {
        LayerBuf* b = &p->buf[l];
        id s        = b->w && b->tab == t->id && chrome_opaque((LayerId)l) ? b->surf[b->cur] : NULL;
        if (!s || MSG(int, s, "lockWithOptions:seed:", 1U, (unsigned*)NULL) != 0)
            continue;
        const Surface face = {.px     = MSG(void*, s, "baseAddress"),
                              .w      = b->w,
                              .h      = b->h,
                              .stride = (int)(MSG(long, s, "bytesPerRow") / 4)};
        Surface* both      = join_extras(p, l, &face);
        use(t, both ? both : &face);
        surface_free(both);
        MSG(int, s, "unlockWithOptions:seed:", 1U, (unsigned*)NULL);
        return;
    }
}

/**
 * Put our layers together in out, in device pixels, without what AppKit draws; false if none.
 * @param w (Win*)
 * @param out (Surface*)
 * @return (bool)
 */
bool plat_compose(Win* w, Surface* out) {
    PWin* p = w->plat;
    if (!p)
        return false;
    Canvas* c = canvas_new(out);
    layers_ground(w, c);
    for (int l = 0; l < L__N; l++) {
        LayerBuf* b = &p->buf[l];
        Rect r      = motion_look(w, (LayerId)l).r;
        id s        = b->w ? b->surf[b->cur] : NULL;
        if (!s || !(r.w > 0 && r.h > 0) || MSG(BOOL, p->layer[l], "isHidden"))
            continue;
        MSG(int, s, "lockWithOptions:seed:", 1U, (unsigned*)NULL);
        Surface t = {.px     = MSG(void*, s, "baseAddress"),
                     .w      = b->w,
                     .h      = b->h,
                     .stride = (int)(MSG(long, s, "bytesPerRow") / 4)};
        canvas_save(c);
        const Rect at = layer_cut(w, (LayerId)l, &t, c);
        if (p->video[l].v.n || p->parts[l].v.n)
            canvas_clip_rect(c, at);
        video_layers_draw(&p->video[l], c, at.x, at.y);
        layer_draw(w, (LayerId)l, &t, at, c);
        part_layers_draw(&p->parts[l], c, at.x, at.y);
        canvas_restore(c);
        MSG(int, s, "unlockWithOptions:seed:", 1U, (unsigned*)NULL);
    }
    canvas_free(c);
    return true;
}

/**
 * Start or pause the display link of a window.
 * @param p (PWin*)
 * @param on (bool)
 * @return (void)
 */
static void link_run(PWin* p, bool on) {
    on = on && !drive_frames();
    if (p->link && p->awake != on) {
        p->awake = on;
        MSG(void, p->link, "setPaused:", (BOOL)!on);
    }
}

/**
 * Tell the pages of a window how fast its screen is: as fast as it can, but no more than 120
 * pictures a second, and 60 while energy is saved.
 * @param p (const PWin*)
 * @return (void)
 */
static void beat(const PWin* p) {
    id screen       = MSG(id, p->window, "screen");
    const int asked = drive_frames();
    const long hz   = asked ? asked : screen ? MSG(long, screen, "maximumFramesPerSecond") : MAX_HZ;
    const long most = power_saving() ? 60 : MAX_HZ;
    for (int l = L_PAGE6; l <= L_PAGE; l++) {
        const Tab* t = win_shown(p->w, (LayerId)l);
        if (t && t->page)
            page_set_beat(t->page, p->ticked, 1000. / (f64)CLAMP(hz, 30, most));
    }
}

/**
 * Display link callback: draw a frame or go to sleep; link is NULL when we call it ourselves.
 * @param self (id)
 * @param c (SEL)
 * @param link (id)
 * @return (void)
 */
static void tick(id self, SEL c, id link) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    p->ticked = now_ms();
    beat(p);
    look_for_code(p);
    if (link) {
        p->silent = false;
        frame_log.linked++;
    }
    if (drive_file) {
        drive_frame();
        if (!pw_of(self))
            return;
    }
    const bool drives = drive_wants_frame();
    if (drives || win_has_news(p->w)) {
        const bool more = drives || p->w->dirty || !win_all_far(p->w);
        render(p);
        if (more || !pw_of(self) || win_has_news(p->w))
            plat_wake();
    } else if (!win_follows(p->w))
        link_run(p, false);
}

/**
 * Wait for events for up to 10 ms and handle them.
 * @return (void)
 */
void plat_turn(void) { CFRunLoopRunInMode(kCFRunLoopDefaultMode, .01, true); }

/**
 * Tell whether a key is a way to leave a page: Escape, or Command with W, Q, R, a period or a
 * bracket. Others, such as copying, are none: they must not cost a page its script so soon.
 * @param e (id) NSEvent of a key that went down
 * @return (bool)
 */
static bool leaves(id e) {
    enum { VK_ESC = 53 };

    if (MSG(unsigned short, e, "keyCode") == VK_ESC)
        return true;
    Str key = from_ns(MSG(id, e, "charactersIgnoringModifiers"));
    return MSG(unsigned long, e, "modifierFlags") & 1UL << 20 && key.n == 1 &&
           strchr("wqrWQR.[]", key.p[0]);
}

/**
 * Look, while a script keeps the main thread, whether the user has pressed a key or the mouse in
 * the meantime. The events stay in their queue, and in a mode of its own nothing else runs.
 * @return (int) WAITS_
 */
int plat_user_waits(void) {
    if (drive_asks())
        return drive_waits() ? WAITS_TO_LEAVE : WAITS_NOT;

    enum { LEFT_DOWN = 1, KEY_PRESSED = 10 };

    typedef id (*Next)(id, SEL, unsigned long, id, id, BOOL);
    void* pool = objc_autoreleasePoolPush();
    id e = ((Next)objc_msgSend)(ns_app,
                                sel_registerName("nextEventMatchingMask:untilDate:inMode:dequeue:"),
                                1UL << LEFT_DOWN | 1UL << KEY_PRESSED,
                                MSG(id, CLS("NSDate"), "distantPast"), ns("cbrowser.look"), NO);
    int waits = e ? WAITS : WAITS_NOT;
    if (e && MSG(unsigned long, e, "type") == KEY_PRESSED && leaves(e))
        waits = WAITS_TO_LEAVE;
    objc_autoreleasePoolPop(pool);
    return waits;
}

static VEC(id) held_events;

/**
 * Tell what a key means for the notice, or that it is meant for the browser.
 * @param e (id) NSEvent
 * @param leave (bool*) set when it is a command of the browser, which stops the page
 * @return (int) a StuckKey, or -1
 */
static int stuck_key_of(id e, bool* leave) {
    enum { VK_RETURN = 36, VK_TAB = 48, VK_SPACE = 49, VK_ESC = 53, VK_ENTER = 76, VK_LEFT = 123 };

    const int k = MSG(unsigned short, e, "keyCode");
    Str key     = from_ns(MSG(id, e, "charactersIgnoringModifiers"));
    if (MSG(unsigned long, e, "modifierFlags") & 1UL << 20) {
        if (key.n == 1 && key.p[0] == '.')
            return SK_STOP;
        *leave = key.n != 1 || !strchr("acsvxzACSVXZ", key.p[0]);
        return -1;
    }
    return k == VK_ESC                                        ? SK_STOP
           : k == VK_RETURN || k == VK_ENTER || k == VK_SPACE ? SK_PRESS
           : k == VK_TAB || k == VK_LEFT || k == VK_LEFT + 1  ? SK_NEXT
                                                              : -1;
}

/**
 * Handle an event while the notice is shown.
 * @param e (id) NSEvent
 * @param keep (bool*) set when it is to be handled later
 * @return (int) STUCK_
 */
static int stuck_event(id e, bool* keep) {
    enum { DOWN = 1, UP = 2, KEY = 10 };

    const unsigned long type = MSG(unsigned long, e, "type");
    if (type == KEY) {
        const int k = stuck_key_of(e, keep);
        if (k >= 0)
            return stuck_key(k);
        const bool leave = *keep;
        *keep            = true;
        return leave ? STUCK_STOP : STUCK_GO_ON;
    }
    id window = MSG(id, e, "window");
    PWin* p   = window ? pw_of(MSG(id, window, "contentView")) : NULL;
    if (!p) {
        *keep = type == DOWN || type == UP;
        return STUCK_GO_ON;
    }
    CGPoint q = MSG(CGPoint, e, "locationInWindow");
    return stuck_pointer(p->w,
                         type == DOWN ? 1
                         : type == UP ? -1
                                      : 0,
                         (f32)q.x, p->w->h - (f32)q.y, keep);
}

/**
 * Hand the keys and clicks that came to the notice about a stuck page. In a mode of its own the
 * run loop does nothing else meanwhile.
 * @param w (Win*)
 * @return (int) STUCK_
 */
int plat_stuck_turn(Win* w) {
    typedef id (*Next)(id, SEL, unsigned long, id, id, BOOL);
    if (!running)
        return STUCK_GO_ON;
    const unsigned long mask = 1UL << 1 | 1UL << 2 | 1UL << 5 | 1UL << 6 | 1UL << 10 | 1UL << 22;
    void* pool               = objc_autoreleasePoolPush();
    int say                  = STUCK_GO_ON;
    while (say == STUCK_GO_ON) {
        id e = ((Next)objc_msgSend)(
            ns_app, sel_registerName("nextEventMatchingMask:untilDate:inMode:dequeue:"), mask,
            MSG(id, CLS("NSDate"), "distantPast"), ns("cbrowser.look"), YES);
        if (!e)
            break;
        bool keep = false;
        say       = stuck_event(e, &keep);
        if (keep && held_events.n < 256)
            vec_push(&held_events, MSG(id, e, "retain"));
    }
    objc_autoreleasePoolPop(pool);
    return say;
}

/**
 * Give the events back that were not for the notice, in front of those that came since.
 * @return (void)
 */
void plat_stuck_end(void) {
    while (held_events.n) {
        id e = vec_last(&held_events);
        held_events.n--;
        MSG(void, ns_app, "postEvent:atStart:", e, (BOOL)YES);
        MSG(void, e, "release");
    }
}

/**
 * Paint one layer of a window now and show it, also in the middle of a frame.
 * @param w (Win*)
 * @param l (LayerId) none that shows a page
 * @return (void)
 */
void plat_paint_layer(Win* w, LayerId l) {
    PWin* p = w->plat;
    if (!p)
        return;
    if (p->rendering)
        MSG(void, CLS("CATransaction"), "commit");
    const LayerLook look = motion_look(w, l);
    const Rect r         = look.going ? (Rect){0} : look.r;
    MSG(void, CLS("CATransaction"), "begin");
    MSG(void, CLS("CATransaction"), "setDisableActions:", (BOOL)YES);
    MSG(void, p->layer[l], "setHidden:", (BOOL)rect_empty(r));
    if (rect_empty(r))
        buf_drop(&p->buf[l]);
    else {
        place(p, l, r);
        paint_layer(p, l, chrome_layer_rect(w, l));
    }
    MSG(void, CLS("CATransaction"), "commit");
    MSG(void, CLS("CATransaction"), "flush");
    if (p->rendering) {
        MSG(void, CLS("CATransaction"), "begin");
        MSG(void, CLS("CATransaction"), "setDisableActions:", (BOOL)YES);
    }
}

/**
 * Draw a frame of every window, for when no display does: tests on a sleeping screen.
 * @return (void)
 */
void plat_tick(void) {
    KEEP_APP;
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++) {
            PWin* p = a->wins.p[i]->plat;
            if (p)
                tick(p->view, NULL, NULL);
        }
    }
}

/**
 * Let the event pump run at a time of now_ms().
 * @param when (f64)
 * @return (void)
 */
static void schedule(f64 when) {
    f64 d = CLAMP((when - now_ms()) / 1000, .0005, 3600);
    due   = now_ms() + d * 1000;
    CFRunLoopTimerSetNextFireDate(pump_timer, CFAbsoluteTimeGetCurrent() + d);
}

/**
 * Ask for a frame, where one is wanted, and for a run of the event pump.
 * @return (void)
 */
void plat_wake(void) {
    if (!running)
        return;
    for (size_t i = 0; i < app.wins.n; i++) {
        PWin* p = app.wins.p[i]->plat;
        if (p && (win_wants_frame(p->w) || drive_wants_frame()))
            link_run(p, true);
    }
    if (!app.in_page)
        schedule(0);
}

/**
 * Paint what has changed in a window at once.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_flush(Win* w) {
    if (running && w->plat)
        render(w->plat);
}

/**
 * See to it that the windows of the App at work get their frames, also when display links are
 * silent.
 * @param next (f64) when the event pump runs again anyway
 * @return (f64) when it has to
 */
static f64 pace(f64 next) {
    for (size_t i = 0; i < app.wins.n; i++) {
        PWin* p = app.wins.p[i]->plat;
        if (p)
            show_first(p);
        if (!p || !(win_wants_frame(p->w) || drive_wants_frame()))
            continue;
        link_run(p, true);
        const int asked = drive_frames();
        if (!asked && !(MSG(unsigned long, p->window, "occlusionState") & 2))
            continue;
        if (now_ms() - p->ticked > (p->silent ? p->period - .3 : 100)) {
            p->silent = true;
            long hz =
                asked ? asked : MSG(long, MSG(id, p->window, "screen"), "maximumFramesPerSecond");
            p->period = 1000. / (f64)CLAMP(hz, 30, 240);
            tick(p->view, NULL, NULL);
        }
        next = MIN(next, p->ticked + (p->silent ? p->period : 100));
    }
    return next;
}

static VEC(CFFileDescriptorRef) net_watches;

/**
 * Listen to the networks again.
 * @return (void)
 */
static void listen_again(void) {
    for (size_t i = 0; i < net_watches.n; i++)
        if (CFFileDescriptorIsValid(net_watches.p[i]))
            CFFileDescriptorEnableCallBacks(net_watches.p[i], kCFFileDescriptorReadCallBack);
}

/**
 * Step the pages and set the next wake-up.
 * @return (void)
 */
static void pump(void) {
    if (pumping)
        return;
    pumping = true;
    frame_log.pumps++;
    void* pool = objc_autoreleasePoolPush();
    KEEP_APP;
    f64 next = apps_pump(8);
    schedule(next);
    EACH_APP(a) {
        app_enter(a);
        f64 look = INFINITY;
        for (size_t i = 0; i < a->wins.n; i++)
            if (a->wins.p[i]->plat)
                look = MIN(look, web_tree_watch(((PWin*)a->wins.p[i]->plat)->web));
        f64 t = pace(next);
        if (t < next)
            schedule(t);
        if (look < due)
            schedule(look);
    }
    objc_autoreleasePoolPop(pool);
    pumping = false;
    listen_again();
}

/**
 * Timer callback: run the event pump.
 * @param t (CFRunLoopTimerRef)
 * @param ud (void*)
 * @return (void)
 */
static void on_timer(CFRunLoopTimerRef t, void* ud) { pump(); }

/**
 * Descriptor callback: run the event pump when the network has something.
 * @param f (CFFileDescriptorRef)
 * @param k (CFOptionFlags)
 * @param ud (void*)
 * @return (void)
 */
static void on_net(CFFileDescriptorRef f, CFOptionFlags k, void* ud) {
    CFRetain(f);
    pump();
    listen_again();
    CFRelease(f);
}

/**
 * Have the event pump run when the network of a browser has something, or no longer.
 * @param watch (void**) where to keep what that takes
 * @param b (Browser*) NULL: no longer
 * @return (void)
 */
void plat_net_watch(void** watch, Browser* b) {
    if (!b && *watch) {
        for (size_t i = 0; i < net_watches.n; i++)
            if (net_watches.p[i] == *watch)
                vec_remove(&net_watches, i--);
        CFFileDescriptorInvalidate(*watch);
        CFRelease(*watch);
        *watch = NULL;
    }
    int fd = b && running && browser_net(b) ? net_fd(browser_net(b)) : -1;
    if (fd < 0 || !(*watch = CFFileDescriptorCreate(NULL, fd, false, on_net, NULL)))
        return;
    CFRunLoopSourceRef s = CFFileDescriptorCreateRunLoopSource(NULL, *watch, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), s, kCFRunLoopCommonModes);
    CFRelease(s);
    vec_push(&net_watches, *watch);
    CFFileDescriptorEnableCallBacks(*watch, kCFFileDescriptorReadCallBack);
}

/**
 * Tell whether the application's appearance is dark.
 * @return (bool)
 */
static bool system_dark(void) {
    id a = MSG(id, ns_app, "effectiveAppearance"),
       m = MSG(id, a, "bestMatchFromAppearancesWithNames:",
               arr(ns("NSAppearanceNameAqua"), ns("NSAppearanceNameDarkAqua")));
    return str_eq(from_ns(m), S("NSAppearanceNameDarkAqua"));
}

/**
 * Read the accent color and the accessibility settings of the system.
 * @return (void)
 */
static void read_accent(void) {
    id c = MSG(id, MSG(id, CLS("NSColor"), "controlAccentColor"),
               "colorUsingColorSpace:", MSG(id, CLS("NSColorSpace"), "sRGBColorSpace"));
    if (c)
        app.accent = (Color){(f32)MSG(f64, c, "redComponent"), (f32)MSG(f64, c, "greenComponent"),
                             (f32)MSG(f64, c, "blueComponent"), 1};
    id space           = MSG(id, CLS("NSWorkspace"), "sharedWorkspace");
    app.reduce_motion  = MSG(BOOL, space, "accessibilityDisplayShouldReduceMotion");
    app.more_contrast  = MSG(BOOL, space, "accessibilityDisplayShouldIncreaseContrast");
    app.no_color_only  = MSG(BOOL, space, "accessibilityDisplayShouldDifferentiateWithoutColor");
    app.voiceover      = MSG(BOOL, space, "isVoiceOverEnabled");
    app.all_keys       = MSG(BOOL, ns_app, "isFullKeyboardAccessEnabled");
    app.videos_beneath = true;
    app.part_host      = part_layers_host();
    jars_comfort(&app);
    habits_tell();
}

/**
 * Make a picture of the ground of a window that goes from one color to another, a pixel wide.
 * @param t (const Theme*)
 * @return (CGImageRef) or NULL
 */
static CGImageRef blend_image(const Theme* t) {
    enum { STEPS = 512 };

    CFMutableDataRef data = CFDataCreateMutable(NULL, STEPS * 4);
    CFDataSetLength(data, STEPS * 4);
    u8* px = CFDataGetMutableBytePtr(data);
    for (int i = 0; i < STEPS; i++) {
        Color c       = theme_ground(t, t->tall * ((f32)i + .5f) / STEPS);
        px[4 * i]     = (u8)lroundf(c.r * 255);
        px[4 * i + 1] = (u8)lroundf(c.g * 255);
        px[4 * i + 2] = (u8)lroundf(c.b * 255);
        px[4 * i + 3] = 255;
    }
    CGDataProviderRef from = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef srgb   = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef im = CGImageCreate(1, STEPS, 8, 32, 4, srgb, (CGBitmapInfo)kCGImageAlphaNoneSkipLast,
                                  from, NULL, true, kCGRenderingIntentDefault);
    CGColorSpaceRelease(srgb);
    CGDataProviderRelease(from);
    CFRelease(data);
    return im;
}

/**
 * Set the ground that shows around the pages, and for the instant before the first frame.
 * @param p (PWin*)
 * @return (void)
 */
static void paint_backdrop(PWin* p) {
    Theme t      = p->w ? chrome_theme(p->w) : ui_theme(app.dark, true, app.accent);
    CGColorRef c = CGColorCreateSRGB(t.bg.r, t.bg.g, t.bg.b, 1);
    MSG(void, p->root, "setBackgroundColor:", c);
    CGImageRef im = theme_blends(&t) ? blend_image(&t) : NULL;
    MSG(void, p->root, "setContents:", (id)im);
    CGImageRelease(im);
    CGColorRelease(c);
    MSG(void, p->window, "setBackgroundColor:",
        MSG(id, CLS("NSColor"), "colorWithSRGBRed:green:blue:alpha:", (f64)t.bg.r, (f64)t.bg.g,
            (f64)t.bg.b, (f64)1));
}

/**
 * Let what a window shows now fade into what it shows next.
 * @param p (PWin*)
 * @return (void)
 */
static void cross_fade(PWin* p) {
    if (!(MSG(unsigned long, p->window, "occlusionState") & 2))
        return;
    id fading = MSG(id, CLS("CATransition"), "animation");
    MSG(void, fading, "setDuration:", (f64)motion_ms[MOTION_SLIDE] / 1000);
    MSG(void, p->root, "addAnimation:forKey:", fading, ns("look"));
}

/**
 * Follow a change of dark mode, accent color or an accessibility setting.
 * @return (void)
 */
static void appearance_changed(void) {
    bool d = system_dark();
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        read_accent();
        const bool turns = d != app.dark;
        if (turns)
            app_set_dark(d);
        for (size_t i = 0; i < app.wins.n; i++) {
            PWin* p = app.wins.p[i]->plat;
            if (p && turns)
                cross_fade(p);
            if (p)
                paint_backdrop(p);
            win_dirty(app.wins.p[i], DIRTY_UI);
        }
    }
}

/**
 * Apply a THEME_ preference to the application.
 * @param pref (int)
 * @return (void)
 */
void plat_apply_theme(int pref) {
    if (!running) {
        if (pref != THEME_AUTO)
            app_set_dark(pref == THEME_DARK);
        return;
    }
    MSG(void, ns_app, "setAppearance:",
        pref == THEME_AUTO
            ? (id)NULL
            : MSG(id, CLS("NSAppearance"), "appearanceNamed:",
                  ns(pref == THEME_DARK ? "NSAppearanceNameDarkAqua" : "NSAppearanceNameAqua")));
    appearance_changed();
}

/**
 * Return the place of an event in window points, y down.
 * @param p (PWin*)
 * @param ev (id)
 * @return (CGPoint)
 */
static CGPoint ev_pt(PWin* p, id ev) {
    CGPoint q = MSG(CGPoint, ev, "locationInWindow");
    q.y       = p->w->h - q.y;
    return q;
}

/**
 * Return the modifier keys of an event.
 * @param ev (id)
 * @return (Mods)
 */
static Mods ev_mods(id ev) {
    unsigned long f = MSG(unsigned long, ev, "modifierFlags");
    return (Mods){
        .shift = f >> 17 & 1, .ctrl = f >> 18 & 1, .alt = f >> 19 & 1, .meta = f >> 20 & 1};
}

/**
 * Return the mouse position on the screen, y down.
 * @return (CGPoint)
 */
static CGPoint screen_pt(void) {
    CGPoint q = MSG(CGPoint, CLS("NSEvent"), "mouseLocation");
    id s      = MSG(id, MSG(id, CLS("NSScreen"), "screens"), "firstObject");
    if (s)
        q.y = MSG_RECT(s, "frame").size.height - q.y;
    return q;
}

/**
 * Return the DOM number of a mouse button; *ctrl_click tells a control-click, a right one.
 * @param ev (id)
 * @param ctrl_click (bool*)
 * @return (int)
 */
static int ev_button(id ev, bool* ctrl_click) {
    unsigned long type = MSG(unsigned long, ev, "type");
    long b             = type == 3 || type == 4 || type == 7 ? 1 : MSG(long, ev, "buttonNumber");
    Mods m             = ev_mods(ev);
    *ctrl_click        = b == 0 && m.ctrl;
    return *ctrl_click || b == 1 ? 2 : b == 2 ? 1 : (int)b;
}

static bool g_held;
static int down_as;
static f64 down_at;

/**
 * NSView: pass on a press of a mouse button.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void mouse_dn(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    bool cc;
    int b   = ev_button(ev, &cc);
    down_as = b;
    Mods m  = ev_mods(ev);
    if (cc)
        m.ctrl = false;
    CGPoint q = ev_pt(p, ev), s = screen_pt();
    pressed_at = down_at = MSG(f64, ev, "timestamp") * 1e3;
    win_mouse_down(p->w, (f32)q.x, (f32)q.y, b, (int)MSG(long, ev, "clickCount"), m, (f32)s.x,
                   (f32)s.y);
    pressed_at = 0;
    plat_wake();
}

/**
 * NSView: pass on the release of a mouse button, as the button that went down.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void mouse_up(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    bool cc;
    int b = ev_button(ev, &cc);
    if (MSG(long, ev, "buttonNumber") == 0)
        b = down_as;
    CGPoint q = ev_pt(p, ev), s = screen_pt();
    pressed_at = down_at;
    win_mouse_up(p->w, (f32)q.x, (f32)q.y, b, (int)MSG(long, ev, "clickCount"), ev_mods(ev),
                 (f32)s.x, (f32)s.y);
    pressed_at = 0;
    plat_wake();
}

/**
 * NSView: pass on a movement of the mouse, dragging included.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void mouse_mv(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    CGPoint q = ev_pt(p, ev), s = screen_pt();
    if (dragout_lender())
        return;
    if (g_held)
        q = (CGPoint){mirror_x(p->w, p->w->mx) + MSG(f64, ev, "deltaX"),
                      p->w->my + MSG(f64, ev, "deltaY")};
    win_mouse_move(p->w, (f32)q.x, (f32)q.y, ev_mods(ev), (f32)s.x, (f32)s.y);
    if (running && !drive_file)
        dragout_start(p->w, self, ev, (f32)q.x, (f32)q.y);
    plat_wake();
}

/**
 * NSView: note that the mouse has left the window.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void mouse_out(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (p && p->w)
        win_mouse_leave(p->w);
}

/**
 * NSView: set our cursor again after AppKit has reset it.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void cursor_update(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    int k        = p->w->cursor;
    p->w->cursor = -1;
    plat_cursor(p->w, MAX(k, 0));
}

/**
 * NSView: pass on scrolling; a notch of a wheel counts as 40 points.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void scroll_wheel(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    f64 dx = MSG(f64, ev, "scrollingDeltaX"), dy = MSG(f64, ev, "scrollingDeltaY");
    Mods m = ev_mods(ev);
    if (!MSG(BOOL, ev, "hasPreciseScrollingDeltas")) {
        dx *= 40;
        dy *= 40;
        if (m.shift && dx == 0) {
            dx = dy;
            dy = 0;
        }
    }
    unsigned long touch = MSG(unsigned long, ev, "phase");
    WheelPhase phase    = MSG(unsigned long, ev, "momentumPhase") ? WHEEL_COAST
                          : touch & 0x18UL                        ? WHEEL_END
                          : touch & 1UL                           ? WHEEL_BEGIN
                          : touch                                 ? WHEEL_MOVE
                                                                  : WHEEL_LOOSE;
    if (dx == 0 && dy == 0 && phase != WHEEL_END && phase != WHEEL_BEGIN)
        return;
    CGPoint q = ev_pt(p, ev);
    win_fingers(p->w, (f32)q.x, (f32)q.y, (f32)-dx, (f32)-dy, m, phase);
    plat_wake();
}
typedef struct CGAffineTransform AT;

/**
 * Scale the picture of the page by the pinch so far, about where it began.
 * @param p (PWin*)
 * @return (void)
 */
static void pinch_show(PWin* p) {
    Rect r = mirror_rect(p->w, p->w->g.page);
    f64 s = p->pinch, mx = p->pinch_at.x - (r.x + r.w / 2), my = -(p->pinch_at.y - (r.y + r.h / 2));
    MSG(void, CLS("CATransaction"), "begin");
    MSG(void, CLS("CATransaction"), "setDisableActions:", (BOOL)YES);
    MSG(void, p->layer[L_PAGE],
        "setAffineTransform:", ((AT){s, 0, 0, s, (1 - s) * mx, (1 - s) * my}));
    MSG(void, CLS("CATransaction"), "commit");
}

/**
 * Give the input to the page of the view that the pointer is on: a gesture is about that one.
 * @param p (PWin*)
 * @param at (CGPoint)
 * @return (void)
 */
static void enter_pane(PWin* p, CGPoint at) {
    HitId h = chrome_hit(p->w, mirror_x(p->w, (f32)at.x), (f32)at.y);
    if (h.kind == H_PAGE2)
        win_press(p->w, h);
}

/**
 * NSView: scale the picture while pinching and set the zoom once at the end.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void magnify(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    unsigned long ph = MSG(unsigned long, ev, "phase");
    if (ph & 1) {
        p->pinch_at = ev_pt(p, ev);
        enter_pane(p, p->pinch_at);
        render(p);
        p->pinch = 1;
    }
    if (!(p->pinch > 0))
        return;
    p->pinch = CLAMP(p->pinch * (1 + MSG(f64, ev, "magnification")), .2, 6);
    if (ph & (8 | 16)) {
        f64 s    = p->pinch;
        p->pinch = 1;
        pinch_show(p);
        p->pinch = 0;
        if (!(ph & 16) && fabs(s - 1) > .03)
            win_zoom_by(p->w, (f32)s);
        p->w->dirty |= DIRTY(L_PAGE);
        render(p);
    } else
        pinch_show(p);
}

/**
 * NSView: go back or forward for a three-finger swipe.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void swipe(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    f64 dx = MSG(f64, ev, "deltaX");
    enter_pane(p, ev_pt(p, ev));
    if (dx != 0)
        win_command(p->w, dx > 0 ? CMD_BACK : CMD_FORWARD);
}

/**
 * Translate a key event; without chars, as for modifier keys, its characters are not asked for.
 * @param ev (id)
 * @param chars (bool)
 * @return (KeyIn) which borrows autoreleased text
 */
static KeyIn key_in(id ev, bool chars) {
    KeyIn k = {.vk = MSG(unsigned short, ev, "keyCode") & 127, .m = ev_mods(ev)};
    if (chars) {
        k.text   = from_ns(MSG(id, ev, "characters"));
        k.plain  = from_ns(MSG(id, ev, "charactersIgnoringModifiers"));
        k.repeat = MSG(BOOL, ev, "isARepeat");
    }
    return k;
}

/**
 * Show the menu of the control with the keyboard for Shift-F10 and the menu key; false when ev is
 * none of these, or for the page.
 * @param w (Win*)
 * @param vk (int)
 * @param m (Mods)
 * @return (bool)
 */
static bool focus_key(Win* w, int vk, Mods m) {
    return ((vk == 109 && m.shift) || vk == 110) && access_menu(w);
}

/**
 * Return what a US keyboard types with a key, in the menus' code for keys without a character.
 * @param vk (int)
 * @return (u32) 0 for nothing
 */
static u32 key_at(int vk) {
    static const struct {
        u8 vk;
        u32 key;
    } others[] = {{27, '-'},          {24, '='},
                  {33, '['},          {30, ']'},
                  {42, '\\'},         {41, ';'},
                  {39, '\''},         {43, ','},
                  {47, '.'},          {44, '/'},
                  {50, '`'},          {48, KEY_TAB},
                  {49, KEY_SPACE},    {36, KEY_RETURN},
                  {76, KEY_RETURN},   {51, KEY_BACK},
                  {53, KEY_ESC},      {117, KEY_DELETE},
                  {115, KEY_HOME},    {119, KEY_END},
                  {116, KEY_PAGE_UP}, {121, KEY_PAGE_DOWN},
                  {123, KEY_LEFT},    {124, KEY_RIGHT},
                  {125, KEY_DOWN},    {126, KEY_UP}};

    const char* code = keys_info(&(KeyIn){.vk = vk}).code.p;
    if (str_starts(str_c(code), S("Key")))
        return (u32)ch_lower(code[3]);
    if (str_starts(str_c(code), S("Digit")))
        return (u32)code[5];
    if (code[0] == 'F' && ch_digit(code[1]))
        return KEY_F1 + (u32)atoi(code + 1) - 1;
    for (size_t i = 0; i < ARRAY_LEN(others); i++)
        if (others[i].vk == vk)
            return others[i].key;
    return 0;
}

/**
 * Return what a key types in the present layout with some modifiers.
 * @param ev (id)
 * @param mods (unsigned long) NSEvent modifier flags
 * @return (u32) 0 for nothing
 */
static u32 key_char(id ev, unsigned long mods) {
    u32 place = key_at(MSG(unsigned short, ev, "keyCode"));
    if (place && (place <= ' ' || (place >= KEY_UP && place <= KEY_FUNCTION_LAST)))
        return place;
    Str s = from_ns(MSG(id, ev, "charactersByApplyingModifiers:", mods));
    if (!s.n)
        s = from_ns(MSG(id, ev, "charactersIgnoringModifiers"));
    const char* p = s.p;
    return s.n ? utf8_next(&p, s.p + s.n) : 0;
}

/**
 * Describe a key press for the table of shortcuts.
 * @param ev (id)
 * @return (KeyPress)
 */
static KeyPress key_press(id ev) {
    Mods m           = ev_mods(ev);
    unsigned long cm = m.meta ? 1UL << 20 : 0;
    return (KeyPress){
        .mods = (u8)(m.ctrl * KEY_CTRL | m.shift * KEY_SHIFT | m.alt * KEY_ALT | m.meta * KEY_META),
        .plain   = key_char(ev, cm),
        .shifted = key_char(ev, cm | 1UL << 17),
        .place   = key_at(MSG(unsigned short, ev, "keyCode"))};
}

/**
 * Run the command that has the keys of an event, after the page has seen them.
 * @param self (id) the view, which has a window
 * @param ev (id)
 * @return (bool) false when there is none, or it cannot run now
 */
static bool shortcut(id self, id ev) {
    PWin* p   = pw_of(self);
    Mods m    = ev_mods(ev);
    u32 place = key_at(MSG(unsigned short, ev, "keyCode"));
    if (!m.meta && !m.ctrl && !(place >= KEY_F1 && place <= KEY_F20))
        return false;
    KeyPress k = key_press(ev);
    int cmd    = keys_command(&k);
    bool ck;
    if (!cmd || p->marked || !win_command_enabled(p->w, cmd, &ck))
        return false;
    if (cmd == CMD_QUIT && p->w->quick && show_windows && !MSG(BOOL, ns_app, "isActive"))
        cmd = CMD_CLOSE_TAB;
    if (!(k.mods & KEY_META))
        keys_keep(MSG(unsigned short, ev, "keyCode"));
    if (MSG(BOOL, ev, "isARepeat") && !keys_repeat(cmd))
        return true;
    if (k.mods & KEY_META) {
        KeyIn in     = key_in(ev, true);
        KeyInfo info = keys_info(&in);
        bool runs;
        win_shortcut(p->w, &info, cmd, &runs);
        if (!runs) {
            plat_wake();
            return true;
        }
    }
    if (pw_of(self) && p->w)
        win_command(p->w, cmd);
    plat_wake();
    return true;
}

/**
 * Act on Ctrl-Tab, the shortcuts of commands, and keys that open menus; false when ev is none.
 * @param self (id) the view, which has a window
 * @param ev (id)
 * @return (bool)
 */
static bool tab_key(id self, id ev) {
    PWin* p  = pw_of(self);
    Mods m   = ev_mods(ev);
    KeyIn in = key_in(ev, true);
    int vk   = in.vk;
    if (!m.ctrl)
        switch_end(p->w, true);
    if (!pw_of(self))
        return true;
    keys_keep(m.ctrl && (vk == 48 || p->w->sw.on) ? vk : -1);
    if (keys_listening(p->w)) {
        KeyPress heard = key_press(ev);
        plat_wake();
        if (!keys_hear(&heard))
            return false;
        keys_keep(vk);
        return true;
    }
    if (!p->w->sw.on && focus_key(p->w, vk, m)) {
        if (pw_of(self))
            keys_keep(vk);
        return true;
    }
    if (vk == 48 && m.ctrl && !m.meta && !m.alt) {
        switch_step(p->w, m.shift ? -1 : 1, MSG(BOOL, ev, "isARepeat"));
        return true;
    }
    const KeyInfo info = keys_info(&in);
    if (palette_key(p->w, &info)) {
        keys_keep(vk);
        return true;
    }
    return switch_key(p->w, info.key) || shortcut(self, ev);
}

/**
 * NSView: give a key to the page, then to the text input system.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void key_down(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    KeyIn in = key_in(ev, true);
    if (tab_key(self, ev))
        return;
    if (!(p->last_equiv == ev && p->last_equiv_t == MSG(f64, ev, "timestamp"))) {
        KeyInfo k   = keys_info(&in);
        k.composing = p->marked;
        if (p->marked)
            k.keycode = 229;
        pressed_at       = MSG(f64, ev, "timestamp") * 1e3;
        const bool taken = win_key(p->w, &k, true);
        pressed_at       = 0;
        if (taken) {
            plat_wake();
            return;
        }
    }
    if (pw_of(self) && p->w)
        MSG(void, self, "interpretKeyEvents:", arr(ev, NULL));
    plat_wake();
}

/**
 * NSView: pass on the release of a key.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void key_up(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    KeyIn in  = key_in(ev, true);
    KeyInfo k = keys_info(&in);
    if (!keys_kept(in.vk))
        win_key(p->w, &k, false);
    if (!pw_of(self))
        return;
    if (in.vk == 48 && p->web) {
        web_tree_stale(p->web);
        plat_ax_changed(p->w);
    }
    plat_wake();
}

/**
 * NSView: pass on a modifier key as a key going down or up.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (void)
 */
static void flags_changed(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    int vk          = MSG(unsigned short, ev, "keyCode");
    unsigned long f = MSG(unsigned long, ev, "modifierFlags");
    KeyIn in        = key_in(ev, false);
    KeyInfo k       = keys_info(&in);
    if (!k.key.n)
        return;
    int bit = vk == 57               ? 16
              : vk == 56 || vk == 60 ? 17
              : vk == 59 || vk == 62 ? 18
              : vk == 58 || vk == 61 ? 19
              : vk == 54 || vk == 55 ? 20
                                     : -1;
    if (bit < 0)
        return;
    win_key(p->w, &k, f >> bit & 1);
    if (pw_of(self) && !(f >> 18 & 1))
        switch_end(p->w, true);
    plat_wake();
}

/**
 * NSView: show the page a shortcut before the menu acts on it.
 * @param self (id)
 * @param c (SEL)
 * @param ev (id)
 * @return (BOOL)
 */
static BOOL key_equiv(id self, SEL c, id ev) {
    PWin* p = pw_of(self);
    if (!p || !p->w || MSG(id, p->window, "firstResponder") != self)
        return NO;
    if (MSG(unsigned long, ev, "type") != 10)
        return NO;
    KeyIn in = key_in(ev, true);
    if (tab_key(self, ev))
        return YES;
    if (ev_mods(ev).meta && !(p->last_equiv == ev)) {
        KeyInfo k       = keys_info(&in);
        p->last_equiv   = ev;
        p->last_equiv_t = MSG(f64, ev, "timestamp");
        win_key(p->w, &k, true);
    }
    p = pw_of(self);
    return p && p->w && p->w->quick && show_windows && !MSG(BOOL, ns_app, "isActive") &&
           quick_shortcut(p->w, ev);
}

/**
 * NSTextInputClient: insert text, in place of `rep` in a field of ours.
 * @param self (id)
 * @param c (SEL)
 * @param s (id)
 * @param rep (NSRange_)
 * @return (void)
 */
static void insert_text(id self, SEL c, id s, NSRange_ rep) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    p->marked    = false;
    TextField* f = win_field(p->w);
    if (f && rep.location != NOT_FOUND && f->mark_a == f->mark_b) {
        Str t = buf_str(&f->text);
        field_select(f, off8_from16(t, rep.location), off8_from16(t, rep.location + rep.length));
    }
    Str t = from_ns(plain(s));
    if (t.n == 1 && (u8)t.p[0] < 32 && t.p[0] != '\n' && t.p[0] != '\t')
        return;
    win_insert_text(p->w, t);
    plat_wake();
}

/**
 * NSTextInputClient: set the marked text of an input method.
 * @param self (id)
 * @param c (SEL)
 * @param s (id)
 * @param sel (NSRange_)
 * @param rep (NSRange_)
 * @return (void)
 */
static void set_marked(id self, SEL c, id s, NSRange_ sel, NSRange_ rep) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    Str t     = from_ns(plain(s));
    p->marked = t.n > 0;
    if (sel.location == NOT_FOUND)
        sel = (NSRange_){0, 0};
    p->marked_sel = sel;
    win_mark_text(p->w, t, off8_from16(t, sel.location), off8_from16(t, sel.location + sel.length));
    plat_wake();
}

/**
 * NSTextInputClient: keep the marked text as it is.
 * @param self (id)
 * @param c (SEL)
 * @return (void)
 */
static void unmark(id self, SEL c) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    p->marked    = false;
    TextField* f = win_field(p->w);
    if (f)
        field_unmark(f);
}

/**
 * NSTextInputClient: tell whether there is marked text.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL has_marked(id self, SEL c) {
    PWin* p = pw_of(self);
    return p && p->marked;
}

/**
 * NSTextInputClient: return the marked text in UTF-16 units; a stand-in for page text.
 * @param self (id)
 * @param c (SEL)
 * @return (NSRange_)
 */
static NSRange_ marked_range(id self, SEL c) {
    PWin* p = pw_of(self);
    if (!p || !p->w || !p->marked)
        return (NSRange_){NOT_FOUND, 0};
    TextField* f = win_field(p->w);
    if (!f)
        return (NSRange_){0, 1};
    Str t           = buf_str(&f->text);
    unsigned long a = utf8_to_utf16_len(str_sub(t, 0, f->mark_a));
    return (NSRange_){a, utf8_to_utf16_len(str_sub(t, f->mark_a, f->mark_b))};
}

/**
 * NSTextInputClient: return the selection in UTF-16 units; a stand-in for page text.
 * @param self (id)
 * @param c (SEL)
 * @return (NSRange_)
 */
static NSRange_ selected_range(id self, SEL c) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return (NSRange_){NOT_FOUND, 0};
    TextField* f = win_field(p->w);
    if (!f)
        return p->marked ? p->marked_sel : (NSRange_){0, 0};
    Str t = buf_str(&f->text);
    u32 a = MIN(f->caret, f->anchor), b = MAX(f->caret, f->anchor);
    return (NSRange_){utf8_to_utf16_len(str_sub(t, 0, a)), utf8_to_utf16_len(str_sub(t, a, b))};
}

/**
 * NSTextInputClient: return no attributes, as marked text is drawn our own way.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id valid_attrs(id self, SEL c) { return MSG(id, CLS("NSArray"), "array"); }

/**
 * NSTextInputClient: return a part of the text of our own field, or NULL.
 * @param self (id)
 * @param c (SEL)
 * @param r (NSRange_)
 * @param actual (NSRange_*)
 * @return (id)
 */
static id attr_substring(id self, SEL c, NSRange_ r, NSRange_* actual) {
    PWin* p      = pw_of(self);
    TextField* f = p && p->w ? win_field(p->w) : NULL;
    if (!f)
        return NULL;
    Str t = buf_str(&f->text),
        s = str_sub(t, off8_from16(t, r.location), off8_from16(t, r.location + r.length));
    if (!s.n)
        return NULL;
    if (actual)
        *actual = (NSRange_){r.location, utf8_to_utf16_len(s)};
    return MSG(id, MSG(id, MSG(id, CLS("NSAttributedString"), "alloc"), "initWithString:", nsn(s)),
               "autorelease");
}

/**
 * NSTextInputClient: return NOT_FOUND, as places are not looked up.
 * @param self (id)
 * @param c (SEL)
 * @param pt (CGPoint)
 * @return (unsigned long)
 */
static unsigned long char_index(id self, SEL c, CGPoint pt) { return NOT_FOUND; }

/**
 * Turn a rect of a window into one on the screen, as AppKit counts there.
 * @param p (const PWin*)
 * @param r (Rect)
 * @return (CGRect)
 */
static CGRect on_screen(const PWin* p, Rect r) {
    return MSG_RECT(p->window,
                    "convertRectToScreen:", CGRectMake(r.x, p->w->h - r.y - r.h, r.w, r.h));
}

/**
 * NSTextInputClient: return where the selection is on the screen: at the caret.
 * @param self (id)
 * @param c (SEL)
 * @return (CGRect)
 */
static CGRect selected_rect(id self, SEL c) {
    const PWin* p = pw_of(self);
    return p && p->w ? on_screen(p, win_caret_rect(p->w)) : CGRectZero;
}

/**
 * NSTextInputClient: return the part of the screen that shows what is written in.
 * @param self (id)
 * @param c (SEL)
 * @return (CGRect)
 */
static CGRect writing_rect(id self, SEL c) {
    const PWin* p = pw_of(self);
    if (!p || !p->w)
        return CGRectZero;
    return on_screen(p, win_field(p->w) ? (Rect){0, 0, p->w->w, p->w->h}
                                        : mirror_rect(p->w, p->w->g.page));
}

/**
 * NSTextInputClient: return the caret on the screen, where input methods open their window.
 * @param self (id)
 * @param c (SEL)
 * @param r (NSRange_)
 * @param actual (NSRange_*)
 * @return (CGRect)
 */
static CGRect first_rect(id self, SEL c, NSRange_ r, NSRange_* actual) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return CGRectZero;
    if (actual)
        *actual = r;
    return selected_rect(self, c);
}

/**
 * NSTextInputClient: run an editing command by its selector.
 * @param self (id)
 * @param c (SEL)
 * @param cmd (SEL)
 * @return (void)
 */
static void do_command(id self, SEL c, SEL cmd) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return;
    const char* n = sel_getName(cmd);
    size_t k      = strlen(n);
    if (!strcmp(n, "noop:"))
        return;
    char* z = str_dupz(str_n(n, k && n[k - 1] == ':' ? k - 1 : k));
    win_edit(p->w, z);
    free(z);
    plat_wake();
}

/**
 * Tell whether the user writes in a field of a page that takes a one-time code.
 * @param p (const PWin*)
 * @return (bool)
 */
static bool writes_code(const PWin* p) {
    const Tab* t =
        p && p->w && !win_field(p->w) && p->w->focus == FOCUS_PAGE ? win_tab(p->w) : NULL;
    return t && t->page && !app.in_page && !t->reader && !t->print && page_writes_code(t->page);
}

/**
 * NSTextContent: say that a one-time code is wanted, so that macOS offers it.
 * @param self (id)
 * @param c (SEL)
 * @return (id) NULL: nothing of the kind
 */
static id content_type(id self, SEL c) {
    return writes_code(pw_of(self)) ? NSTextContentTypeOneTimeCode : NULL;
}

/**
 * NSTextContent: do nothing, as the page alone says what a field is for.
 * @param self (id)
 * @param c (SEL)
 * @param type (id)
 * @return (void)
 */
static void keep_content_type(id self, SEL c, id type) {}

/**
 * Have macOS look again at what the text input is about when a field for a code gets the focus.
 * @param p (PWin*)
 * @return (void)
 */
static void look_for_code(PWin* p) {
    const bool now = writes_code(p);
    if (now == p->wants_code)
        return;
    p->wants_code = now;
    id input      = MSG(id, p->view, "inputContext");
    if (input && MSG(BOOL, input,
                     "respondsToSelector:", sel_registerName("textInputClientDidUpdateSelection")))
        MSG(void, input, "textInputClientDidUpdateSelection");
}

/**
 * NSView: run an Edit menu action, whose selector is the command.
 * @param self (id)
 * @param c (SEL)
 * @param sender (id)
 * @return (void)
 */
static void edit_action(id self, SEL c, id sender) { do_command(self, c, c); }

/**
 * Drop the marked text of the input method, as when the focus moves.
 * @param w (Win*)
 * @return (void)
 */
void plat_ime_reset(Win* w) {
    PWin* p = running ? w->plat : NULL;
    if (!p || !p->marked)
        return;
    p->marked = false;
    MSG(void, MSG(id, p->view, "inputContext"), "discardMarkedText");
}

static struct {
    VEC(Str) paths;
    char* text;
} drag;

/**
 * Free what is kept of the current drag.
 * @return (void)
 */
static void drag_forget(void) {
    for (size_t i = 0; i < drag.paths.n; i++)
        free((char*)drag.paths.p[i].p);
    drag.paths.n = 0;
    free(drag.text);
    drag.text = NULL;
}

/**
 * NSDraggingDestination: read a drag as it enters and tell whether it may drop here.
 * @param self (id)
 * @param c (SEL)
 * @param info (id)
 * @return (unsigned long)
 */
static unsigned long drag_over(id self, SEL c, id info) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return 0;
    CGPoint q = MSG(CGPoint, info, "draggingLocation");
    q.y       = p->w->h - q.y;
    if (dragout_lender())
        return dragout_over(p->w, (f32)q.x, (f32)q.y);
    if (!strcmp(sel_getName(c), "draggingEntered:")) {
        drag_forget();
        id pb    = MSG(id, info, "draggingPasteboard"),
           files = MSG(id, pb, "propertyListForType:", ns("NSFilenamesPboardType"));
        if (files)
            for (unsigned long i = 0, n = MIN(MSG(unsigned long, files, "count"), 1000UL); i < n;
                 i++) {
                Str s = from_ns(MSG(id, files, "objectAtIndex:", i));
                if (s.n)
                    vec_push(&drag.paths, str_n(str_dupz(s), s.n));
            }
        id text = drag.paths.n ? NULL : MSG(id, pb, "stringForType:", ns("public.url"));
        if (!drag.paths.n && !text)
            text = MSG(id, pb, "stringForType:", ns("public.utf8-plain-text"));
        drag.text = str_dupz(str_sub(from_ns(text), 0, 8192));
    }
    bool ok = win_drag_over(p->w, (f32)q.x, (f32)q.y, drag.paths.p, (int)drag.paths.n,
                            str_c(drag.text), false);
    plat_wake();
    return ok;
}

/**
 * NSDraggingDestination: tell the window that the drag has left.
 * @param self (id)
 * @param c (SEL)
 * @param info (id)
 * @return (void)
 */
static void drag_exit(id self, SEL c, id info) {
    PWin* p = pw_of(self);
    if (p && p->w && !dragout_lender())
        win_drag_over(p->w, 0, 0, NULL, 0, S(""), true);
    drag_forget();
}

/**
 * NSDraggingDestination: drop files or text; NO when there was nothing to drop.
 * @param self (id)
 * @param c (SEL)
 * @param info (id)
 * @return (BOOL)
 */
static BOOL drag_perform(id self, SEL c, id info) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return NO;
    CGPoint q = MSG(CGPoint, info, "draggingLocation");
    q.y       = p->w->h - q.y;
    if (dragout_lender())
        return dragout_land(p->w, (f32)q.x, (f32)q.y);
    bool any = drag.paths.n || (drag.text && *drag.text);
    if (any)
        win_drop(p->w, (f32)q.x, (f32)q.y, drag.paths.p, (int)drag.paths.n, str_c(drag.text));
    drag_forget();
    plat_wake();
    return any;
}

/**
 * Method that answers YES.
 * @param s (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL yes(id s, SEL c) { return YES; }

/**
 * Method that answers NO.
 * @param s (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL no(id s, SEL c) { return NO; }

static void ax_drop(PWin* p);

/**
 * NSView: let the first click act only in scripted runs; else it just activates the window.
 * @param s (id)
 * @param c (SEL)
 * @param a (id)
 * @return (BOOL)
 */
static BOOL first_mouse(id s, SEL c, id a) { return drive_file != NULL; }

/**
 * Method with one argument that answers YES.
 * @param s (id)
 * @param c (SEL)
 * @param a (id)
 * @return (BOOL)
 */
static BOOL yes1(id s, SEL c, id a) { return YES; }

/**
 * Method that does nothing.
 * @param s (id)
 * @param c (SEL)
 * @return (void)
 */
static void nop(id s, SEL c) {}

/**
 * Tell whether a window is in full screen, by its style mask.
 * @param p (PWin*)
 * @return (bool)
 */
static bool in_fullscreen(PWin* p) { return MSG(unsigned long, p->window, "styleMask") >> 14 & 1; }

/**
 * Centre the traffic lights on our tab strip; AppKit moves them back at every layout.
 * @param p (PWin*)
 * @return (void)
 */
static void place_lights(PWin* p) {
    id b[3];
    for (long i = 0; i < 3; i++) {
        b[i] = MSG(id, p->window, "standardWindowButton:", i);
        if (!b[i])
            return;
        bool away = p->w && !p->full && !fullpage_lights(p->w);
        MSG(void, b[i], "setHidden:", (BOOL)away);
    }
    if (p->full)
        return;
    id bar = MSG(id, b[0], "superview"), box = bar ? MSG(id, bar, "superview") : NULL;
    if (!box)
        return;
    f64 strip = p->w ? p->w->g.strip_h : 40, H = MSG_RECT(p->window, "frame").size.height;
    CGRect r = MSG_RECT(box, "frame"), f0 = MSG_RECT(b[0], "frame"), f1 = MSG_RECT(b[1], "frame");
    if (r.size.height != strip || r.origin.y != H - strip) {
        r.size.height = strip;
        r.origin.y    = H - strip;
        MSG(void, box, "setFrame:", r);
    }
    const f64 wide = MSG_RECT(p->window, "frame").size.width;
    const f64 lead = mirrored() ? wide - 14 - f0.size.width : 14;
    if (fabs(f0.origin.y - (strip - f0.size.height) / 2) < .5 && fabs(f0.origin.x - lead) < .5 &&
        r.size.height == strip && r.origin.y == H - strip)
        return;
    CGRect br = MSG_RECT(bar, "frame");
    if (br.size.height != strip) {
        br.size.height = strip;
        br.origin.y    = 0;
        MSG(void, bar, "setFrame:", br);
    }
    f64 step = f1.origin.x - f0.origin.x;
    if (!(step > 12 && step < 40))
        step = 20;
    for (int i = 0; i < 3; i++)
        MSG(void, b[i], "setFrameOrigin:",
            CGPointMake(lead + (mirrored() ? -i : i) * step, (strip - f0.size.height) / 2));
}

/**
 * Pass the size and scale of the view on to the window model and draw a frame.
 * @param p (PWin*)
 * @return (void)
 */
static void sync_size(PWin* p) {
    if (!p || !p->w || !p->window)
        return;
    CGSize s = MSG_RECT(p->view, "bounds").size;
    f64 k    = MSG(f64, p->window, "backingScaleFactor");
    if (s.width < 1 || s.height < 1)
        return;
    MSG(void, CLS("CATransaction"), "begin");
    MSG(void, CLS("CATransaction"), "setDisableActions:", (BOOL)YES);
    if (p->w->w != (f32)s.width || p->w->h != (f32)s.height || p->w->dpr != (f32)k)
        win_resize(p->w, (f32)s.width, (f32)s.height, (f32)k);
    place_lights(p);
    render(p);
    MSG(void, CLS("CATransaction"), "commit");
}

/**
 * NSView: follow a new size with a frame in the same transaction.
 * @param self (id)
 * @param c (SEL)
 * @param s (CGSize)
 * @return (void)
 */
static void set_frame_size(id self, SEL c, CGSize s) {
    struct objc_super sup = {self, objc_getClass("NSView")};
    ((void (*)(struct objc_super*, SEL, CGSize))objc_msgSendSuper)(&sup, c, s);
    KEEP_APP;
    sync_size(pw_of(self));
}

/**
 * NSView: follow a new scale, as on another display.
 * @param self (id)
 * @param c (SEL)
 * @return (void)
 */
static void backing_changed(id self, SEL c) {
    KEEP_APP;
    sync_size(pw_of(self));
}

/**
 * NSView: follow a new appearance.
 * @param self (id)
 * @param c (SEL)
 * @return (void)
 */
static void eff_appearance(id self, SEL c) {
    if (running && launched)
        appearance_changed();
}

/**
 * Cut every tie between AppKit and the window model, and free the platform part of a window.
 * @param p (PWin*)
 * @return (void)
 */
static void detach(PWin* p) {
    object_setInstanceVariable(p->view, "cb", NULL);
    ax_drop(p);
    if (p->link) {
        MSG(void, p->link, "invalidate");
        MSG(void, p->link, "release");
    }
    MSG(void, p->window, "setDelegate:", (id)NULL);
    for (int l = 0; l < L__N; l++) {
        MSG(void, p->face[l], "setContents:", (id)NULL);
        drop_extras(p, l);
        buf_drop(&p->buf[l]);
        MSG(void, p->layer[l], "release");
    }
    p->w->plat = NULL;
    MSG(void, p->frame, "release");
    MSG(void, p->root, "release");
    MSG(void, p->view, "release");
    MSG(id, p->window, "autorelease");
    free(p);
}

/**
 * NSWindowDelegate: handle key, move, full-screen and close notifications by their selector.
 * @param self (id)
 * @param c (SEL)
 * @param note (id)
 * @return (void)
 */
static void win_note(id self, SEL c, id note) {
    KEEP_APP;
    id window = MSG(id, note, "object");
    PWin* p   = pw_of(MSG(id, window, "contentView"));
    if (!p)
        return;
    const char* n = sel_getName(c);
    if (!strcmp(n, "windowDidBecomeKey:")) {
        win_set_key(p->w, true);
        place_lights(p);
        if (p->w->quick)
            quick_level(window, true);
    } else if (!strcmp(n, "windowDidResignKey:")) {
        win_set_key(p->w, false);
        place_lights(p);
        if (p->w->quick)
            quick_level(window, false);
    } else if (!strcmp(n, "windowDidMove:")) {
        if (!app.session_due) {
            app.session_due = now_ms() + 1000;
            plat_wake();
        }
    } else if (!strcmp(n, "windowWillEnterFullScreen:")) {
        p->full = p->w->fullscreen = true;
        win_dirty(p->w, DIRTY_UI);
    } else if (!strcmp(n, "windowDidExitFullScreen:")) {
        p->full = p->w->fullscreen = false;
        place_lights(p);
        sync_size(p);
        stage_shrunk(p->w);
        win_dirty(p->w, DIRTY_UI);
    } else if (!strcmp(n, "windowDidEnterFullScreen:"))
        sync_size(p);
    else if (!strcmp(n, "windowWillClose:")) {
        Win* w = p->w;
        quick_return(w);
        detach(p);
        win_free(w);
    }
}

/**
 * Return the width or height of a new window: one of a few that many have, as pages read it, and
 * what is left of the screen would give away how large the Dock is.
 * @param best (f64) on a screen with enough room
 * @param step (f64) by which it gets smaller
 * @param room (f64) that it may take
 * @return (f64)
 */
static f64 default_size(f64 best, f64 step, f64 room) {
    return best - step * ceil(MAX(0, best - room) / step);
}

/**
 * Create the window of w and show it; frame NULL for the default place.
 * @param w (Win*)
 * @param frame (const Rect*)
 * @return (void)
 */
void plat_window_open(Win* w, const Rect* frame) {
    if (!running)
        return;
    PWin* p    = xcalloc(1, sizeof *p);
    p->w       = w;
    w->plat    = p;
    id screen  = MSG(id, CLS("NSScreen"), "mainScreen");
    CGRect vis = screen ? MSG_RECT(screen, "visibleFrame") : CGRectMake(0, 0, 1440, 900), r;
    if (w->quick)
        r = quick_frame(w);
    else if (frame && frame->w >= 300 && frame->h >= 200)
        r = CGRectMake(frame->x, frame->y, frame->w, frame->h);
    else {
        const f64 W = default_size(1280, 80, vis.size.width * .86);
        const f64 H = default_size(860, 60, vis.size.height * .9);
        r           = CGRectMake(floor(vis.origin.x + (vis.size.width - W) / 2),
                                 floor(vis.origin.y + (vis.size.height - H) * .6), W, H);
        size_t open = 0;
        EACH_APP(a) open += a->wins.n;
        f64 k = 24. * (f64)((open - 1) % 8);
        r.origin.x += k;
        r.origin.y -= k;
    }
    unsigned long mask = 1UL | 2 | 4 | 8 | 1UL << 15 | (w->quick ? QUICK_MASK : 0);
    p->window = MSG(id, MSG(id, CLS(w->quick ? "NSPanel" : "NSWindow"), "alloc"),
                    "initWithContentRect:styleMask:backing:defer:", r, mask, 2UL, (BOOL)NO);
    MSG(void, p->window, "setReleasedWhenClosed:", (BOOL)NO);
    MSG(void, p->window, "setTitlebarAppearsTransparent:", (BOOL)YES);
    MSG(void, p->window, "setTitleVisibility:", 1L);
    MSG(void, p->window, "setTabbingMode:", 2L);
    MSG(void, p->window, "setCollectionBehavior:", 1UL << 7);
    if (w->quick)
        quick_dress(p->window);
    MSG(void, p->window, "setMinSize:", CGSizeMake(420, 240));
    MSG(void, p->window, "setRestorable:", (BOOL)NO);
    MSG(void, p->window, "setAcceptsMouseMovedEvents:", (BOOL)YES);
    CGRect b = CGRectMake(0, 0, r.size.width, r.size.height);
    p->view  = MSG(id, MSG(id, CLS("CBView"), "alloc"), "initWithFrame:", b);
    p->root  = MSG(id, MSG(id, CLS("CALayer"), "layer"), "retain");
    MSG(void, p->view, "setLayer:", p->root);
    MSG(void, p->view, "setWantsLayer:", (BOOL)YES);
    MSG(void, p->root, "setMasksToBounds:", (BOOL)YES);
    p->frame = MSG(id, MSG(id, CLS("CALayer"), "layer"), "retain");
    MSG(void, p->root, "addSublayer:", p->frame);
    for (int l = 0; l < L__N; l++) {
        p->layer[l] = MSG(id, MSG(id, CLS("CALayer"), "layer"), "retain");
        p->face[l]  = p->layer[l];
        if (chrome_opaque((LayerId)l)) {
            p->face[l] = MSG(id, CLS("CALayer"), "layer");
            MSG(void, p->layer[l], "addSublayer:", p->face[l]);
        }
        MSG(void, p->face[l], "setContentsGravity:", ns("topLeft"));
        MSG(void, p->layer[l], "setMasksToBounds:", (BOOL)chrome_opaque((LayerId)l));
        MSG(void, p->root, "addSublayer:", p->layer[l]);
    }
    id area = MSG(id, MSG(id, CLS("NSTrackingArea"), "alloc"),
                  "initWithRect:options:owner:userInfo:", CGRectZero,
                  0x1UL | 0x2 | 0x4 | 0x20 | 0x200, p->view, (id)NULL);
    MSG(void, p->view, "addTrackingArea:", area);
    MSG(void, area, "release");
    id types[] = {ns("NSFilenamesPboardType"), ns("public.file-url"), ns("public.url"),
                  ns("public.utf8-plain-text"), ns(DRAGOUT_TYPE)};
    MSG(void, p->view, "registerForDraggedTypes:",
        MSG(id, CLS("NSArray"), "arrayWithObjects:count:", (const id*)types, 5UL));
    object_setInstanceVariable(p->view, "cb", p);
    paint_backdrop(p);
    MSG(void, p->window, "setContentView:", p->view);
    MSG(void, p->window, "setDelegate:", delegate);
    MSG(void, p->window, "makeFirstResponder:", p->view);
    if (class_respondsToSelector((Class)CLS("NSView"),
                                 sel_registerName("displayLinkWithTarget:selector:")))
        p->link = MSG(id,
                      MSG(id, p->view, "displayLinkWithTarget:selector:", p->view,
                          sel_registerName("cbTick:")),
                      "retain");
    if (p->link) {
        MSG(void, p->link, "addToRunLoop:forMode:", MSG(id, CLS("NSRunLoop"), "mainRunLoop"),
            ns("kCFRunLoopCommonModes"));
        MSG(void, p->link, "setPaused:", (BOOL)YES);
    }
    CGSize s = MSG_RECT(p->view, "bounds").size;
    win_resize(w, (f32)s.width, (f32)s.height, (f32)MSG(f64, p->window, "backingScaleFactor"));
    place_lights(p);
    if (show_windows) {
        w->key = false;
        if (drive_asks())
            return;
        if (w->quick)
            quick_show(w, p->window);
        else
            p->waits = true;
    }
}

/**
 * Bring a window to the front with the application, after a click on a notification.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_front(Win* w) {
    PWin* p = w->plat;
    if (!p || !show_windows || drive_file)
        return;
    MSG(void, ns_app, "activateIgnoringOtherApps:", (BOOL)YES);
    MSG(void, p->window, "makeKeyAndOrderFront:", (id)NULL);
}

/**
 * Close the window of w; w is freed later.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_close(Win* w) {
    PWin* p = w->plat;
    if (p)
        MSG(void, p->window, "close");
    else
        win_free(w);
}

/**
 * Set the title of a window, up to 200 bytes; an empty one shows the application's name.
 * @param w (Win*)
 * @param t (const char*)
 * @return (void)
 */
void plat_window_title(Win* w, const char* t) {
    PWin* p = w->plat;
    if (p)
        MSG(void, p->window, "setTitle:", nsn(str_cut(str_c(t && *t ? t : APP_NAME), 200)));
}

/**
 * Store the frame of a window in screen points; false without one or in full screen.
 * @param w (Win*)
 * @param o (Rect*)
 * @return (bool)
 */
bool plat_window_frame(Win* w, Rect* o) {
    PWin* p = w->plat;
    if (!p || in_fullscreen(p))
        return false;
    CGRect r = MSG_RECT(p->window, "frame");
    *o       = (Rect){(f32)r.origin.x, (f32)r.origin.y, (f32)r.size.width, (f32)r.size.height};
    return true;
}

/**
 * Bring a window to the front and give it the keyboard.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_raise(Win* w) {
    PWin* p = w->plat;
    if (!p || !show_windows || drive_asks())
        return;
    if (w->quick)
        quick_show(w, p->window);
    else {
        MSG(void, p->window, "makeKeyAndOrderFront:", (id)NULL);
        MSG(void, ns_app, "activateIgnoringOtherApps:", (BOOL)YES);
    }
}

/**
 * Let AppKit move the window with the current mouse event.
 * @param w (Win*)
 * @return (void)
 */
void plat_drag_window(Win* w) {
    KEEP_APP;
    PWin* p = w->plat;
    if (p && MSG(id, ns_app, "currentEvent"))
        MSG(void, p->window, "performWindowDragWithEvent:", MSG(id, ns_app, "currentEvent"));
}

/**
 * Zoom or minimize a window, as the system setting says.
 * @param w (Win*)
 * @return (void)
 */
void plat_titlebar_double_click(Win* w) {
    PWin* p = w->plat;
    if (!p)
        return;
    Str a = from_ns(MSG(id, MSG(id, CLS("NSUserDefaults"), "standardUserDefaults"),
                        "stringForKey:", ns("AppleActionOnDoubleClick")));
    if (str_eq(a, S("Minimize")))
        MSG(void, p->window, "performMiniaturize:", (id)NULL);
    else if (!str_eq(a, S("None")))
        MSG(void, p->window, "performZoom:", (id)NULL);
}

/**
 * Do nothing: the window buttons are those of AppKit.
 * @param w (Win*)
 * @param button (int)
 * @return (void)
 */
void plat_caption(Win* w, int button) {}

/**
 * Enter or leave full screen.
 * @param w (Win*)
 * @return (void)
 */
void plat_fullscreen(Win* w) {
    PWin* p = w->plat;
    if (p && !drive_asks() && MSG(BOOL, p->window, "isVisible"))
        MSG(void, p->window, "toggleFullScreen:", (id)NULL);
}

/**
 * Show a cursor given as a CUR_ value of CSS.
 * @param w (Win*)
 * @param k (int)
 * @return (void)
 */
void plat_cursor(Win* w, int k) {
    if (w->cursor == k)
        return;
    w->cursor = k;
    if (!running)
        return;
    static const char* const names[] = {[CUR_CONTEXT_MENU]  = "contextualMenuCursor",
                                        [CUR_POINTER]       = "pointingHandCursor",
                                        [CUR_CROSSHAIR]     = "crosshairCursor",
                                        [CUR_CELL]          = "crosshairCursor",
                                        [CUR_TEXT]          = "IBeamCursor",
                                        [CUR_VERTICAL_TEXT] = "IBeamCursorForVerticalLayout",
                                        [CUR_ALIAS]         = "dragLinkCursor",
                                        [CUR_COPY]          = "dragCopyCursor",
                                        [CUR_MOVE]          = "openHandCursor",
                                        [CUR_NO_DROP]       = "operationNotAllowedCursor",
                                        [CUR_NOT_ALLOWED]   = "operationNotAllowedCursor",
                                        [CUR_GRAB]          = "openHandCursor",
                                        [CUR_GRABBING]      = "closedHandCursor",
                                        [CUR_ALL_SCROLL]    = "openHandCursor",
                                        [CUR_E_RESIZE]      = "resizeRightCursor",
                                        [CUR_W_RESIZE]      = "resizeLeftCursor",
                                        [CUR_N_RESIZE]      = "resizeUpCursor",
                                        [CUR_S_RESIZE]      = "resizeDownCursor",
                                        [CUR_EW_RESIZE]     = "resizeLeftRightCursor",
                                        [CUR_COL_RESIZE]    = "resizeLeftRightCursor",
                                        [CUR_NS_RESIZE]     = "resizeUpDownCursor",
                                        [CUR_ROW_RESIZE]    = "resizeUpDownCursor",
                                        [CUR_ZOOM_IN]       = "zoomInCursor",
                                        [CUR_ZOOM_OUT]      = "zoomOutCursor"};
    id cls = CLS("NSCursor"), cur = NULL;
    Class meta = object_getClass(cls);
    static bool hidden;
    bool hide = k == CUR_NONE;
    if (hide != hidden) {
        hidden = hide;
        MSG(void, cls, hide ? "hide" : "unhide");
    }
    unsigned long pos = k == CUR_NE_RESIZE || k == CUR_NESW_RESIZE   ? 1 | 8
                        : k == CUR_SW_RESIZE                         ? 4 | 2
                        : k == CUR_NW_RESIZE || k == CUR_NWSE_RESIZE ? 1 | 2
                        : k == CUR_SE_RESIZE                         ? 4 | 8
                                                                     : 0;
    if (pos && class_respondsToSelector(
                   meta, sel_registerName("frameResizeCursorFromPosition:inDirections:")))
        cur = MSG(id, cls, "frameResizeCursorFromPosition:inDirections:", pos, 3UL);
    const char* n = k >= 0 && (size_t)k < ARRAY_LEN(names) ? names[k] : NULL;
    if (!cur && n && class_respondsToSelector(meta, sel_registerName(n)))
        cur = MSG(id, cls, n);
    if (!cur)
        cur = MSG(id, cls, "arrowCursor");
    MSG(void, cur, "set");
}

/**
 * Hide the pointer and keep it where it is, or let it go again.
 * @param w (Win*)
 * @param on (bool)
 * @return (bool) true
 */
bool plat_hold_pointer(Win* w, bool on) {
    const PWin* p = w->plat;
    if (g_held == on || (on && (!p || !MSG(BOOL, p->window, "isVisible"))))
        return true;
    g_held = on;
    CGAssociateMouseAndMouseCursorPosition(!on);
    MSG(void, CLS("NSCursor"), on ? "hide" : "unhide");
    return true;
}

/**
 * Append the plain text of the pasteboard; false when there is none.
 * @param o (Buf*)
 * @return (bool)
 */
bool plat_clip_read(Buf* o) {
    if (!running || drive_asks()) {
        buf_puts(o, buf_str(&fake_clip));
        return fake_clip.n > 0;
    }
    id s = MSG(id, MSG(id, CLS("NSPasteboard"), "generalPasteboard"),
               "stringForType:", ns("public.utf8-plain-text"));
    if (!s)
        return false;
    buf_puts(o, from_ns(s));
    return true;
}

/**
 * Put plain text on a pasteboard.
 * @param pb (id)
 * @param s (Str)
 * @return (void)
 */
static void clip_fill(id pb, Str s) {
    if (app.prof.incognito)
        MSG(long, pb, "prepareForNewContentsWithOptions:", 1UL);
    else
        MSG(long, pb, "clearContents");
    MSG(BOOL, pb, "setString:forType:", nsn(s), ns("public.utf8-plain-text"));
    if (app.prof.incognito)
        MSG(BOOL, pb, "setString:forType:", ns(""), ns("org.nspasteboard.ConcealedType"));
}

/**
 * Put a picture on the pasteboard of the system.
 * @param png (Str)
 * @return (bool)
 */
bool plat_clip_picture(Str png) {
    if (!running || drive_asks()) {
        fake_clip.n = 0;
        buf_puts(&fake_clip, png);
        return png.n > 0;
    }
    id pb   = MSG(id, CLS("NSPasteboard"), "generalPasteboard");
    id data = MSG(id, CLS("NSData"), "dataWithBytes:length:", png.p, (unsigned long)png.n);
    if (app.prof.incognito)
        MSG(long, pb, "prepareForNewContentsWithOptions:", 1UL);
    else
        MSG(long, pb, "clearContents");
    return MSG(BOOL, pb, "setData:forType:", data, ns("public.png"));
}

/**
 * Open the share menu of the system for an address.
 * @param w (Win*)
 * @param at (Rect) what it comes from, window points
 * @param url (Str)
 * @param title (Str)
 * @return (void)
 */
void plat_share(Win* w, Rect at, Str url, Str title) {
    PWin* p = running ? w->plat : NULL;
    if (!p)
        return;
    if (drive_asks()) {
        printf("share: %.*s \"%.*s\"\n", STR_ARG(url), STR_ARG(title));
        return;
    }
    id link = MSG(id, CLS("NSURL"), "URLWithString:", nsn(url));
    if (!link)
        return;
    if (!share_menu)
        share_menu = MSG(id, CLS("NSSharingServicePicker"), "alloc");
    else {
        MSG(void, share_menu, "autorelease");
        share_menu = MSG(id, CLS("NSSharingServicePicker"), "alloc");
    }
    share_menu = MSG(id, share_menu, "initWithItems:", arr(link, NULL));
    MSG(void, share_menu, "showRelativeToRect:ofView:preferredEdge:",
        CGRectMake(at.x, w->h - at.y - at.h, at.w, at.h), p->view, 1UL);
}

/**
 * Put plain text on the pasteboard of the system.
 * @param s (Str)
 * @return (void)
 */
void plat_clip_write(Str s) {
    if (!running || drive_asks()) {
        char* c     = str_dupz(s);
        fake_clip.n = 0;
        buf_puts(&fake_clip, str_n(c, s.n));
        free(c);
        return;
    }
    clip_fill(MSG(id, CLS("NSPasteboard"), "generalPasteboard"), s);
}

/**
 * Put a table on the pasteboard of the system, as text and as HTML.
 * @param s (Str)
 * @param html (Str)
 * @return (void)
 */
void plat_clip_table(Str s, Str html) {
    plat_clip_write(s);
    if (running && !drive_asks())
        MSG(BOOL, MSG(id, CLS("NSPasteboard"), "generalPasteboard"),
            "setString:forType:", nsn(html), ns("public.html"));
}

typedef struct Block {
    void* isa;
    int flags, reserved;
    void (*invoke)(struct Block*, long);

    const struct BlockDesc {
        unsigned long reserved, size;
    }* desc;
} Block;

extern void* _NSConcreteGlobalBlock[32];
static long sheet_result;

/**
 * Completion block of a sheet: end the modal loop with its code.
 * @param b (Block*)
 * @param code (long)
 * @return (void)
 */
static void sheet_done(Block* b, long code) {
    sheet_result = code;
    MSG(void, ns_app, "stopModalWithCode:", code);
}
static const struct BlockDesc sheet_desc = {0, sizeof(Block)};
static Block sheet_block = {_NSConcreteGlobalBlock, 1 << 28, 0, sheet_done, &sheet_desc};

/**
 * Show a panel as a sheet and wait for its answer in a modal loop, with pages standing still.
 * @param w (Win*)
 * @param panel (id)
 * @param panel_window (id)
 * @return (long)
 */
static long run_sheet(Win* w, id panel, id panel_window) {
    PWin* p = w ? w->plat : NULL;
    long r;
    KEEP_APP;
    app.in_page++;
    if (p && MSG(BOOL, p->window, "isVisible") && !MSG(id, p->window, "attachedSheet")) {
        sheet_result = 0;
        MSG(void, panel, "beginSheetModalForWindow:completionHandler:", p->window,
            (void*)&sheet_block);
        MSG(long, ns_app, "runModalForWindow:", panel_window);
        r = sheet_result;
    } else
        r = MSG(long, panel, "runModal");
    app_enter(kept_app);
    app.in_page--;
    MSG(void, panel_window, "orderOut:", (id)NULL);
    if (p && (p = w->plat))
        MSG(void, p->window, "makeFirstResponder:", p->view);
    plat_wake();
    return r;
}

/**
 * Put a field for a name and one for a password into a dialog.
 * @param a (id) the NSAlert
 * @param name (id*) gets the first, retained
 * @return (id) the second, owned by the dialog
 */
static id login_fields(id a, id* name) {
    id box = MSG(id, MSG(id, CLS("NSView"), "alloc"), "initWithFrame:", CGRectMake(0, 0, 260, 56)),
       secret = MSG(id, MSG(id, CLS("NSSecureTextField"), "alloc"),
                    "initWithFrame:", CGRectMake(0, 0, 260, 24));
    *name =
        MSG(id, MSG(id, CLS("NSTextField"), "alloc"), "initWithFrame:", CGRectMake(0, 32, 260, 24));
    MSG(void, *name, "setPlaceholderString:", ns(tr("Name")));
    MSG(void, secret, "setPlaceholderString:", ns(tr("Password")));
    MSG(void, *name, "setNextKeyView:", secret);
    MSG(void, box, "addSubview:", *name);
    MSG(void, box, "addSubview:", secret);
    MSG(void, a, "setAccessoryView:", box);
    MSG(void, a, "layout");
    MSG(void, MSG(id, a, "window"), "setInitialFirstResponder:", *name);
    MSG(void, secret, "release");
    MSG(void, box, "release");
    return secret;
}

/**
 * Show a dialog by its kind; from DIALOG_OUTSIDE on Return does not confirm it.
 * @param w (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int)
 */
int plat_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                bool* suppress) {
    if (!running)
        return 0;
    heading = tr_text(str_c(heading)).p;
    msg     = tr_text(msg);
    if (drive_asks())
        return drive_dialog(kind, msg.n ? msg : str_c(heading), deflt, out, suppress);
    void* pool = objc_autoreleasePoolPush();
    id a = NEW("NSAlert"), field = NULL, secret = NULL;
    MSG(void, a, "setMessageText:", ns(heading));
    MSG(void, a, "setInformativeText:", nsn(msg));
    MSG(id, a, "addButtonWithTitle:", ns(tr(dialog_title(kind, true))));
    if (kind)
        MSG(id, a, "addButtonWithTitle:", ns(tr(dialog_title(kind, false))));
    if (kind == 4 && deflt.n)
        MSG(id, a, "addButtonWithTitle:", nsn(tr_text(deflt)));
    if (kind > 2)
        MSG(void, MSG(id, MSG(id, a, "buttons"), "objectAtIndex:", 1UL),
            "setKeyEquivalent:", ns("\033"));
    if (kind >= DIALOG_OUTSIDE) {
        id both = MSG(id, a, "buttons");
        MSG(void, MSG(id, both, "objectAtIndex:", 0UL), "setKeyEquivalent:", ns(""));
        MSG(void, MSG(id, a, "window"),
            "setInitialFirstResponder:", MSG(id, both, "objectAtIndex:", 1UL));
    }
    if (suppress) {
        MSG(void, a, "setShowsSuppressionButton:", (BOOL)YES);
        MSG(void, MSG(id, a, "suppressionButton"),
            "setTitle:", ns(tr("Don\xE2\x80\x99t let this page open more dialogs")));
    }
    if (kind == 2) {
        field = MSG(id, MSG(id, CLS("NSTextField"), "alloc"),
                    "initWithFrame:", CGRectMake(0, 0, 260, 24));
        MSG(void, field, "setStringValue:", nsn(deflt));
        MSG(void, a, "setAccessoryView:", field);
        MSG(void, a, "layout");
        MSG(void, MSG(id, a, "window"), "setInitialFirstResponder:", field);
    }
    if (kind == 4)
        secret = login_fields(a, &field);
    const f64 shown = now_ms();
    long pressed    = run_sheet(w, a, MSG(id, a, "window"));
    if (kind >= DIALOG_OUTSIDE && now_ms() - shown < 500)
        pressed = 0;
    int ok = pressed == 1000;
    if (ok && field && out) {
        Str s = from_ns(MSG(id, field, "stringValue"));
        buf_puts(out, s);
    }
    if (ok && secret && out) {
        buf_putc(out, '\n');
        buf_puts(out, from_ns(MSG(id, secret, "stringValue")));
    }
    if (suppress)
        *suppress = MSG(long, MSG(id, a, "suppressionButton"), "state") == 1;
    if (field)
        MSG(void, field, "release");
    MSG(void, a, "release");
    objc_autoreleasePoolPop(pool);
    return pressed == 1002 ? DIALOG_OTHER : ok;
}

/**
 * Turn an accept attribute into an array of UTType, NULL when any file is allowed.
 * @param accept (Str)
 * @return (id)
 */
static id accept_types(Str accept) {
    id cls = CLS("UTType");
    if (!cls || !str_trim(accept).n)
        return NULL;
    id out = MSG(id, CLS("NSMutableArray"), "array");
    for (size_t i = 0; i <= accept.n;) {
        size_t e = i;
        while (e < accept.n && accept.p[e] != ',')
            e++;
        Str s = str_trim(str_sub(accept, i, e));
        i     = e + 1;
        if (!s.n)
            continue;
        id t = s.p[0] == '.' ? MSG(id, cls, "typeWithFilenameExtension:", nsn(str_sub(s, 1, s.n)))
               : str_ieq(s, S("image/*")) ? MSG(id, cls, "typeWithIdentifier:", ns("public.image"))
               : str_ieq(s, S("video/*")) ? MSG(id, cls, "typeWithIdentifier:", ns("public.movie"))
               : str_ieq(s, S("audio/*")) ? MSG(id, cls, "typeWithIdentifier:", ns("public.audio"))
                                          : MSG(id, cls, "typeWithMIMEType:", nsn(s));
        if (!t)
            return NULL;
        MSG(void, out, "addObject:", t);
    }
    return MSG(unsigned long, out, "count") ? out : NULL;
}

/**
 * Let the user choose files or a folder, call each for every path and return their number.
 * @param w (Win*)
 * @param multiple (bool)
 * @param dirs (bool)
 * @param accept (Str)
 * @param each (void (*)(void*, Str))
 * @param ud (void*)
 * @return (int)
 */
int plat_open_panel(Win* w, bool multiple, bool dirs, Str accept, void (*each)(void*, Str),
                    void* ud) {
    if (!running)
        return 0;
    if (drive_asks())
        return drive_panel(false, "", each, ud);
    void* pool = objc_autoreleasePoolPush();
    id p       = MSG(id, CLS("NSOpenPanel"), "openPanel");
    MSG(void, p, "setAllowsMultipleSelection:", (BOOL)multiple);
    MSG(void, p, "setCanChooseDirectories:", (BOOL)dirs);
    MSG(void, p, "setCanChooseFiles:", (BOOL)!dirs);
    id t = accept_types(accept);
    if (t)
        MSG(void, p, "setAllowedContentTypes:", t);
    int n = 0;
    if (run_sheet(w, p, p) == 1) {
        id u = MSG(id, p, "URLs");
        n    = (int)MSG(unsigned long, u, "count");
        for (int i = 0; i < n; i++) {
            Str s = from_ns(MSG(id, MSG(id, u, "objectAtIndex:", (unsigned long)i), "path"));
            if (s.n)
                each(ud, s);
        }
    }
    objc_autoreleasePoolPop(pool);
    return n;
}

/**
 * Append a path to a buffer.
 * @param ud (void*) a Buf
 * @param path (Str)
 * @return (void)
 */
static void one_path(void* ud, Str path) { buf_puts(ud, path); }

/**
 * Ask where to save a file and append the path; false when it was cancelled.
 * @param w (Win*)
 * @param name (const char*)
 * @param path (Buf*)
 * @return (bool)
 */
bool plat_save_panel(Win* w, const char* name, Buf* path) {
    if (!running)
        return false;
    if (drive_asks())
        return drive_panel(true, name, one_path, path) > 0;
    void* pool = objc_autoreleasePoolPush();
    id p       = MSG(id, CLS("NSSavePanel"), "savePanel");
    MSG(void, p, "setNameFieldStringValue:", ns(name));
    bool ok = run_sheet(w, p, p) == 1;
    if (ok)
        buf_puts(path, from_ns(MSG(id, MSG(id, p, "URL"), "path")));
    objc_autoreleasePoolPop(pool);
    return ok && path->n;
}

/**
 * Tell whether an event may be handled while a script waits for the print preview.
 * @param e (id)
 * @return (bool)
 */
static bool nest_takes(id e) {
    enum { LEFT_DOWN = 1, RIGHT_DOWN = 3, SCROLL = 22, OTHER_DOWN = 25 };

    const unsigned long type = MSG(unsigned long, e, "type");
    if (type != LEFT_DOWN && type != RIGHT_DOWN && type != SCROLL && type != OTHER_DOWN)
        return true;
    id window = MSG(id, e, "window");
    PWin* p   = window ? pw_of(MSG(id, window, "contentView")) : NULL;
    if (!p || !p->w)
        return true;
    const CGPoint at = ev_pt(p, e);
    return print_takes(p->w, (f32)at.x, (f32)at.y);
}

/**
 * Handle events in a loop of its own, while the code that called waits.
 * @param going (bool (*)(void)) false: return
 * @return (void)
 */
void plat_nest(bool (*going)(void)) {
    const bool was = pumping;
    if (!running)
        return;
    pumping = false;
    plat_wake();
    while (running && going()) {
        void* pool = objc_autoreleasePoolPush();
        if (now_ms() >= due)
            pump();
        const f64 wait = going() ? CLAMP((due - now_ms()) / 1000, 0, .1) : 0;
        id e           = MSG(id, ns_app, "nextEventMatchingMask:untilDate:inMode:dequeue:", ~0UL,
                             MSG(id, CLS("NSDate"), "dateWithTimeIntervalSinceNow:", wait),
                             ns("kCFRunLoopDefaultMode"), (BOOL)YES);
        if (e && nest_takes(e))
            MSG(void, ns_app, "sendEvent:", e);
        objc_autoreleasePoolPop(pool);
    }
    pumping = was;
    plat_wake();
}

static long picked, lit;
static id tracked;

/**
 * Return the context menu that is open, or NULL.
 * @return (void*)
 */
void* plat_menu_now(void) { return tracked; }

/**
 * Tell whether a context menu is open.
 * @return (bool)
 */
bool plat_menu_open(void) { return tracked != NULL; }

/**
 * Return the NSWindow of w, or NULL.
 * @param w (Win*)
 * @return (void*)
 */
void* plat_native(Win* w) {
    PWin* p = w ? w->plat : NULL;
    return p ? p->window : NULL;
}

/**
 * Menu action: note the item that was picked.
 * @param self (id)
 * @param c (SEL)
 * @param item (id)
 * @return (void)
 */
static void on_pick(id self, SEL c, id item) { picked = MSG(long, item, "tag"); }

/**
 * NSMenuDelegate: note the item under the mouse, in case no action arrives.
 * @param self (id)
 * @param c (SEL)
 * @param menu (id)
 * @param item (id)
 * @return (void)
 */
static void on_highlight(id self, SEL c, id menu, id item) {
    if (item)
        lit = MSG(long, item, "tag");
}

/**
 * Show a context menu at a window point and return the id chosen, 0 for none.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param it (const MenuItem*)
 * @param n (int)
 * @return (int)
 */
int plat_menu(Win* w, f32 x, f32 y, const MenuItem* it, int n) {
    return plat_menu_tree(w, x, y, it, NULL, n);
}

/**
 * Append the items of a context menu, those of a higher level in the menu of the one before.
 * @param root (id) NSMenu
 * @param it (const MenuItem*)
 * @param levels (const u8*) NULL: all are 0
 * @param n (int)
 * @return (void)
 */
static void menu_fill(id root, const MenuItem* it, const u8* levels, int n) {
    enum { DEEPEST = 32 };

    id menus[DEEPEST + 1] = {root}, last = NULL;
    int level = 0;
    for (int i = 0; i < n; i++) {
        const int to = levels ? MIN(levels[i], DEEPEST) : 0;
        if (to > level && last) {
            menus[++level] = NEW("NSMenu");
            MSG(void, menus[level], "setAutoenablesItems:", (BOOL)NO);
            MSG(void, last, "setSubmenu:", menus[level]);
            MSG(void, menus[level], "release");
        } else
            level = MIN(level, to);
        if (!it[i].title) {
            MSG(void, menus[level], "addItem:", MSG(id, CLS("NSMenuItem"), "separatorItem"));
            continue;
        }
        last = MSG(id, menus[level], "addItemWithTitle:action:keyEquivalent:",
                   nsn(str_cut(tr_text(str_c(it[i].title)), 240)), sel_registerName("cbPick:"),
                   ns(""));
        MSG(void, last, "setTarget:", delegate);
        MSG(void, last, "setTag:", (long)it[i].id);
        MSG(void, last, "setEnabled:", (BOOL)!it[i].disabled);
        MSG(void, last, "setState:", (long)it[i].checked);
    }
}

/**
 * Show a context menu with submenus.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param it (const MenuItem*)
 * @param levels (const u8*) of each item, 0 for those in the menu itself; NULL: all are
 * @param n (int)
 * @return (int) the id chosen, 0 for none
 */
int plat_menu_tree(Win* w, f32 x, f32 y, const MenuItem* it, const u8* levels, int n) {
    PWin* p = running ? w->plat : NULL;
    if (!p || n <= 0)
        return 0;
    if (drive_asks())
        return drive_menu(it, n);
    KEEP_APP;
    void* pool = objc_autoreleasePoolPush();
    id m       = NEW("NSMenu");
    MSG(void, m, "setAutoenablesItems:", (BOOL)NO);
    if (mirrored())
        MSG(void, m, "setUserInterfaceLayoutDirection:", (long)1);
    MSG(void, m, "setDelegate:", delegate);
    menu_fill(m, it, levels, n);
    picked = lit = 0;
    app.in_page++;
    tracked  = m;
    BOOL hit = MSG(BOOL, m, "popUpMenuPositioningItem:atLocation:inView:", (id)NULL,
                   CGPointMake(mirror_x(w, x), w->h - y), p->view);
    app_enter(kept_app);
    app.in_page--;
    tracked = NULL;
    long r  = picked ? picked : hit ? lit : 0;
    MSG(void, m, "setDelegate:", (id)NULL);
    MSG(void, m, "release");
    objc_autoreleasePoolPop(pool);
    w->cursor = -1;
    plat_wake();
    return (int)r;
}

#define SH_ (1UL << 17)
#define CT_ (1UL << 18)
#define OP_ (1UL << 19)
#define CM_ (1UL << 20)

typedef struct MI {
    const char *title, *key;
    unsigned long mods;
    int cmd;
    const char* sel;
} MI;

static const MI m_app[]  = {{"About " APP_NAME, "", 0, CMD_ABOUT, 0},
                            {"Restart to Update", "", 0, CMD_UPDATE, 0},
                            {0},
                            {"Settings\xE2\x80\xA6", ",", CM_, CMD_SETTINGS, 0},
                            {"Keyboard Shortcuts\xE2\x80\xA6", "", 0, CMD_SHORTCUTS, 0},
                            {0},
                            {"Hide " APP_NAME, "h", CM_, 0, "hide:"},
                            {"Hide Others", "h", CM_ | OP_, 0, "hideOtherApplications:"},
                            {"Show All", "", 0, 0, "unhideAllApplications:"},
                            {0},
                            {"Quit " APP_NAME, "q", CM_, CMD_QUIT, 0}};
static const MI m_file[] = {{"New Tab", "t", CM_, CMD_NEW_TAB, 0},
                            {"New Window", "n", CM_, CMD_NEW_WINDOW, 0},
                            {"New Quick Window", "", 0, CMD_QUICK, 0},
                            {"New Private Window", "n", CM_ | SH_, CMD_NEW_PRIVATE, 0},
                            {"Reopen Closed Tab", "t", CM_ | SH_, CMD_REOPEN, 0},
                            {"Open File\xE2\x80\xA6", "o", CM_, CMD_OPEN_FILE, 0},
                            {"Open Location", "l", CM_, CMD_LOCATION, 0},
                            {"Command Bar", "k", CM_, CMD_BAR, 0},
                            {0},
                            {"Close Tab", "w", CM_, CMD_CLOSE_TAB, 0},
                            {"Close Duplicate Tabs", "", 0, CMD_CLOSE_COPIES, 0},
                            {"Tidy Up Tabs", "k", CM_ | SH_, CMD_TIDY, 0},
                            {"Put Other Tabs to Sleep", "", 0, CMD_SLEEP_OTHERS, 0},
                            {"Close Window", "w", CM_ | SH_, CMD_CLOSE_WINDOW, 0},
                            {"Save Page As\xE2\x80\xA6", "s", CM_, CMD_SAVE_PAGE, 0},
                            {"Save Page as Markdown\xE2\x80\xA6", "", 0, CMD_SAVE_MARKDOWN, 0},
                            {"Print\xE2\x80\xA6", "p", CM_, CMD_PRINT, 0},
                            {0},
                            {"Import From Another Browser\xE2\x80\xA6", "", 0, CMD_IMPORT, 0},
                            {"Passwords", "", 0, CMD_PASSWORDS, 0},
                            {"Passkeys", "", 0, CMD_PASSKEYS, 0},
                            {"Addresses and Cards", "", 0, CMD_AUTOFILL, 0},
                            {"Extensions", "", 0, CMD_EXTENSIONS, 0},
                            {0},
                            {"Take Picture of Page\xE2\x80\xA6", "", 0, CMD_PICTURE, 0},
                            {"Share\xE2\x80\xA6", "", 0, CMD_SHARE, 0},
                            {"Send Page to Phone", "", 0, CMD_PHONE_SEND, 0}};
static const MI m_edit[] = {{"Undo", "z", CM_, 0, "undo:"},
                            {"Redo", "z", CM_ | SH_, 0, "redo:"},
                            {0},
                            {"Cut", "x", CM_, 0, "cut:"},
                            {"Copy", "c", CM_, 0, "copy:"},
                            {"Paste", "v", CM_, 0, "paste:"},
                            {"Paste and Match Style", "v", CM_ | SH_ | OP_, 0, "pasteAsPlainText:"},
                            {"Paste and Go", "", 0, CMD_PASTE_GO, 0},
                            {"Paste and Search", "", 0, CMD_PASTE_SEARCH, 0},
                            {"Select All", "a", CM_, 0, "selectAll:"},
                            {0},
                            {"Copy Address of This Page", "c", CM_ | SH_, CMD_COPY_URL, 0},
                            {"Copy Address as Markdown Link", "", 0, CMD_COPY_MARKDOWN, 0},
                            {"Copy Address Without Tracking Parts", "", 0, CMD_COPY_CLEAN, 0},
                            {"Copy Page as Markdown", "", 0, CMD_PAGE_MARKDOWN, 0},
                            {"Copy Selection as Markdown", "", 0, CMD_TEXT_MARKDOWN, 0},
                            {"Translate Page", "", 0, CMD_TRANSLATE, 0},
                            {"Show Original", "", 0, CMD_SHOW_ORIGINAL, 0},
                            {"Fill Password", "", 0, CMD_FILL_PASSWORD, 0},
                            {"Add One-Time Code From This Page", "", 0, CMD_CODE_FROM_PAGE, 0},
                            {"Check Spelling While Typing", "", 0, CMD_SPELLING, 0},
                            {0},
                            {"Find\xE2\x80\xA6", "f", CM_, CMD_FIND, 0},
                            {"Find Next", "g", CM_, CMD_FIND_NEXT, 0},
                            {"Find Previous", "g", CM_ | SH_, CMD_FIND_PREV, 0},
                            {"Use Selection for Find", "e", CM_, CMD_FIND_SELECTION, 0},
                            {0},
                            {"Add Search of This Site", "", 0, CMD_SEARCH_ADD, 0},
                            {"Site Searches", "", 0, CMD_SEARCHES, 0}};
static const MI m_view[] = {
    {"Show Sidebar", "s", CM_ | CT_, CMD_SIDEBAR, 0},
    {"Tabs in Sidebar", "", 0, CMD_SIDEBAR_MODE, 0},
    {"Compact Sidebar", "", 0, CMD_COMPACT, 0},
    {"Show Reader", "r", CM_ | OP_, CMD_READER, 0},
    {"Picture in Picture", "p", CM_ | SH_, CMD_PIP, 0},
    {"Open Preview as Tab", "o", CM_ | OP_, CMD_PEEK_OPEN, 0},
    {"Block Ads and Trackers on This Site", "", 0, CMD_BLOCK_SITE, 0},
    {"Prevent Cross-Site Tracking on This Site", "", 0, CMD_FOLLOW_SITE, 0},
    {"Larger Interface Text", "", 0, CMD_TEXT_LARGER, 0},
    {"Smaller Interface Text", "", 0, CMD_TEXT_SMALLER, 0},
    {"Site Settings", "", 0, CMD_SITE, 0},
    {"Sign Out of This Site\xE2\x80\xA6", "", 0, CMD_SIGN_OUT, 0},
    {"Permissions of Sites", "", 0, CMD_PERMISSIONS, 0},
    {"Stop Camera, Microphone and Location", "", 0, CMD_STOP_RECORDING, 0},
    {"Style This Site\xE2\x80\xA6", "", 0, CMD_STYLE_SITE, 0},
    {"Hide Element\xE2\x80\xA6", "", 0, CMD_HIDE_ELEMENT, 0},
    {0},
    {"Stop", ".", CM_, CMD_STOP, 0},
    {"Reload Page", "r", CM_, CMD_RELOAD, 0},
    {"Reload Ignoring Cache", "r", CM_ | SH_, CMD_RELOAD_HARD, 0},
    {0},
    {"Actual Size", "0", CM_, CMD_ZOOM_RESET, 0},
    {"Zoom In", "+", CM_, CMD_ZOOM_IN, 0},
    {"Zoom In", "=", CM_, CMD_ZOOM_IN, "="},
    {"Zoom Out", "-", CM_, CMD_ZOOM_OUT, 0},
    {0},
    {"Show Bookmarks Bar", "b", CM_ | SH_, CMD_BOOKMARKS_BAR, 0},
    {"Downloads", "l", CM_ | OP_, CMD_DOWNLOADS, 0},
    {"View Page Source", "u", CM_ | OP_, CMD_SOURCE, 0},
    {"Inspect Page", "i", CM_ | OP_, CMD_INSPECT, 0},
    {"JavaScript Console", "j", CM_ | OP_, CMD_CONSOLE, 0},
    {"Let Other Developer Tools Connect\xE2\x80\xA6", "", 0, CMD_DEV_SERVE, 0},
    {0},
    {"Full Page View", "s", CM_ | OP_, CMD_FULL_PAGE, 0},
    {"Enter Full Screen", "f", CM_ | CT_, CMD_FULLSCREEN, 0}};

static const MI m_split[] = {{"Add a Page\xE2\x80\xA6", "n", CM_ | OP_, CMD_SPLIT, 0},
                             {0},
                             {"Next Page", "p", CM_ | CT_, CMD_PANE_NEXT, 0},
                             {"Swap with Next Page", "x", CM_ | CT_, CMD_PANE_SWAP, 0},
                             {"Swap Rows and Columns", "t", CM_ | CT_, CMD_PANES_TURN, 0},
                             {"Make Sizes Even", "", 0, CMD_PANES_EVEN, 0},
                             {0},
                             {"Take This Page Out", "o", CM_ | CT_, CMD_PANE_OUT, 0},
                             {"Close This Page", "w", CM_ | CT_, CMD_PANE_CLOSE, 0},
                             {"End Split View", "", 0, CMD_PANES_APART, 0}};

static const MI m_hist[] = {{"Back", "[", CM_, CMD_BACK, 0},
                            {"Forward", "]", CM_, CMD_FORWARD, 0},
                            {"New Tab Page", "h", CM_ | SH_, CMD_HOME, 0},
                            {0},
                            {"Show All History", "y", CM_, CMD_HISTORY, 0},
                            {"Archive of Closed Tabs", "", 0, CMD_ARCHIVE, 0},
                            {"Backups of Your Tabs", "", 0, CMD_BACKUPS, 0},
                            {"Sync With Your Other Devices", "", 0, CMD_SYNC, 0},
                            {"Connect a Phone", "", 0, CMD_PHONE, 0},
                            {"Clear History\xE2\x80\xA6", "", 0, CMD_CLEAR_HISTORY, 0},
                            {"Clear Sign-ins of This Space\xE2\x80\xA6", "", 0, CMD_CLEAR_SPACE, 0},
                            {0}};
static const MI m_mark[] = {{"Keep This Page", "d", CM_, CMD_BOOKMARK, 0},
                            {"Highlight Selection", "e", CM_ | SH_, CMD_HIGHLIGHT, 0},
                            {"Open Kept Copy of This Page", "", 0, CMD_KEPT_COPY, 0},
                            {"Edit Bookmarks", "b", CM_ | OP_, CMD_BOOKMARKS, 0},
                            {"Export Bookmarks\xE2\x80\xA6", "", 0, CMD_EXPORT_MARKS, 0},
                            {0}};
static const MI m_help[] = {{"Welcome", "", 0, CMD_WELCOME, 0},
                            {"Privacy: What Is Sent and Kept", "", 0, CMD_PRIVACY, 0},
                            {"AI Agents", "", 0, CMD_AGENTS, 0},
                            {"Credits and Licences", "", 0, CMD_CREDITS, 0}};

static const MI m_window[] = {
    {"Minimize", "m", CM_, 0, "performMiniaturize:"},
    {"Zoom", "", 0, 0, "performZoom:"},
    {0},
    {"Show Next Tab", "]", CM_ | SH_, CMD_NEXT_TAB, 0},
    {"Show Previous Tab", "[", CM_ | SH_, CMD_PREV_TAB, 0},
    {"Pin Tab", "p", CM_ | OP_, CMD_PIN, 0},
    {"Keep Tab for 3 Days", "d", CM_ | SH_, CMD_KEEP_3, 0},
    {"Keep Tab Until a Date\xE2\x80\xA6", "", 0, CMD_KEEP_DATE, 0},
    {"Done, Move Tab to Archive", "", 0, CMD_DONE, 0},
    {"Rename Tab\xE2\x80\xA6", "", 0, CMD_TAB_RENAME, 0},
    {"Favorite in Every Space", "f", CM_ | OP_, CMD_FAV, 0},
    {"Lock or Unlock This Space", "", 0, CMD_LOCK_SPACE, 0},
    {"Duplicate Tab", "", 0, CMD_DUP_TAB, 0},
    {"Move Tab to New Window", "", 0, CMD_MOVE_TAB_WINDOW, 0},
    {"Move Tab Up", "\xEF\x9C\x80", CM_ | OP_, CMD_TAB_UP, 0},
    {"Move Tab Down", "\xEF\x9C\x81", CM_ | OP_, CMD_TAB_DOWN, 0},
    {0},
    {"Focus Next Part of Window", "\xEF\x9C\x89", 0, CMD_REGION_NEXT, 0},
    {"Focus Previous Part of Window", "\xEF\x9C\x89", SH_, CMD_REGION_PREV, 0},
    {0},
    {"New Folder", "", 0, CMD_FOLDER_NEW, 0},
    {"New Folder with This Tab", "", 0, CMD_FOLDER_TAB, 0},
    {"Select All Tabs", "", 0, CMD_PICK_ALL, 0},
    {"Move Tab to Folder\xE2\x80\xA6", "", 0, CMD_FOLDER_MOVE, 0},
    {"Take Tab Out of Folder", "", 0, CMD_FOLDER_OUT, 0},
    {"Expand All Folders", "", 0, CMD_FOLDERS_OPEN, 0},
    {"Collapse All Folders", "", 0, CMD_FOLDERS_SHUT, 0},
    {"Follow This Site in a Folder\xE2\x80\xA6", "", 0, CMD_LIVE_FOLLOW, 0},
    {"Live Folders", "", 0, CMD_LIVE, 0},
    {"Refresh Live Folders", "", 0, CMD_LIVE_REFRESH, 0},
    {0},
    {"New Space\xE2\x80\xA6", "", 0, CMD_SPACE_NEW, 0},
    {"Next Space", "\xEF\x9C\x83", CM_ | CT_, CMD_SPACE_NEXT, 0},
    {"Previous Space", "\xEF\x9C\x82", CM_ | CT_, CMD_SPACE_PREV, 0},
    {0},
    {"Bring All to Front", "", 0, 0, "arrangeInFront:"}};

/**
 * Add a menu with n items to the menu bar, or to another menu, and return it.
 * @param bar (id)
 * @param title (const char*)
 * @param mi (const MI*)
 * @param n (int)
 * @return (id)
 */
static id add_menu(id bar, const char* title, const MI* mi, int n) {
    id m = MSG(id, MSG(id, CLS("NSMenu"), "alloc"), "initWithTitle:", ns(tr(title))),
       top =
           MSG(id, bar, "addItemWithTitle:action:keyEquivalent:", ns(tr(title)), (SEL)NULL, ns(""));
    MSG(void, top, "setSubmenu:", m);
    for (int i = 0; i < n; i++) {
        if (!mi[i].title) {
            MSG(void, m, "addItem:", MSG(id, CLS("NSMenuItem"), "separatorItem"));
            continue;
        }
        bool alias = mi[i].sel && mi[i].cmd;
        id it =
            MSG(id, m, "addItemWithTitle:action:keyEquivalent:", ns(tr(mi[i].title)),
                sel_registerName(mi[i].sel && !alias ? mi[i].sel : "cbCommand:"), ns(mi[i].key));
        MSG(void, it, "setKeyEquivalentModifierMask:", mi[i].mods);
        if (mi[i].cmd) {
            MSG(void, it, "setTarget:", delegate);
            MSG(void, it, "setTag:", (long)mi[i].cmd);
        }
        if (alias) {
            MSG(void, it, "setHidden:", (BOOL)YES);
            MSG(void, it, "setAllowsKeyEquivalentWhenHidden:", (BOOL)YES);
        }
    }
    MSG(void, m, "release");
    return m;
}

/**
 * Give an item of the menu bar the shortcut its command has now, if keys.c knows the command.
 * @param item (id)
 * @return (void)
 */
static void menu_keys(id item) {
    const KeyRow* r = keys_row((int)MSG(long, item, "tag"));
    if (!r)
        return;
    KeyCombo k = r->k[MSG(BOOL, item, "isHidden") ? 1 : 0];
    char c[5]  = "";
    if (k.key)
        c[utf8_put(c, k.key)] = 0;
    MSG(void, item, "setKeyEquivalent:", ns(c));
    MSG(void, item, "setKeyEquivalentModifierMask:",
        (unsigned long)(k.mods & KEY_SHIFT ? SH_ : 0) | (k.mods & KEY_CTRL ? CT_ : 0) |
            (k.mods & KEY_ALT ? OP_ : 0) | (k.mods & KEY_META ? CM_ : 0));
}

/**
 * Have the menu bar show the shortcuts as they are now.
 * @return (void)
 */
void plat_keys_changed(void) {
    id bar = running ? MSG(id, ns_app, "mainMenu") : NULL;
    for (long i = 0, n = bar ? MSG(long, bar, "numberOfItems") : 0; i < n; i++) {
        id menu = MSG(id, MSG(id, bar, "itemAtIndex:", i), "submenu");
        for (long k = 0, m = MSG(long, menu, "numberOfItems"); k < m; k++)
            menu_keys(MSG(id, menu, "itemAtIndex:", k));
    }
}

/**
 * Tell whether an entry of the system's list of shortcuts is on and has a combination.
 * @param d (CFDictionaryRef)
 * @param k (KeyCombo)
 * @return (bool)
 */
static bool hot_key_is(CFDictionaryRef d, KeyCombo k) {
    static const struct {
        int carbon;
        u8 mod;
    } bits[] = {{0x100, KEY_META}, {0x200, KEY_SHIFT}, {0x800, KEY_ALT}, {0x1000, KEY_CTRL}};

    int code = 0, held = 0;
    CFBooleanRef on = CFDictionaryGetValue(d, CFSTR("kHISymbolicHotKeyEnabled"));
    CFNumberRef key = CFDictionaryGetValue(d, CFSTR("kHISymbolicHotKeyCode")),
                mod = CFDictionaryGetValue(d, CFSTR("kHISymbolicHotKeyModifiers"));
    if (!on || !CFBooleanGetValue(on) || !key || !mod ||
        !CFNumberGetValue(key, kCFNumberIntType, &code) ||
        !CFNumberGetValue(mod, kCFNumberIntType, &held) || code < 0 || code > 127)
        return false;
    u8 mods = 0;
    for (size_t i = 0; i < ARRAY_LEN(bits); i++)
        mods |= held & bits[i].carbon ? bits[i].mod : 0;
    return mods == k.mods && k.key && key_at(code) == k.key;
}

/**
 * Tell whether macOS has a use of its own for a combination, by the user's system settings.
 * @param k (KeyCombo)
 * @return (bool)
 */
bool plat_keys_taken(KeyCombo k) {
    typedef OSStatus (*Copy)(CFArrayRef*);
    static const char* const always[] = {"⌘⇥", "⇧⌘⇥", "⌥⌘⎋", "⇧⌘Q", "⌥⇧⌘Q", "⌃⌘Q"};
    KeyCombo c;
    for (size_t i = 0; i < ARRAY_LEN(always); i++)
        if (combo_parse(str_c(always[i]), &c) && c.key == k.key && c.mods == k.mods)
            return true;
    Copy copy       = (Copy)dlsym(RTLD_DEFAULT, "CopySymbolicHotKeys");
    CFArrayRef list = NULL;
    if (!running || !copy || copy(&list) != 0 || !list)
        return false;
    bool found = false;
    for (CFIndex i = 0, n = CFArrayGetCount(list); i < n && !found; i++)
        found = hot_key_is((CFDictionaryRef)CFArrayGetValueAtIndex(list, i), k);
    CFRelease(list);
    return found;
}

/**
 * Build the menu bar.
 * @return (void)
 */
static void build_menus(void) {
    id bar = NEW("NSMenu");
    id a   = add_menu(bar, APP_NAME, m_app, ARRAY_LEN(m_app)),
       sv  = MSG(id, MSG(id, CLS("NSMenu"), "alloc"), "initWithTitle:", ns(tr("Services"))),
       si  = MSG(id, a, "insertItemWithTitle:action:keyEquivalent:atIndex:", ns(tr("Services")),
                 (SEL)NULL, ns(""), 5L);
    MSG(void, si, "setSubmenu:", sv);
    MSG(void, ns_app, "setServicesMenu:", sv);
    MSG(void, sv, "release");
    MSG(void, a, "insertItem:atIndex:", MSG(id, CLS("NSMenuItem"), "separatorItem"), 6L);
    add_menu(bar, "File", m_file, ARRAY_LEN(m_file));
    add_menu(bar, "Edit", m_edit, ARRAY_LEN(m_edit));
    id view = add_menu(bar, "View", m_view, ARRAY_LEN(m_view));
    add_menu(view, "Split View", m_split, ARRAY_LEN(m_split));
    hist_menu  = add_menu(bar, "History", m_hist, ARRAY_LEN(m_hist));
    hist_fixed = ARRAY_LEN(m_hist);
    mark_menu_ = add_menu(bar, "Bookmarks", m_mark, ARRAY_LEN(m_mark));
    mark_fixed = ARRAY_LEN(m_mark);
    MSG(void, hist_menu, "setDelegate:", delegate);
    MSG(void, mark_menu_, "setDelegate:", delegate);
    MSG(void, ns_app, "setWindowsMenu:", add_menu(bar, "Window", m_window, ARRAY_LEN(m_window)));
    MSG(void, ns_app, "setHelpMenu:", add_menu(bar, "Help", m_help, ARRAY_LEN(m_help)));
    MSG(void, ns_app, "setMainMenu:", bar);
    MSG(void, bar, "release");
    plat_keys_changed();
}

/**
 * Build the menu bar again, in the language of now.
 * @return (void)
 */
void plat_language_changed(void) {
    if (running)
        build_menus();
}

/**
 * Menu action of the Dock: run the command in the tag of the item and come to the front.
 * @param self (id)
 * @param c (SEL)
 * @param item (id)
 * @return (void)
 */
static void on_dock(id self, SEL c, id item) {
    win_command(front(), (int)MSG(long, item, "tag"));
    if (!drive_file)
        MSG(void, ns_app, "activateIgnoringOtherApps:", (BOOL)YES);
    plat_wake();
}

/**
 * NSApplicationDelegate: the menu of the icon in the Dock, above what the system adds.
 * @param self (id)
 * @param c (SEL)
 * @param from (id)
 * @return (id) NSMenu
 */
static id dock_menu(id self, SEL c, id from) {
    static const struct {
        const char* title;
        int cmd;
    } items[] = {{"New Window", CMD_NEW_WINDOW}, {"New Private Window", CMD_NEW_PRIVATE}};

    id m = MSG(id, NEW("NSMenu"), "autorelease");
    for (size_t i = 0; i < ARRAY_LEN(items); i++) {
        id it = MSG(id, m, "addItemWithTitle:action:keyEquivalent:", ns(tr(items[i].title)),
                    sel_registerName("cbDock:"), ns(""));
        MSG(void, it, "setTarget:", delegate);
        MSG(void, it, "setTag:", (long)items[i].cmd);
    }
    return m;
}

/**
 * Make an NSImage from a surface.
 * @param s (const Surface*)
 * @param w (f64) points
 * @param h (f64)
 * @return (id) autoreleased, or NULL
 */
id surface_image(const Surface* s, f64 w, f64 h) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef cx    = CGBitmapContextCreate(
        s->px, (size_t)s->w, (size_t)s->h, 8, (size_t)s->stride * 4, cs,
        (u32)kCGImageAlphaPremultipliedFirst | (u32)kCGBitmapByteOrder32Little);
    CGImageRef im = cx ? CGBitmapContextCreateImage(cx) : NULL;
    id r          = im ? MSG(id,
                             MSG(id, MSG(id, CLS("NSImage"), "alloc"), "initWithCGImage:size:", im,
                                 CGSizeMake(w, h)),
                             "autorelease")
                       : NULL;
    if (im)
        CGImageRelease(im);
    if (cx)
        CGContextRelease(cx);
    CGColorSpaceRelease(cs);
    return r;
}

/**
 * Return the icon of a site as an autoreleased 16-point NSImage, or NULL.
 * @param url (Str)
 * @return (id)
 */
static id menu_icon(Str url) {
    const Surface* s = profile_icon(&app.prof, url);
    return s ? surface_image(s, 16, 16) : NULL;
}

/**
 * Append a page of the history or a bookmark to a menu.
 * @param menu (id)
 * @param title (Str)
 * @param url (Str)
 * @param cmd (int)
 * @return (void)
 */
static void add_place(id menu, Str title, Str url, int cmd) {
    id mi = MSG(id, menu, "addItemWithTitle:action:keyEquivalent:",
                nsn(str_sub(title.n ? title : url, 0, 80)), sel_registerName("cbCommand:"), ns(""));
    MSG(void, mi, "setTarget:", delegate);
    MSG(void, mi, "setTag:", (long)cmd);
    id ic = menu_icon(url);
    if (ic)
        MSG(void, mi, "setImage:", ic);
}

/**
 * Append bookmarks to a menu.
 * @param menu (id)
 * @param at (int) the first
 * @param end (int) after the last
 * @return (void)
 */
static void add_marks(id menu, int at, int end) {
    const Profile* p = &app.prof;
    for (int i = at, n = 0; i < end && n < 200; i = marks_end(p, i), n++) {
        const Bookmark* m = &p->marks.p[i];
        if (keep_hides(str_c(m->url)))
            continue;
        if (!mark_is_folder(m)) {
            add_place(menu, str_c(m->title), str_c(m->url), CMD_MARK_0 + i);
            continue;
        }
        char key[48];
        snprintf(key, sizeof key, "marks %d %u", i, p->marks_gen);
        id mi  = MSG(id, menu,
                     "addItemWithTitle:action:keyEquivalent:", nsn(str_sub(str_c(m->title), 0, 80)),
                     (SEL)NULL, ns(""));
        id sub = MSG(id, MSG(id, CLS("NSMenu"), "alloc"), "initWithTitle:", ns(key));
        MSG(void, sub, "setDelegate:", delegate);
        MSG(void, mi, "setSubmenu:", sub);
        MSG(void, sub, "release");
    }
}

/**
 * Fill the menu of a folder of bookmarks as it opens.
 * @param menu (id)
 * @return (bool) false when it is another menu
 */
static bool fill_folder(id menu) {
    int i;
    u32 gen;
    const char* title = MSG(const char*, MSG(id, menu, "title"), "UTF8String");
    if (!title || sscanf(title, "marks %d %u", &i, &gen) != 2)
        return false;
    if (gen != app.prof.marks_gen || MSG(long, menu, "numberOfItems") || i < 0 ||
        i >= (int)app.prof.marks.n)
        return true;
    add_marks(menu, i + 1, marks_end(&app.prof, i));
    if (!MSG(long, menu, "numberOfItems"))
        MSG(id, menu, "addItemWithTitle:action:keyEquivalent:", ns(tr("Empty")), (SEL)NULL, ns(""));
    return true;
}

/**
 * NSMenuDelegate: fill the History or Bookmarks menu below its fixed items as it opens.
 * @param self (id)
 * @param c (SEL)
 * @param menu (id)
 * @return (void)
 */
static void menu_update(id self, SEL c, id menu) {
    long fixed = menu == hist_menu ? hist_fixed : menu == mark_menu_ ? mark_fixed : -1;
    if (fixed < 0) {
        fill_folder(menu);
        return;
    }
    while (MSG(long, menu, "numberOfItems") > fixed)
        MSG(void, menu, "removeItemAtIndex:", fixed);
    front();
    if (menu == mark_menu_) {
        add_marks(menu, 0, (int)app.prof.marks.n);
        return;
    }
    const HistEnt* last = NULL;
    size_t at           = 0;
    for (int added = 0; added < 15; added++) {
        HistEnt* best = NULL;
        size_t i      = 0;
        for (size_t j = 0; j < app.prof.hist.n; j++) {
            HistEnt* h = app.prof.hist.p[j];
            bool shown = last && (h->last > last->last || (h->last == last->last && j <= at));
            if (!shown && (!best || h->last > best->last)) {
                best = h;
                i    = j;
            }
        }
        if (!best)
            break;
        last = best;
        at   = i;
        add_place(menu, str_c(best->title), str_c(best->url), CMD_HIST_0 + (int)i);
    }
}

/**
 * Menu action: run the command in the tag of the item.
 * @param self (id)
 * @param c (SEL)
 * @param item (id)
 * @return (void)
 */
static void on_command(id self, SEL c, id item) {
    Win* w = front();
    win_command(w, (int)MSG(long, item, "tag"));
    plat_wake();
}

/**
 * Tell whether a menu item is enabled, and set its check mark and changing title.
 * @param self (id)
 * @param c (SEL)
 * @param item (id)
 * @return (BOOL)
 */
static BOOL validate(id self, SEL c, id item) {
    int cmd = (int)MSG(long, item, "tag");
    if (!cmd)
        return YES;
    bool ck;
    Win* w = front();
    const char* title;
    bool ok = pick_enabled(w, cmd, &ck, &title);
    MSG(void, item, "setState:", (long)ck);
    if (title && !MSG(id, item, "representedObject"))
        MSG(void, item, "setRepresentedObject:", MSG(id, item, "title"));
    if (title || MSG(id, item, "representedObject"))
        MSG(void, item, "setTitle:", title ? ns(title) : MSG(id, item, "representedObject"));
    if (cmd == CMD_FULLSCREEN && w)
        MSG(void, item, "setTitle:", ns(w->fullscreen ? "Exit Full Screen" : "Enter Full Screen"));
    if (cmd == CMD_OPEN_FILE)
        quick_title(item, w);
    if (cmd == CMD_BOOKMARK && !title && w && win_tab(w))
        MSG(void, item, "setTitle:",
            ns(profile_mark_find(&app.prof, str_c(win_tab(w)->url)) >= 0 ? "Edit This Bookmark"
                                                                         : "Keep This Page"));
    return ok;
}

/**
 * Give a window the color of its space where no layer covers it.
 * @param w (Win*)
 * @return (void)
 */
void plat_backdrop(Win* w) {
    PWin* p = running ? w->plat : NULL;
    if (p)
        paint_backdrop(p);
}

/**
 * Repaint all windows after a change of the bookmarks.
 * @return (void)
 */
void plat_marks_changed(void) {
    for (size_t i = 0; i < app.wins.n; i++)
        win_dirty(app.wins.p[i], DIRTY_UI);
}

extern void NSAccessibilityPostNotification(id element, id name);
extern void NSAccessibilityPostNotificationWithUserInfo(id element, id name, id info);

typedef struct AxRef {
    PWin* p;
    HitId h;
    int row;
} AxRef;

/**
 * Return what an accessibility element of the chrome stands for, or NULL.
 * @param e (id)
 * @return (AxRef*)
 */
static AxRef* ax_ref(id e) {
    void* r = NULL;
    object_getInstanceVariable(e, "ref", &r);
    return r;
}

/**
 * Return what an element stands for, or NULL when its window, its tab or its folder is gone.
 * @param e (id)
 * @return (AxRef*)
 */
static AxRef* ax_live(id e) {
    AxRef* r = ax_ref(e);
    Win* w   = r && r->p ? r->p->w : NULL;
    if (!w || !win_tab(w))
        return NULL;
    app_enter(w->owner);
    if (r->row < 0)
        return r;
    int i = row_index(w, r->h.kind, r->row);
    if (i < 0)
        return NULL;
    r->h.i = i;
    return r;
}

/**
 * Return the accessibility element of a control, made on first use and owned by p.
 * @param p (PWin*)
 * @param h (HitId)
 * @return (id)
 */
static id ax_elem(PWin* p, HitId h) {
    char k[24];
    int row = row_id(p->w, h);
    Str key = str_n(k, (size_t)snprintf(k, sizeof k, "%d.%d", h.kind, row >= 0 ? row : h.i));
    id e    = map_get(&p->ax, key);
    if (!e) {
        e = MSG(id, MSG(id, CLS(h.kind == H_PAGE ? "CBWebArea" : "CBAccess"), "alloc"), "init");
        AxRef* r = xcalloc(1, sizeof *r);
        *r       = (AxRef){p, h, row};
        object_setInstanceVariable(e, "ref", r);
        map_set(&p->ax, key, e);
    }
    return e;
}

/**
 * Return the elements of the parts of a group, or of the window, in an array.
 * @param p (PWin*)
 * @param h (HitId)
 * @return (id)
 */
static id ax_parts(PWin* p, HitId h) {
    id out   = MSG(id, CLS("NSMutableArray"), "array");
    HitIds v = {0};
    ax_kids(p->w, h, &v);
    for (size_t i = 0; i < v.n; i++)
        MSG(void, out, "addObject:", ax_elem(p, v.p[i]));
    vec_free(&v);
    return out;
}

/**
 * Release the elements of tabs and folders that are gone.
 * @param p (PWin*)
 * @return (void)
 */
static void ax_sweep(PWin* p) {
    for (size_t i = 0; i < p->ax.cap; i++) {
        id e = p->ax.ents[i].used ? p->ax.ents[i].val : NULL;
        if (!e || ax_ref(e)->row < 0 || ax_live(e))
            continue;
        ax_ref(e)->p = NULL;
        Buf key      = {0};
        buf_puts(&key, p->ax.ents[i].key);
        map_del(&p->ax, buf_str(&key));
        buf_free(&key);
        MSG(void, e, "autorelease");
        i--;
    }
}

/**
 * Return the tree of the page of a window, made when it is first asked for.
 * @param p (PWin*)
 * @return (WebTree*)
 */
static WebTree* web_of(PWin* p) {
    if (!p->web)
        p->web = web_tree_new(p->w);
    return p->web;
}

/**
 * Return the element that stands for the page of a window.
 * @param w (Win*)
 * @return (id)
 */
id plat_web_area(Win* w) { return ax_elem(w->plat, (HitId){H_PAGE, 0}); }

/**
 * Return the tree of the page of a window, if anybody has asked for it.
 * @param w (Win*)
 * @return (WebTree*) or NULL
 */
WebTree* plat_web_tree(Win* w) { return w->plat ? ((PWin*)w->plat)->web : NULL; }

/**
 * Find the tree of the page that a control of the chrome is.
 * @param area (id)
 * @return (WebTree*) NULL when it is another control
 */
static WebTree* tree_of_area(id area) {
    AxRef* r = ax_live(area);
    return r && r->h.kind == H_PAGE ? web_of(r->p) : NULL;
}

/**
 * Release all accessibility elements of a window and cut them off from it.
 * @param p (PWin*)
 * @return (void)
 */
static void ax_drop(PWin* p) {
    web_tree_free(p->web);
    p->web = NULL;
    for (size_t i = 0; i < p->ax.cap; i++)
        if (p->ax.ents[i].used) {
            id e         = p->ax.ents[i].val;
            ax_ref(e)->p = NULL;
            MSG(void, e, "release");
        }
    map_free(&p->ax);
}

/**
 * Free what an accessibility element stands for, then the element.
 * @param self (id)
 * @param c (SEL)
 * @return (void)
 */
static void ax_dealloc(id self, SEL c) {
    free(ax_ref(self));
    struct objc_super sup = {self, objc_getClass("NSAccessibilityElement")};
    ((void (*)(struct objc_super*, SEL))objc_msgSendSuper)(&sup, c);
}

/**
 * NSAccessibility: return the role of a control of the chrome.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_role(id self, SEL c) {
    AxRef* r = ax_live(self);
    return ns(r ? ax_role_of(r->p->w, r->h) : "AXUnknown");
}

/**
 * NSAccessibility: return the subrole, which only tabs have.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_subrole(id self, SEL c) {
    AxRef* r = ax_ref(self);
    return r && r->h.kind == H_TAB ? ns("AXTabButton") : NULL;
}

/**
 * NSAccessibility: return the label of a control of the chrome.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_label(id self, SEL c) {
    AxRef* r = ax_live(self);
    if (!r)
        return ns("");
    Buf b = {0};
    ax_name(r->p->w, r->h, &b);
    id s = nsn(buf_str(&b));
    buf_free(&b);
    return s;
}

/**
 * NSAccessibility: return whether a tab or a space is selected, or the text of a field.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_value(id self, SEL c) {
    AxRef* r = ax_live(self);
    if (!r)
        return NULL;
    Win* w = r->p->w;
    int on = ax_on(w, r->h);
    if (on >= 0)
        return MSG(id, CLS("NSNumber"), "numberWithBool:", (BOOL)on);
    Buf b = {0};
    id s  = ax_text(w, r->h, &b) ? nsn(buf_str(&b)) : NULL;
    buf_free(&b);
    return s;
}

/**
 * NSAccessibility: return how many folders a tab or a folder is in.
 * @param self (id)
 * @param c (SEL)
 * @return (long)
 */
static long ax_level(id self, SEL c) {
    AxRef* r = ax_live(self);
    return r ? ax_depth(r->p->w, r->h) : 0;
}

/**
 * NSAccessibility: type a new text into one of our fields.
 * @param self (id)
 * @param c (SEL)
 * @param v (id)
 * @return (void)
 */
static void ax_set_value(id self, SEL c, id v) {
    AxRef* r = ax_live(self);
    if (!r || (r->h.kind != H_ADDR && r->h.kind != H_FIND_FIELD))
        return;
    Win* w = r->p->w;
    win_press(w, r->h);
    win_edit(w, "selectAll");
    win_insert_text(w, from_ns(plain(v)));
    plat_wake();
}

/**
 * NSAccessibility: return where a control is on the screen.
 * @param self (id)
 * @param c (SEL)
 * @return (CGRect)
 */
static CGRect ax_frame(id self, SEL c) {
    AxRef* r = ax_live(self);
    if (!r)
        return CGRectZero;
    Rect q = mirror_rect(r->p->w, ax_rect(r->p->w, r->h));
    return MSG_RECT(r->p->window,
                    "convertRectToScreen:", CGRectMake(q.x, r->p->w->h - q.y - q.h, q.w, q.h));
}

/**
 * NSAccessibility: return the group or the view that a control is in.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_parent(id self, SEL c) {
    AxRef* r = ax_live(self);
    HitId up = r ? ax_parent_of(r->p->w, r->h) : (HitId){0, 0};
    return !r ? NULL : up.kind ? ax_elem(r->p, up) : r->p->view;
}

/**
 * NSAccessibility: tell whether a control is enabled; Back and Forward may not be.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_enabled(id self, SEL c) {
    AxRef* r = ax_live(self);
    return r && ax_enabled_at(r->p->w, r->h);
}

/**
 * NSAccessibility: tell whether a control, a field or the page has the keyboard focus.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_focused(id self, SEL c) {
    AxRef* r = ax_live(self);
    return r && ax_has_focus(r->p->w, r->h);
}

/**
 * NSAccessibility: give the keyboard to a control, a field or the page.
 * @param self (id)
 * @param c (SEL)
 * @param on (BOOL)
 * @return (void)
 */
static void ax_set_focused(id self, SEL c, BOOL on) {
    AxRef* r = ax_live(self);
    if (r && on && ax_can_focus(r->h) && !app.in_page)
        access_enter(r->p->w, r->h);
    plat_wake();
}

/**
 * NSAccessibility: tell whether a tab, a space or a suggestion is the selected one.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_is_selected(id self, SEL c) {
    AxRef* r = ax_live(self);
    return r && ax_selected(r->p->w, r->h);
}

/**
 * NSAccessibility: show the context menu of a control.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_show_menu(id self, SEL c) {
    AxRef* r = ax_live(self);
    if (!r || app.in_page || r->h.kind == H_PAGE || r->h.kind == H_PAGE2)
        return NO;
    win_menu(r->p->w, r->h);
    return YES;
}

static const char* const act_sels[AX__N] = {"cbAxClose", "cbAxPin", "cbAxSplit", "cbAxUp",
                                            "cbAxDown"};

/**
 * Carry out the action that a method of ours stands for.
 * @param self (id)
 * @param c (SEL) one of act_sels
 * @return (BOOL)
 */
static BOOL ax_do(id self, SEL c) {
    AxRef* r  = ax_live(self);
    bool done = false;
    for (int n = 0; r && n < AX__N; n++)
        if (!strcmp(sel_getName(c), act_sels[n])) {
            done = ax_act(r->p->w, r->h, n);
            break;
        }
    plat_wake();
    return done;
}

/**
 * NSAccessibility: return what can be done with a control besides pressing it.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_actions(id self, SEL c) {
    AxRef* r = ax_live(self);
    id out   = MSG(id, CLS("NSMutableArray"), "array");
    for (int n = 0; r && n < AX__N; n++) {
        const char* title = ax_action(r->p->w, r->h, n);
        if (!title)
            continue;
        id a = MSG(id, MSG(id, CLS("NSAccessibilityCustomAction"), "alloc"),
                   "initWithName:target:selector:", ns(title), self, sel_registerName(act_sels[n]));
        MSG(void, out, "addObject:", a);
        MSG(void, a, "release");
    }
    return out;
}

/**
 * Move an edge that has a value.
 * @param self (id)
 * @param by (int)
 * @return (BOOL)
 */
static BOOL ax_step(id self, int by) {
    AxRef* r = ax_live(self);
    if (!r || (r->h.kind != H_SIDE_EDGE && r->h.kind != H_SPLIT_BAR))
        return NO;
    access_resize(r->p->w, r->h, by);
    plat_wake();
    return YES;
}

/**
 * NSAccessibility: make the part before an edge wider.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_more(id self, SEL c) { return ax_step(self, 1); }

/**
 * NSAccessibility: make the part before an edge narrower.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_less(id self, SEL c) { return ax_step(self, -1); }

/**
 * NSAccessibility: do what a click on a control does.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL ax_press(id self, SEL c) {
    AxRef* r = ax_live(self);
    if (!r)
        return NO;
    win_press(r->p->w, r->h);
    plat_wake();
    return YES;
}

/**
 * NSAccessibility: return the elements of the parts of the window.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_children(id self, SEL c) {
    PWin* p = pw_of(self);
    if (!p || !p->w || !win_tab(p->w))
        return MSG(id, CLS("NSArray"), "array");
    ax_sweep(p);
    if (!app.voiceover)
        app.voiceover =
            MSG(BOOL, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"), "isVoiceOverEnabled");
    return ax_parts(p, (HitId){0, 0});
}

/**
 * NSAccessibility: return the items of the page, or the parts of a group; else an empty array.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_web_children(id self, SEL c) {
    AxRef* r = ax_live(self);
    if (r && r->h.kind == H_GROUP)
        return ax_parts(r->p, r->h);
    return r && r->h.kind == H_PAGE ? web_tree_kids(web_of(r->p))
                                    : MSG(id, CLS("NSArray"), "array");
}

/**
 * NSAccessibility: return the role of the view.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_view_role(id self, SEL c) { return ns("AXGroup"); }

/**
 * NSAccessibility: return the element at a point of the screen, or the view.
 * @param self (id)
 * @param c (SEL)
 * @param pt (CGPoint)
 * @return (id)
 */
static id ax_hit(id self, SEL c, CGPoint pt) {
    PWin* p = pw_of(self);
    if (!p || !p->w || !win_tab(p->w))
        return self;
    CGRect f = MSG_RECT(p->window, "frame");
    HitId h  = chrome_hit(p->w, mirror_x(p->w, (f32)(pt.x - f.origin.x)),
                          (f32)(f.origin.y + f.size.height - pt.y));
    if (h.kind == H_TAB_CLOSE)
        h.kind = H_TAB;
    if (h.kind == H_PAGE) {
        id e = web_tree_at(web_of(p), pt);
        if (e)
            return e;
    }
    return rect_empty(chrome_rect(p->w, h)) ? self : ax_elem(p, h);
}

/**
 * NSAccessibility: return the element that has the keyboard focus.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id ax_focus_elem(id self, SEL c) {
    PWin* p = pw_of(self);
    if (!p || !p->w)
        return self;
    HitId h    = ax_focus(p->w);
    id in_page = h.kind == H_PAGE ? web_tree_focused(p->web) : NULL;
    if (in_page)
        return in_page;
    return ax_elem(p, h);
}

/**
 * Tell assistive technology that the active tab has finished loading.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_loaded(Win* w) {
    PWin* p = running && w ? w->plat : NULL;
    if (p && p->ax.n) {
        web_tree_stale(p->web);
        NSAccessibilityPostNotification(ax_elem(p, (HitId){H_PAGE, 0}), ns("AXLoadComplete"));
    }
}

/**
 * Tell assistive technology that the focus or the active tab has moved.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_changed(Win* w) {
    PWin* p = running && w ? w->plat : NULL;
    if (p && p->ax.n)
        NSAccessibilityPostNotification(ax_focus_elem(p->view, NULL),
                                        ns("AXFocusedUIElementChanged"));
}

/**
 * Have a screen reader speak a text, after what it is saying.
 * @param w (Win*)
 * @param text (const char*)
 * @return (void)
 */
void plat_ax_say(Win* w, const char* text) {
    PWin* p = running && w ? w->plat : NULL;
    if (!p || !p->ax.n)
        return;
    id k[2] = {ns("AXAnnouncementKey"), ns("AXPriorityKey")},
       v[2] = {ns(text), MSG(id, CLS("NSNumber"), "numberWithInt:", app.say_softly ? 50 : 90)};
    NSAccessibilityPostNotificationWithUserInfo(
        p->window, ns("AXAnnouncementRequested"),
        MSG(id, CLS("NSDictionary"), "dictionaryWithObjects:forKeys:count:", (const id*)v,
            (const id*)k, 2UL));
}

/**
 * Show a file in the Finder.
 * @param path (const char*)
 * @return (void)
 */
void plat_reveal(const char* path) {
    if (running && !drive_asks())
        MSG(void, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"),
            "activateFileViewerSelectingURLs:",
            arr(MSG(id, CLS("NSURL"), "fileURLWithPath:", ns(path)), NULL));
}

/**
 * Tell macOS who sent a file, which its question before the first run repeats.
 * @param path (const char*)
 * @param origin (Str) "https://example.org"
 * @return (bool) false when nothing was done
 */
bool plat_quarantine(const char* path, Str origin) {
    if (!running || !show_windows || drive_file)
        return false;
    void* pool      = objc_autoreleasePoolPush();
    const id keys[] = {ns("LSQuarantineType"), ns("LSQuarantineAgentName"),
                       ns("LSQuarantineDataURL"), ns("LSQuarantineOriginURL")};
    const id from   = MSG(id, CLS("NSURL"), "URLWithString:", nsn(origin));
    const id vals[] = {ns("LSQuarantineTypeWebDownload"), ns(APP_NAME), from, from};
    BOOL ok         = NO;
    if (from)
        ok = MSG(BOOL, MSG(id, CLS("NSURL"), "fileURLWithPath:", ns(path)),
                 "setResourceValue:forKey:error:",
                 MSG(id, CLS("NSDictionary"), "dictionaryWithObjects:forKeys:count:",
                     (const id*)vals, (const id*)keys, (unsigned long)ARRAY_LEN(keys)),
                 ns("NSURLQuarantinePropertiesKey"), (id*)NULL);
    objc_autoreleasePoolPop(pool);
    return ok;
}

/**
 * Do nothing: a file with its name is seen by all at once here.
 * @param path (const char*)
 * @return (void)
 */
void plat_downloaded(const char* path) {}

/**
 * Open a file with its default application.
 * @param path (const char*)
 * @return (void)
 */
void plat_open_file(const char* path) {
    if (running && !drive_asks())
        MSG(BOOL, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"),
            "openURL:", MSG(id, CLS("NSURL"), "fileURLWithPath:", ns(path)));
}

/**
 * Get the name of the program that opens an address.
 * @param url (const char*)
 * @param name (Buf*)
 * @return (bool) false when there is none
 */
bool plat_program_for(const char* url, Buf* name) {
    if (!running)
        return false;
    if (drive_asks()) {
        buf_puts(name, tr_text(S("Another Program")));
        return !strstr(url, "nobody");
    }
    void* pool = objc_autoreleasePoolPush();
    id to      = MSG(id, CLS("NSURL"), "URLWithString:", ns(url));
    id app_at  = to ? MSG(id, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"),
                          "URLForApplicationToOpenURL:", to)
                    : NULL;
    if (app_at)
        buf_puts(name, from_ns(MSG(id, MSG(id, app_at, "lastPathComponent"),
                                   "stringByDeletingPathExtension")));
    objc_autoreleasePoolPop(pool);
    return app_at != NULL;
}

/**
 * Open an address in the program that it is for.
 * @param url (const char*)
 * @return (void)
 */
void plat_open_url(const char* url) {
    if (running && drive_asks())
        printf("outside: %s\n", url);
    else if (running)
        MSG(BOOL, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"),
            "openURL:", MSG(id, CLS("NSURL"), "URLWithString:", ns(url)));
}

/**
 * Open the system settings where apps are given access to the files of others.
 * @return (void)
 */
void plat_privacy_settings(void) {
    static const char url[] =
        "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles";
    if (running && !drive_asks())
        MSG(BOOL, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"),
            "openURL:", MSG(id, CLS("NSURL"), "URLWithString:", ns(url)));
}

/**
 * Write the time of day the way the user's settings do.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void plat_time(char* out, size_t cap) {
    void* pool = objc_autoreleasePoolPush();
    id date    = MSG(id, CLS("NSDate"), "date");
    id text = MSG(id, CLS("NSDateFormatter"), "localizedStringFromDate:dateStyle:timeStyle:", date,
                  0UL, 1UL);
    snprintf(out, cap, "%s", MSG(const char*, text, "UTF8String"));
    objc_autoreleasePoolPop(pool);
}

/**
 * Play the alert sound.
 * @return (void)
 */
void plat_beep(void) {
    if (running && !drive_asks()) {
        void (*b)(void) = (void (*)(void))CFBundleGetFunctionPointerForName(
            CFBundleGetBundleWithIdentifier(CFSTR("com.apple.AppKit")), CFSTR("NSBeep"));
        if (b)
            b();
    }
}

/**
 * Do nothing: macOS brings the program that runs to the front itself.
 * @param dir (const char*)
 * @param urls (const Str*)
 * @param n (int)
 * @return (bool)
 */
bool plat_hand_over(const char* dir, const Str* urls, int n) { return false; }

/**
 * Ask the application to quit; it may still be refused.
 * @return (void)
 */
void plat_quit(void) {
    if (running)
        MSG(void, ns_app, "terminate:", (id)NULL);
}

/**
 * Show the standard About panel.
 * @return (void)
 */
void plat_about(void) {
    if (!running || drive_asks())
        return;
    id k[2] = {ns("ApplicationName"), ns("ApplicationVersion")},
       v[2] = {ns(APP_NAME), ns(release_info.version)};
    MSG(void, ns_app, "orderFrontStandardAboutPanelWithOptions:",
        MSG(id, CLS("NSDictionary"), "dictionaryWithObjects:forKeys:count:", (const id*)v,
            (const id*)k, 2UL));
}

/**
 * Dispatch handler: the system is short of memory.
 * @param source (void*)
 * @return (void)
 */
static void short_of_memory(void* source) {
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        sleep_pressure(dispatch_source_get_data(source) & DISPATCH_MEMORYPRESSURE_CRITICAL ? 2 : 1);
    }
}

/**
 * Have the system tell when it is short of memory.
 * @return (void)
 */
static void watch_memory(void) {
    dispatch_source_t s = dispatch_source_create(
        DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
        DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, dispatch_get_main_queue());
    if (!s)
        return;
    dispatch_set_context(s, s);
    dispatch_source_set_event_handler_f(s, short_of_memory);
    dispatch_resume(s);
}

/**
 * NSNotificationCenter callback: the computer goes to sleep, or its screens do.
 * @param self (id)
 * @param c (SEL)
 * @param note (id)
 * @return (void)
 */
static void goes_to_sleep(id self, SEL c, id note) { locks_all(); }

/**
 * Have locked spaces shut when the user leaves the computer.
 * @param observer (id)
 * @return (void)
 */
static void watch_locks(id observer) {
    static const char* const names[] = {"NSWorkspaceWillSleepNotification",
                                        "NSWorkspaceScreensDidSleepNotification",
                                        "NSWorkspaceSessionDidResignActiveNotification"};
    if (drive_file)
        return;
    secret_watch_lock(locks_all);
    id center = MSG(id, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"), "notificationCenter");
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        MSG(void, center, "addObserver:selector:name:object:", observer,
            sel_registerName("cbSleeps:"), ns(names[i]), (id)NULL);
}

/**
 * NSApplicationDelegate: open the first windows once the application has launched.
 * @param self (id)
 * @param c (SEL)
 * @param note (id)
 * @return (void)
 */
static void did_launch(id self, SEL c, id note) {
    launched = true;
    read_accent();
    if (!drive_file)
        services_cocoa();
    app_begin();
    quick_begin(drive_asks());
    watch_memory();
    frame_log.launched = now_ms();
    for (size_t i = 0; i < app.wins.n; i++)
        if (app.wins.p[i]->plat) {
            render(app.wins.p[i]->plat);
            show_first(app.wins.p[i]->plat);
        }
    if (!drive_file)
        MSG(void, ns_app, "activateIgnoringOtherApps:", (BOOL)YES);
    plat_wake();
}

/**
 * NSApplicationDelegate: take the links and files that other applications have us open.
 * @param self (id)
 * @param c (SEL)
 * @param sender (id)
 * @param urls (id)
 * @return (void)
 */
static void open_urls(id self, SEL c, id sender, id urls) {
    Buf from = {0};
    quick_sender(&from);
    for (unsigned long i = 0, n = MSG(unsigned long, urls, "count"); i < n; i++)
        link_arrived(from_ns(MSG(id, MSG(id, urls, "objectAtIndex:", i), "absoluteString")),
                     buf_str(&from));
    buf_free(&from);
}

/**
 * NSApplicationDelegate: open a window when the Dock icon is clicked and there is none.
 * @param self (id)
 * @param c (SEL)
 * @param sender (id)
 * @param has (BOOL)
 * @return (BOOL)
 */
static BOOL reopen(id self, SEL c, id sender, BOOL has) {
    front();
    if (!win_main())
        win_new(NULL, true);
    return YES;
}

/**
 * NSWindowDelegate: ask the pages of a window whether it may close.
 * @param self (id)
 * @param c (SEL)
 * @param window (id)
 * @return (BOOL)
 */
static BOOL should_close(id self, SEL c, id window) {
    KEEP_APP;
    PWin* p = pw_of(MSG(id, window, "contentView"));
    return !p || win_may_end(p->w);
}

/**
 * NSApplicationDelegate: ask about unsaved work and downloads, then save the session.
 * @param self (id)
 * @param c (SEL)
 * @param sender (id)
 * @return (unsigned long)
 */
static unsigned long should_quit(id self, SEL c, id sender) { return app_ask_quit(); }

/**
 * NSApplicationDelegate: detach all windows and free the application.
 * @param self (id)
 * @param c (SEL)
 * @param note (id)
 * @return (void)
 */
static void will_quit(id self, SEL c, id note) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            if (a->wins.p[i]->plat)
                detach(a->wins.p[i]->plat);
        plat_net_watch(&a->net_watch, NULL);
    }
    CFRunLoopTimerInvalidate(pump_timer);
    running = false;
    app_free();
    update_hand_over();
    remove_finish();
}

/**
 * Notification: follow a change of the system colors.
 * @param self (id)
 * @param c (SEL)
 * @param note (id)
 * @return (void)
 */
static void colors_changed(id self, SEL c, id note) { appearance_changed(); }

#define RECT_ "{CGRect={CGPoint=dd}{CGSize=dd}}"
#define RANGE_ "{_NSRange=QQ}"
#define M(cls, name, fn, types) class_addMethod(cls, sel_registerName(name), (IMP)fn, types)

/**
 * Add the methods for the mouse and the keyboard to the view class.
 * @param v (Class)
 * @return (void)
 */
static void add_input_methods(Class v) {
    static const char *const dn[]        = {"mouseDown:", "rightMouseDown:", "otherMouseDown:"},
                             *const up[] = {"mouseUp:", "rightMouseUp:", "otherMouseUp:"},
                             *const mv[] = {"mouseMoved:", "mouseDragged:", "rightMouseDragged:",
                                            "otherMouseDragged:", "mouseEntered:"};
    for (size_t i = 0; i < ARRAY_LEN(dn); i++) {
        M(v, dn[i], mouse_dn, "v@:@");
        M(v, up[i], mouse_up, "v@:@");
    }
    for (size_t i = 0; i < ARRAY_LEN(mv); i++)
        M(v, mv[i], mouse_mv, "v@:@");
    M(v, "mouseExited:", mouse_out, "v@:@");
    M(v, "cursorUpdate:", cursor_update, "v@:@");
    M(v, "scrollWheel:", scroll_wheel, "v@:@");
    M(v, "magnifyWithEvent:", magnify, "v@:@");
    M(v, "swipeWithEvent:", swipe, "v@:@");
    M(v, "keyDown:", key_down, "v@:@");
    M(v, "keyUp:", key_up, "v@:@");
    M(v, "flagsChanged:", flags_changed, "v@:@");
    M(v, "performKeyEquivalent:", key_equiv, "B@:@");
}

/**
 * Add the methods of NSTextInputClient, for input methods, to the view class.
 * @param v (Class)
 * @return (void)
 */
static void add_text_methods(Class v) {
    M(v, "insertText:replacementRange:", insert_text, "v@:@" RANGE_);
    M(v, "setMarkedText:selectedRange:replacementRange:", set_marked, "v@:@" RANGE_ RANGE_);
    M(v, "unmarkText", unmark, "v@:");
    M(v, "hasMarkedText", has_marked, "B@:");
    M(v, "markedRange", marked_range, RANGE_ "@:");
    M(v, "selectedRange", selected_range, RANGE_ "@:");
    M(v, "validAttributesForMarkedText", valid_attrs, "@@:");
    M(v, "attributedSubstringForProposedRange:actualRange:", attr_substring,
      "@@:" RANGE_ "^" RANGE_);
    M(v, "characterIndexForPoint:", char_index, "Q@:{CGPoint=dd}");
    M(v, "firstRectForCharacterRange:actualRange:", first_rect, RECT_ "@:" RANGE_ "^" RANGE_);
    M(v, "unionRectInVisibleSelectedRange", selected_rect, RECT_ "@:");
    M(v, "documentVisibleRect", writing_rect, RECT_ "@:");
    M(v, "doCommandBySelector:", do_command, "v@::");
    M(v, "contentType", content_type, "@@:");
    M(v, "setContentType:", keep_content_type, "v@:@");
}

/**
 * Add the methods for the Edit menu, file drops and accessibility to the view class.
 * @param v (Class)
 * @return (void)
 */
static void add_action_methods(Class v) {
    static const char* const ed[] = {
        "copy:", "cut:", "paste:", "pasteAsPlainText:", "selectAll:", "undo:", "redo:"};
    for (size_t i = 0; i < ARRAY_LEN(ed); i++)
        M(v, ed[i], edit_action, "v@:@");
    M(v, "validateMenuItem:", yes1, "B@:@");
    M(v, "draggingEntered:", drag_over, "Q@:@");
    M(v, "draggingUpdated:", drag_over, "Q@:@");
    M(v, "draggingExited:", drag_exit, "v@:@");
    M(v, "performDragOperation:", drag_perform, "B@:@");
    dragout_methods(v);
    M(v, "accessibilityChildren", ax_children, "@@:");
    M(v, "accessibilityHitTest:", ax_hit, "@@:{CGPoint=dd}");
    M(v, "accessibilityFocusedUIElement", ax_focus_elem, "@@:");
    M(v, "accessibilityRole", ax_view_role, "@@:");
}

/**
 * Register CBView, the view that holds the whole content of a window.
 * @return (void)
 */
static void make_view_class(void) {
    Class v = objc_allocateClassPair((Class)CLS("NSView"), "CBView", 0);
    class_addIvar(v, "cb", sizeof(void*), 3, "^v");
    static const char* const protos[] = {"NSTextInputClient", "NSTextContent",
                                         "NSDraggingDestination", "NSDraggingSource"};
    for (size_t i = 0; i < ARRAY_LEN(protos); i++) {
        Protocol* p = objc_getProtocol(protos[i]);
        if (p)
            class_addProtocol(v, p);
    }
    M(v, "acceptsFirstResponder", yes, "B@:");
    M(v, "canBecomeKeyView", yes, "B@:");
    M(v, "isOpaque", yes, "B@:");
    M(v, "wantsUpdateLayer", yes, "B@:");
    M(v, "updateLayer", nop, "v@:");
    M(v, "mouseDownCanMoveWindow", no, "B@:");
    M(v, "acceptsFirstMouse:", first_mouse, "B@:@");
    M(v, "setFrameSize:", set_frame_size, "v@:{CGSize=dd}");
    M(v, "viewDidChangeBackingProperties", backing_changed, "v@:");
    M(v, "viewDidChangeEffectiveAppearance", eff_appearance, "v@:");
    M(v, "cbTick:", tick, "v@:@");
    add_input_methods(v);
    add_text_methods(v);
    add_action_methods(v);
    objc_registerClassPair(v);
}

/**
 * Register CBAccess, the accessibility element of a control of the browser.
 * @return (void)
 */
static void make_control_class(void) {
    Class x = objc_allocateClassPair((Class)CLS("NSAccessibilityElement"), "CBAccess", 0);
    class_addIvar(x, "ref", sizeof(void*), 3, "^v");
    M(x, "dealloc", ax_dealloc, "v@:");
    M(x, "isAccessibilityElement", yes, "B@:");
    M(x, "accessibilityRole", ax_role, "@@:");
    M(x, "accessibilitySubrole", ax_subrole, "@@:");
    M(x, "accessibilityLabel", ax_label, "@@:");
    M(x, "accessibilityValue", ax_value, "@@:");
    M(x, "accessibilityDisclosureLevel", ax_level, "q@:");
    M(x, "setAccessibilityValue:", ax_set_value, "v@:@");
    M(x, "accessibilityFrame", ax_frame, RECT_ "@:");
    M(x, "accessibilityParent", ax_parent, "@@:");
    M(x, "isAccessibilityEnabled", ax_enabled, "B@:");
    M(x, "isAccessibilityFocused", ax_focused, "B@:");
    M(x, "setAccessibilityFocused:", ax_set_focused, "v@:B");
    M(x, "accessibilityPerformPress", ax_press, "B@:");
    M(x, "accessibilityChildren", ax_web_children, "@@:");
    M(x, "isAccessibilitySelected", ax_is_selected, "B@:");
    M(x, "accessibilityPerformShowMenu", ax_show_menu, "B@:");
    M(x, "accessibilityPerformIncrement", ax_more, "B@:");
    M(x, "accessibilityPerformDecrement", ax_less, "B@:");
    M(x, "accessibilityCustomActions", ax_actions, "@@:");
    for (int n = 0; n < AX__N; n++)
        M(x, act_sels[n], ax_do, "B@:");
    objc_registerClassPair(x);
}

/**
 * Register CBWebArea, the control that stands for a whole page and answers for its text.
 * @return (void)
 */
static void make_web_classes(void) {
    Class x = objc_allocateClassPair((Class)CLS("CBAccess"), "CBWebArea", 0);
    web_area_methods(x, tree_of_area);
    objc_registerClassPair(x);
    web_item_class();
}

/**
 * Register CBDelegate, the delegate of the application, its windows and its menus.
 * @return (void)
 */
static void make_delegate_class(void) {
    Class d = objc_allocateClassPair((Class)CLS("NSObject"), "CBDelegate", 0);
    static const char* const notes[] = {"windowDidBecomeKey:",
                                        "windowDidResignKey:",
                                        "windowDidMove:",
                                        "windowWillEnterFullScreen:",
                                        "windowDidEnterFullScreen:",
                                        "windowDidExitFullScreen:",
                                        "windowWillClose:"};
    for (size_t i = 0; i < ARRAY_LEN(notes); i++)
        M(d, notes[i], win_note, "v@:@");
    M(d, "applicationDidFinishLaunching:", did_launch, "v@:@");
    M(d, "application:openURLs:", open_urls, "v@:@@");
    M(d, "application:continueUserActivity:restorationHandler:", handoff_arrived, "B@:@@@?");
    M(d, "applicationShouldHandleReopen:hasVisibleWindows:", reopen, "B@:@B");
    M(d, "windowShouldClose:", should_close, "B@:@");
    M(d, "applicationShouldTerminate:", should_quit, "Q@:@");
    M(d, "applicationWillTerminate:", will_quit, "v@:@");
    M(d, "applicationSupportsSecureRestorableState:", yes1, "B@:@");
    M(d, "cbCommand:", on_command, "v@:@");
    M(d, "cbDock:", on_dock, "v@:@");
    M(d, "applicationDockMenu:", dock_menu, "@@:@");
    M(d, "cbPick:", on_pick, "v@:@");
    M(d, "validateMenuItem:", validate, "B@:@");
    M(d, "menuNeedsUpdate:", menu_update, "v@:@");
    M(d, "menu:willHighlightItem:", on_highlight, "v@:@@");
    M(d, "cbColors:", colors_changed, "v@:@");
    M(d, "cbSleeps:", goes_to_sleep, "v@:@");
    objc_registerClassPair(d);
}

/**
 * Register our Objective-C classes, once.
 * @return (void)
 */
static void make_classes(void) {
    static bool done;
    if (done)
        return;
    done = true;
    make_view_class();
    make_control_class();
    make_web_classes();
    make_delegate_class();
}

#undef M

/**
 * Register NO as the default of a user setting.
 * @param key (const char*)
 * @return (void)
 */
static void default_no(const char* key) {
    MSG(void, MSG(id, CLS("NSUserDefaults"), "standardUserDefaults"), "registerDefaults:",
        MSG(id, CLS("NSDictionary"), "dictionaryWithObject:forKey:",
            MSG(id, CLS("NSNumber"), "numberWithBool:", (BOOL)NO), ns(key)));
}

/**
 * Set up the application up to, but not including, the event loop.
 * @return (void)
 */
static void plat_start(void) {
    signal(SIGPIPE, SIG_IGN);
    make_classes();
    ns_app       = MSG(id, CLS("NSApplication"), "sharedApplication");
    delegate     = NEW("CBDelegate");
    running      = true;
    spell_source = &spell_macos;
    default_no("NSTreatUnknownArgumentsAsOpen");
    default_no("ApplePressAndHoldEnabled");
    MSG(void, CLS("NSWindow"), "setAllowsAutomaticWindowTabbing:", (BOOL)NO);
    MSG(void, ns_app, "setDelegate:", delegate);
    build_menus();
    watch_locks(delegate);
    MSG(void, MSG(id, CLS("NSNotificationCenter"), "defaultCenter"),
        "addObserver:selector:name:object:", delegate, sel_registerName("cbColors:"),
        ns("NSSystemColorsDidChangeNotification"), (id)NULL);
    MSG(void, MSG(id, CLS("NSNotificationCenter"), "defaultCenter"),
        "addObserver:selector:name:object:", delegate, sel_registerName("cbColors:"),
        ns("NSApplicationDidBecomeActiveNotification"), (id)NULL);
    MSG(void, MSG(id, MSG(id, CLS("NSWorkspace"), "sharedWorkspace"), "notificationCenter"),
        "addObserver:selector:name:object:", delegate, sel_registerName("cbColors:"),
        ns("NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification"), (id)NULL);
    pump_timer =
        CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, on_timer, NULL);
    CFRunLoopAddTimer(CFRunLoopGetMain(), pump_timer, kCFRunLoopCommonModes);
    plat_net_watch(&app_home()->net_watch, app_home()->b);
}

/**
 * Run the application until it quits.
 * @return (int)
 */
int plat_run(void) {
    void* pool = objc_autoreleasePoolPush();
    headstart_begin();
    plat_media_init();
    media_set_silent(drive_file != NULL);
    if (!drive_file) {
        plat_playing_init();
        plat_handoff_init();
    }
    plat_start();
    MSG(BOOL, ns_app, "setActivationPolicy:", drive_file ? 1L : 0L);
    MSG(void, ns_app, "run");
    objc_autoreleasePoolPop(pool);
    return 0;
}

/**
 * Say why the browser cannot start.
 * @param busy (bool) another copy uses the profile, not: it cannot be written
 * @param dir (const char*) the profile
 * @return (void)
 */
void plat_refuse_start(bool busy, const char* dir) {
    if (!release_info.bundle[0] || isatty(STDERR_FILENO))
        return;
    CFStringRef where = CFStringCreateWithFileSystemRepresentation(NULL, dir);
    CFStringRef text =
        busy ? CFSTR("Another copy of the browser is running with the same profile. Go on there, "
                     "or quit it and open this one again.")
             : CFStringCreateWithFormat(NULL, NULL, CFSTR("Its folder cannot be written: %@"),
                                        where);
    CFUserNotificationDisplayAlert(0, kCFUserNotificationStopAlertLevel, NULL, NULL, NULL,
                                   busy ? CFSTR(APP_NAME " is already open")
                                        : CFSTR(APP_NAME " cannot open its profile"),
                                   text, NULL, NULL, NULL, NULL);
}
