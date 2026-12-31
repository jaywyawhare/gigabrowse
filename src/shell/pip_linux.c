#include "shell.h"
#include <math.h>

#ifdef __ANDROID__

#include "linux_wayland.h"
#include "linux_xlib.h"

/**
 * Do nothing: Android has no X11 or Wayland window for this.
 * @param r (Rect)
 * @param at_place (bool)
 * @return (void)
 */
void plat_pip_open(Rect r, bool at_place) {}

/**
 * Do nothing.
 * @param ratio (f32)
 * @return (void)
 */
void plat_pip_shape(f32 ratio) {}

/**
 * Do nothing.
 * @param f (const struct MediaFrame*)
 * @return (void)
 */
void plat_pip_frame(const struct MediaFrame* f) {}

/**
 * Do nothing.
 * @return (void)
 */
void plat_pip_dirty(void) {}

/**
 * Do nothing.
 * @return (void)
 */
void plat_pip_close(void) {}

/**
 * Return when the buttons may have to go.
 * @return (f64)
 */
f64 pip_due(void) { return INFINITY; }

/**
 * Do nothing.
 * @return (void)
 */
void pip_tick(void) {}

/**
 * Tell whether an X11 window is the small one.
 * @param id (Window)
 * @return (bool)
 */
bool pip_x11_ours(Window id) { return false; }

/**
 * Handle an event of the X11 small window.
 * @param e (const XEvent*)
 * @return (bool)
 */
bool pip_x11_event(const XEvent* e) { return false; }

/**
 * Handle an XInput event of the small window.
 * @param id (Window)
 * @param evtype (int)
 * @param x (f64)
 * @param y (f64)
 * @param detail (int)
 * @return (void)
 */
void pip_x11_xi(Window id, int evtype, f64 x, f64 y, int detail) {}

/**
 * Tell whether a Wayland object belongs to the small window.
 * @param object (u32)
 * @return (bool)
 */
bool pip_wl_owns(u32 object) { return false; }

/**
 * Handle an event of a Wayland object of the small window.
 * @param m (WireMsg*)
 * @return (void)
 */
void pip_wl_event(WireMsg* m) {}

/**
 * Tell whether the pointer is over the small window.
 * @param surface (u32)
 * @return (bool)
 */
bool pip_wl_over(u32 surface) { return false; }

/**
 * Take what the pointer does on the Wayland small window.
 * @param what (PipMouse)
 * @param x (f32)
 * @param y (f32)
 * @param down (bool)
 * @return (void)
 */
void pip_wl_pointer(PipMouse what, f32 x, f32 y, bool down) {}

#else

#include "linux_app.h"
#include "linux_wayland.h"
#include "linux_xlib.h"
#include "media.h"
#include <math.h>

#define EDGE 16.0f
#define SNAP 90.0f
#define HIDE_MS 2400.0

typedef struct Pic {
    Window id;
    void* gc;
    XImage image;
    Visual* visual;
    XID colormap;
    u32* px;
    int pw, ph;
} Pic;

typedef struct Seat {
    u32 surface, xdg, top, deco, buffer;
    Shared mem;
    int serial, acked, scale;
    bool ready, busy;
} Seat;

static struct {
    Pic x;
    Seat w;
    Rect place;
    f32 ratio, grab_x, grab_y;
    f64 painted, hide_at, click_at;
    bool open, dragging, moved;
} win;

/**
 * Return the scale of the window, in device pixels per point.
 * @return (f32)
 */
static f32 scale_now(void) {
    if (g_screen == &screen_x11)
        return g_x.dpr > 0 ? g_x.dpr : 1;
    return (f32)MAX(win.w.scale, 1);
}

/**
 * Return the visible size of the screen, in points.
 * @param out (Rect*)
 * @return (void)
 */
static void screen_now(Rect* out) {
    f32 k = scale_now();
    if (g_screen == &screen_x11 && g_x.d) {
        *out = (Rect){0, 0, (f32)g_x.XDisplayWidth(g_x.d, g_x.screen) / k,
                      (f32)g_x.XDisplayHeight(g_x.d, g_x.screen) / k};
        return;
    }
    *out = (Rect){0, 0, 1440, 900};
}

/**
 * Tell the shared code where the window is.
 * @return (void)
 */
static void placed(void) {
    if (win.open)
        pip_placed(win.place);
}

/**
 * Paint the picture and what lies over it into a surface of the window.
 * @param s (Surface*)
 * @return (void)
 */
static void paint_into(Surface* s) {
    f32 dpr = scale_now();
    if (!pip_picture(s, dpr)) {
        Canvas* c = canvas_new(s);
        canvas_clear(c, (Color){0, 0, 0, 1});
        canvas_free(c);
    }
    win.painted = now_ms();
    win.hide_at = win.painted + HIDE_MS;
}

/**
 * Copy a painted surface into the X11 picture of the window.
 * @param s (const Surface*)
 * @return (void)
 */
static void x_show(const Surface* s) {
    Pic* p = &win.x;
    int n = MIN(s->h, p->ph), m = MIN(s->w, p->pw);
    for (int y = 0; y < n; y++)
        memcpy(p->px + (size_t)y * (size_t)p->pw, s->px + (size_t)y * (size_t)s->stride,
               (size_t)m * 4);
    g_x.XPutImage(g_x.d, p->id, p->gc, &p->image, 0, 0, 0, 0, (unsigned)p->pw, (unsigned)p->ph);
    g_x.XFlush(g_x.d);
}

/**
 * Make or remake the X11 picture of the window.
 * @param pw (int)
 * @param ph (int)
 * @return (bool)
 */
static bool x_fit(int pw, int ph) {
    Pic* p = &win.x;
    if (p->px && p->pw == pw && p->ph == ph)
        return true;
    free(p->px);
    p->px    = xcalloc((size_t)pw * (size_t)ph, 4);
    p->pw    = pw;
    p->ph    = ph;
    p->image = (XImage){.width          = pw,
                        .height         = ph,
                        .format         = 2,
                        .data           = (char*)p->px,
                        .bitmap_unit    = 32,
                        .bitmap_pad     = 32,
                        .depth          = 24,
                        .bytes_per_line = pw * 4,
                        .bits_per_pixel = 32,
                        .red_mask       = 0xff0000,
                        .green_mask     = 0xff00,
                        .blue_mask      = 0xff};
    g_x.XInitImage(&p->image);
    return p->px != NULL;
}

/**
 * Give the Wayland buffer back.
 * @return (void)
 */
static void w_drop(void) {
    if (win.w.buffer)
        wl_give_back(&win.w.mem);
    win.w.buffer = 0;
    win.w.busy   = false;
}

/**
 * Copy a painted surface into the Wayland buffer and commit it.
 * @param s (const Surface*)
 * @return (void)
 */
static void w_show(const Surface* s) {
    Seat* q = &win.w;
    int pw = s->w, ph = s->h;
    if (!q->ready || q->busy)
        return;
    if (!q->mem.p || q->mem.n != (size_t)pw * (size_t)ph * 4) {
        w_drop();
        if (!wl_get_shared(pw, ph, WL_FORMAT_XRGB, WL_BUFFER, q, &q->mem))
            return;
        q->buffer = q->mem.buffer;
    }
    u32* dst = q->mem.p;
    for (int y = 0; y < ph; y++)
        memcpy(dst + (size_t)y * (size_t)pw, s->px + (size_t)y * (size_t)s->stride, (size_t)pw * 4);
    if (q->acked != q->serial) {
        wire_send(q->xdg, 4, "u", (u32)q->serial);
        wire_send(q->xdg, 3, "iiii", 0, 0, (i32)lroundf(win.place.w), (i32)lroundf(win.place.h));
        q->acked = q->serial;
    }
    wire_send(q->surface, 8, "i", q->scale);
    wire_send(q->surface, 1, "oii", q->buffer, 0, 0);
    wire_send(q->surface, 9, "iiii", 0, 0, pw, ph);
    wire_send(q->surface, 6, "");
    q->busy = true;
    wire_flush();
}

/**
 * Paint the small window as it is now.
 * @return (void)
 */
static void paint(void) {
    if (!win.open)
        return;
    f32 k  = scale_now();
    int pw = MAX(1, (int)lroundf(win.place.w * k)), ph = MAX(1, (int)lroundf(win.place.h * k));
    Surface* s = surface_new(pw, ph);
    if (!s)
        return;
    paint_into(s);
    if (g_screen == &screen_x11 && win.x.id && x_fit(pw, ph))
        x_show(s);
    else if (g_screen == &screen_wayland && win.w.surface)
        w_show(s);
    surface_free(s);
}

/**
 * Keep the window on the screen, and in a corner when it was dropped near one.
 * @return (void)
 */
static void snap(void) {
    Rect all;
    screen_now(&all);
    Rect r         = win.place;
    const f32 left = EDGE, low = EDGE, right = all.w - r.w - EDGE, high = all.h - r.h - EDGE;
    const bool nx = fabsf(r.x - left) < SNAP || fabsf(r.x - right) < SNAP;
    const bool ny = fabsf(r.y - low) < SNAP || fabsf(r.y - high) < SNAP;
    if (nx && ny) {
        r.x = fabsf(r.x - left) < fabsf(r.x - right) ? left : right;
        r.y = fabsf(r.y - low) < fabsf(r.y - high) ? low : high;
    }
    r.x       = CLAMP(r.x, 0, MAX(0, all.w - r.w));
    r.y       = CLAMP(r.y, 0, MAX(0, all.h - r.h));
    win.place = r;
    if (g_screen == &screen_x11 && win.x.id) {
        f32 k = scale_now();
        g_x.XMoveResizeWindow(g_x.d, win.x.id, (int)lroundf(r.x * k), (int)lroundf(r.y * k),
                              (unsigned)MAX(1, (int)lroundf(r.w * k)),
                              (unsigned)MAX(1, (int)lroundf(r.h * k)));
    }
    placed();
}

/**
 * Follow a press, a drag or a release on the small window.
 * @param what (PipMouse)
 * @param x (f32) points
 * @param y (f32)
 * @return (void)
 */
static void pointer(PipMouse what, f32 x, f32 y) {
    if (!win.open)
        return;
    if (what == PIP_DOWN) {
        win.moved    = false;
        win.dragging = !pip_mouse(PIP_DOWN, x, y);
        win.grab_x   = x;
        win.grab_y   = y;
        if (win.dragging && g_screen == &screen_wayland && g_wl_serial)
            wire_send(win.w.top, 5, "ou", g_wl.seat, g_wl_serial);
    } else if (what == PIP_DRAG || what == PIP_MOVE) {
        if (what == PIP_DRAG && win.dragging) {
            win.moved = true;
            if (g_screen == &screen_x11 && win.x.id) {
                int rx = 0, ry = 0, wx = 0, wy = 0;
                Window root, child;
                unsigned mask;
                g_x.XQueryPointer(g_x.d, g_x.root, &root, &child, &rx, &ry, &wx, &wy, &mask);
                f32 k       = scale_now();
                win.place.x = (f32)rx / k - win.grab_x;
                win.place.y = (f32)ry / k - win.grab_y;
                g_x.XMoveResizeWindow(g_x.d, win.x.id, (int)lroundf(win.place.x * k),
                                      (int)lroundf(win.place.y * k),
                                      (unsigned)MAX(1, (int)lroundf(win.place.w * k)),
                                      (unsigned)MAX(1, (int)lroundf(win.place.h * k)));
                placed();
            }
        } else
            pip_mouse(what == PIP_DRAG ? PIP_DRAG : PIP_MOVE, x, y);
    } else if (what == PIP_UP) {
        if (win.dragging && win.moved)
            snap();
        else if (win.dragging && now_ms() - win.click_at < 400)
            pip_press(PIP_BACK);
        win.click_at = now_ms();
        win.dragging = false;
        pip_mouse(PIP_UP, x, y);
    } else
        pip_mouse(what, x, y);
    paint();
}

/**
 * Take the size that the window has now, in points.
 * @param w (f32)
 * @param h (f32)
 * @return (void)
 */
static void sized(f32 w, f32 h) {
    if (w < 1 || h < 1)
        return;
    win.place.w = w;
    win.place.h = h;
    placed();
    paint();
}

/**
 * Set the hints, the kind and the state of the X11 window.
 * @param id (Window)
 * @param r (Rect) points
 * @return (void)
 */
static void x_introduce(Window id, Rect r) {
    static const char class[] = "gigabrowse\0" APP_ID;
    Atom_ take[]              = {x_atom("WM_DELETE_WINDOW")};
    Atom_ kind                = x_atom("_NET_WM_WINDOW_TYPE_UTILITY");
    Atom_ above[] = {x_atom("_NET_WM_STATE_ABOVE"), x_atom("_NET_WM_STATE_SKIP_TASKBAR"),
                     x_atom("_NET_WM_STATE_SKIP_PAGER")};
    long motif[]  = {2, 0, 0, 0, 0};
    f32 k         = scale_now();
    XSizeHints h  = {.flags      = 16 | 128 | 1 | 2,
                     .x          = (int)lroundf(r.x * k),
                     .y          = (int)lroundf(r.y * k),
                     .width      = (int)lroundf(r.w * k),
                     .height     = (int)lroundf(r.h * k),
                     .min_width  = (int)lroundf(MIN(180, r.w) * k),
                     .min_height = (int)lroundf(MIN(180 / MAX(win.ratio, .05f), r.h) * k),
                     .min_aspect = {(int)(win.ratio * 1000), 1000},
                     .max_aspect = {(int)(win.ratio * 1000), 1000}};
    g_x.XChangeProperty(g_x.d, id, XA_WM_CLASS, XA_STRING, 8, 0, (const u8*)class, sizeof class);
    g_x.XSetWMProtocols(g_x.d, id, take, ARRAY_LEN(take));
    g_x.XChangeProperty(g_x.d, id, x_atom("_NET_WM_WINDOW_TYPE"), XA_ATOM, 32, 0, (const u8*)&kind,
                        1);
    g_x.XChangeProperty(g_x.d, id, x_atom("_NET_WM_STATE"), XA_ATOM, 32, 0, (const u8*)above,
                        ARRAY_LEN(above));
    g_x.XChangeProperty(g_x.d, id, x_atom("_MOTIF_WM_HINTS"), x_atom("_MOTIF_WM_HINTS"), 32, 0,
                        (const u8*)motif, 5);
    g_x.XSetWMNormalHints(g_x.d, id, &h);
    g_x.XChangeProperty(g_x.d, id, x_atom("_NET_WM_NAME"), x_atom("UTF8_STRING"), 8, 0,
                        (const u8*)APP_NAME, (int)strlen(APP_NAME));
}

/**
 * Open the small window on X11.
 * @param r (Rect)
 * @return (bool)
 */
static bool x_open(Rect r) {
    XVisualInfo v;
    Pic* p = &win.x;
    f32 k  = scale_now();
    if (!g_x.d || !g_x.XMatchVisualInfo(g_x.d, g_x.screen, 24, 4, &v) || v.red_mask != 0xff0000)
        return false;
    p->visual              = v.visual;
    p->colormap            = g_x.XCreateColormap(g_x.d, g_x.root, p->visual, 0);
    XSetWindowAttributes a = {.colormap         = p->colormap,
                              .background_pixel = 0,
                              .event_mask       = ButtonPressMask | ButtonReleaseMask |
                                            PointerMotionMask | EnterWindowMask | LeaveWindowMask |
                                            ExposureMask | StructureNotifyMask};
    p->id = g_x.XCreateWindow(g_x.d, g_x.root, (int)lroundf(r.x * k), (int)lroundf(r.y * k),
                              (unsigned)MAX(1, (int)lroundf(r.w * k)),
                              (unsigned)MAX(1, (int)lroundf(r.h * k)), 0, 24, 1, p->visual,
                              CWBackPixel | CWColormap | CWEventMask, &a);
    if (!p->id)
        return false;
    x_introduce(p->id, r);
    p->gc = g_x.XCreateGC(g_x.d, p->id, 0, NULL);
    g_x.XSelectInput(g_x.d, p->id, a.event_mask);
    g_x.XMapWindow(g_x.d, p->id);
    g_x.XRaiseWindow(g_x.d, p->id);
    return true;
}

/**
 * Open the small window on Wayland; it is shown after the first configure.
 * @return (bool)
 */
static bool w_open(void) {
    Seat* q = &win.w;
    if (!g_wl.compositor || !g_wl.wm_base)
        return false;
    q->scale   = 1;
    q->surface = wire_make(WL_OTHER, q);
    q->xdg     = wire_make(WL_OTHER, q);
    q->top     = wire_make(WL_OTHER, q);
    wire_send(g_wl.compositor, 0, "n", q->surface);
    wire_send(g_wl.wm_base, 2, "no", q->xdg, q->surface);
    wire_send(q->xdg, 1, "n", q->top);
    wire_send(q->top, 3, "s", APP_ID);
    wire_send(q->top, 2, "s", APP_NAME);
    wire_send(q->top, 8, "ii", 180, 100);
    if (g_wl.decoration) {
        q->deco = wire_make(WL_OTHER, q);
        wire_send(g_wl.decoration, 1, "no", q->deco, q->top);
        wire_send(q->deco, 1, "u", 1u);
    }
    wire_send(q->surface, 6, "");
    wire_flush();
    return true;
}

/**
 * Destroy the X11 window.
 * @return (void)
 */
static void x_close(void) {
    Pic* p = &win.x;
    if (p->gc)
        g_x.XFreeGC(g_x.d, p->gc);
    if (p->id)
        g_x.XDestroyWindow(g_x.d, p->id);
    free(p->px);
    *p = (Pic){0};
    if (g_x.d)
        g_x.XFlush(g_x.d);
}

/**
 * Destroy the Wayland window.
 * @return (void)
 */
static void w_close(void) {
    Seat* q         = &win.w;
    const u32 all[] = {q->deco, q->top, q->xdg, q->surface};
    w_drop();
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (all[i]) {
            wire_send(all[i], 0, "");
            wire_forget(all[i]);
        }
    *q = (Seat){0};
    wire_flush();
}

/**
 * Open the small window; without a desktop window it stays shut.
 * @param r (Rect) its size, and its place on the screen if at_place
 * @param at_place (bool)
 * @return (void)
 */
void plat_pip_open(Rect r, bool at_place) {
    Rect all, fit;
    if (win.open || !g_screen || drive_asks())
        return;
    if (g_screen != &screen_x11 && g_screen != &screen_wayland)
        return;
    win.ratio = r.w / MAX(r.h, 1);
    screen_now(&all);
    fit       = pip_fit(r.w, win.ratio, (Rect){0, 0, all.w - 2 * EDGE, all.h - 2 * EDGE});
    win.place = (Rect){r.x, r.y, fit.w, fit.h};
    if (!at_place) {
        win.place.x = all.w - fit.w - EDGE;
        win.place.y = all.h - fit.h - EDGE;
    }
    win.open = g_screen == &screen_x11 ? x_open(win.place) : w_open();
    if (!win.open)
        return;
    placed();
    paint();
}

/**
 * Give the window the proportions of the picture.
 * @param ratio (f32) width by height
 * @return (void)
 */
void plat_pip_shape(f32 ratio) {
    Rect all, fit;
    if (!win.open || !(ratio > .05f && ratio < 20))
        return;
    win.ratio = ratio;
    screen_now(&all);
    fit         = pip_fit(win.place.w, ratio, (Rect){0, 0, all.w - 2 * EDGE, all.h - 2 * EDGE});
    win.place.w = fit.w;
    win.place.h = fit.h;
    snap();
    paint();
}

/**
 * Show a picture.
 * @param f (const MediaFrame*) stays alive until the next one is shown
 * @return (void)
 */
void plat_pip_frame(const MediaFrame* f) {
    UNUSED(f);
    paint();
}

/**
 * What lies over the picture has changed.
 * @return (void)
 */
void plat_pip_dirty(void) { paint(); }

/**
 * Close the small window.
 * @return (void)
 */
void plat_pip_close(void) {
    if (!win.open)
        return;
    win.open = false;
    if (win.x.id)
        x_close();
    if (win.w.surface)
        w_close();
    memset(&win, 0, sizeof win);
}

/**
 * Return when the buttons may have to go.
 * @return (f64)
 */
f64 pip_due(void) { return win.open && isfinite(win.hide_at) ? win.hide_at : INFINITY; }

/**
 * Hide the buttons when they have been still long enough.
 * @return (void)
 */
void pip_tick(void) {
    if (win.open && now_ms() >= win.hide_at)
        paint();
}

/**
 * Tell whether an X11 window is the small one.
 * @param id (Window)
 * @return (bool)
 */
bool pip_x11_ours(Window id) { return win.open && win.x.id && id == win.x.id; }

/**
 * Follow the place of the X11 window.
 * @return (void)
 */
static void x_follow(void) {
    int x = 0, y = 0;
    Window child;
    f32 k = scale_now();
    g_x.XTranslateCoordinates(g_x.d, win.x.id, g_x.root, 0, 0, &x, &y, &child);
    win.place.x = (f32)x / k;
    win.place.y = (f32)y / k;
    placed();
}

/**
 * Handle an event of the X11 small window.
 * @param e (const XEvent*)
 * @return (bool) true when it was for that window
 */
bool pip_x11_event(const XEvent* e) {
    f32 k, x, y;
    if (!pip_x11_ours(e->any.window))
        return false;
    k = scale_now();
    x = (f32)e->place.x / k;
    y = (f32)e->place.y / k;
    if (e->type == ButtonPress && e->place.code == 1)
        pointer(PIP_DOWN, x, y);
    else if (e->type == ButtonRelease && e->place.code == 1)
        pointer(PIP_UP, x, y);
    else if (e->type == MotionNotify)
        pointer(win.dragging ? PIP_DRAG : PIP_MOVE, x, y);
    else if (e->type == EnterNotify)
        pointer(PIP_MOVE, x, y);
    else if (e->type == LeaveNotify)
        pointer(PIP_LEAVE, x, y);
    else if (e->type == Expose)
        paint();
    else if (e->type == ConfigureNotify) {
        x_follow();
        sized((f32)e->configure.width / k, (f32)e->configure.height / k);
    } else if (e->type == ClientMessage && e->client.message_type == x_atom("WM_PROTOCOLS") &&
               (Atom_)e->client.data.l[0] == x_atom("WM_DELETE_WINDOW"))
        pip_press(PIP_CLOSE);
    return true;
}

/**
 * Handle an XInput event of the small window.
 * @param id (Window)
 * @param evtype (int)
 * @param x (f64) device pixels
 * @param y (f64)
 * @param detail (int)
 * @return (void)
 */
void pip_x11_xi(Window id, int evtype, f64 x, f64 y, int detail) {
    f32 k = scale_now();
    if (!pip_x11_ours(id))
        return;
    if (evtype == XI_ButtonPress && detail == 1)
        pointer(PIP_DOWN, (f32)x / k, (f32)y / k);
    else if (evtype == XI_ButtonRelease && detail == 1)
        pointer(PIP_UP, (f32)x / k, (f32)y / k);
    else if (evtype == XI_Motion)
        pointer(win.dragging ? PIP_DRAG : PIP_MOVE, (f32)x / k, (f32)y / k);
    else if (evtype == XI_Enter)
        pointer(PIP_MOVE, (f32)x / k, (f32)y / k);
    else if (evtype == XI_Leave)
        pointer(PIP_LEAVE, (f32)x / k, (f32)y / k);
}

/**
 * Tell whether a Wayland object belongs to the small window.
 * @param object (u32)
 * @return (bool)
 */
bool pip_wl_owns(u32 object) {
    const Seat* q = &win.w;
    return object && (object == q->surface || object == q->xdg || object == q->top ||
                      object == q->deco || object == q->buffer);
}

/**
 * Handle an event of a Wayland object of the small window.
 * @param m (WireMsg*)
 * @return (void)
 */
void pip_wl_event(WireMsg* m) {
    Seat* q = &win.w;
    if (m->object == q->top && m->op == 0) {
        int w = wire_i(m), h = wire_i(m);
        wire_array(m);
        if (w > 0 && h > 0)
            sized((f32)w, (f32)h);
    } else if (m->object == q->top && m->op == 1)
        pip_press(PIP_CLOSE);
    else if (m->object == q->xdg && m->op == 0) {
        q->serial = (int)wire_u(m);
        q->ready  = true;
        paint();
    } else if (m->object == q->buffer && m->op == 0)
        q->busy = false;
    else if (m->object == q->deco && m->op == 0)
        wire_u(m);
    else if (m->object == q->surface && (m->op == 0 || m->op == 1))
        wire_u(m);
    else if (m->object == q->surface && (m->op == 2 || m->op == 3)) {
        i32 scale = wire_i(m);
        if (m->op == 2 && scale > 0)
            q->scale = scale;
    }
}

/**
 * Tell whether the pointer is over the small window.
 * @param surface (u32)
 * @return (bool)
 */
bool pip_wl_over(u32 surface) { return win.open && surface && surface == win.w.surface; }

/**
 * Take what the pointer does on the Wayland small window.
 * @param what (PipMouse)
 * @param x (f32)
 * @param y (f32)
 * @param down (bool)
 * @return (void)
 */
void pip_wl_pointer(PipMouse what, f32 x, f32 y, bool down) {
    UNUSED(down);
    pointer(what, x, y);
}

#endif
