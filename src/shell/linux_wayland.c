#include "linux_wayland.h"
#include "linux_cursor.h"
#include "os.h"
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define NO_REPEAT (-1)

enum {
    STATE_MAXIMIZED = 1,
    STATE_FULLSCREEN,
    STATE_ACTIVATED = 4,
    STATE_TILED,
    STATE_TILED_LAST = 8
};

typedef struct Output {
    u32 id, name;
    int scale;
} Output;

WlGlobals g_wl;
u32 g_wl_serial;

static struct {
    u32 registry, pointer, keyboard, touch, shape, pinch, swipe;
    u32 sync;
    VEC(Output) outputs;
    bool lost;
    u32 enter_serial, over;
    f32 x, y;
    f32 dx, dy;
    f32 step_x, step_y;
    bool fingers, stopped, scrolled;
    u32 time;
    bool taken;
    int shown;
    u32 cursor;
    Shared cursor_mem;
    u32 focus;
    int held;
    f64 again;
    int rate, delay;
    i32 finger;
    u32 touched;
    f32 tx, ty, sx, sy;
    bool panning;
    f32 swiped;
    u32 locked, relative;
    PWin* hold;
    int lock_state;
} wl = {.held = NO_REPEAT, .rate = 25, .delay = 400, .shown = -1, .finger = -1};

static bool hold_pointer(PWin* p, bool on);
static void locked_event(WireMsg* m);
static void relative_event(WireMsg* m);
static bool pump(void);

/**
 * Find the window of a surface.
 * @param surface (u32)
 * @return (PWin*) or NULL
 */
PWin* wl_window(u32 surface) { return wire_kind(surface) == WL_SURFACE ? wire_on(surface) : NULL; }

/**
 * Make a picture that the server can read.
 * @param w (int)
 * @param h (int)
 * @param format (u32)
 * @param kind (WlKind) of the buffer
 * @param on (void*) what the buffer belongs to
 * @param out (Shared*)
 * @return (bool)
 */
bool wl_get_shared(int w, int h, u32 format, WlKind kind, void* on, Shared* out) {
    size_t n = (size_t)w * (size_t)h * 4;
    int fd   = (int)syscall(SYS_memfd_create, "picture", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return false;
    void* p = MAP_FAILED;
    if (n <= INT32_MAX && ftruncate(fd, (off_t)n) == 0)
        p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        close(fd);
        return false;
    }
    u32 pool    = wire_make(WL_OTHER, NULL);
    out->p      = p;
    out->n      = n;
    out->buffer = wire_make(kind, on);
    wire_send(g_wl.shm, 0, "nhi", pool, fd, (i32)n);
    wire_send(pool, 0, "niiiiu", out->buffer, 0, w, h, w * 4, format);
    wire_send(pool, 1, "");
    wire_forget(pool);
    close(fd);
    return true;
}

/**
 * Give shared memory back.
 * @param s (Shared*)
 * @return (void)
 */
void wl_give_back(Shared* s) {
    if (s->buffer) {
        wire_send(s->buffer, 0, "");
        wire_forget(s->buffer);
        munmap(s->p, s->n);
    }
    *s = (Shared){0};
}

/**
 * Tell what scale the server wants a window to be drawn at, and have it drawn so.
 * @param p (PWin*)
 * @return (void)
 */
static void tell_size(PWin* p) {
    WlWin* q = p->on;
    f32 dpr  = CLAMP(q->dpr > 0 ? q->dpr : (f32)q->buffer_scale, .5f, 8);
    in_push((InEvent){.kind = IN_SIZE,
                      .win  = p->id,
                      .x    = q->w > 0 ? (f32)q->w : p->frame.w,
                      .y    = q->h > 0 ? (f32)q->h : p->frame.h,
                      .dx   = dpr,
                      .code = p->serial});
}

/**
 * Create a window; it is shown with its first picture, after the server has answered.
 * @param p (PWin*)
 * @param frame (const Rect*) its size counts, its place is for the server to choose
 * @return (void)
 */
static void open_window(PWin* p, const Rect* frame) {
    WlWin* q        = xcalloc(1, sizeof *q);
    p->on           = q;
    q->buffer_scale = 1;
    for (size_t i = 0; i < wl.outputs.n; i++)
        q->buffer_scale = MAX(q->buffer_scale, wl.outputs.p[i].scale);
    q->surface  = wire_make(WL_SURFACE, p);
    q->xdg      = wire_make(WL_XDG_SURFACE, p);
    q->toplevel = wire_make(WL_TOPLEVEL, p);
    wire_send(g_wl.compositor, 0, "n", q->surface);
    wire_send(g_wl.wm_base, 2, "no", q->xdg, q->surface);
    wire_send(q->xdg, 1, "n", q->toplevel);
    wire_send(q->toplevel, 3, "s", APP_ID);
    wire_send(q->toplevel, 2, "s", APP_NAME);
    wire_send(q->toplevel, 8, "ii", 420, 240);
    if (g_wl.decoration) {
        q->decoration = wire_make(WL_DECORATION, p);
        wire_send(g_wl.decoration, 1, "no", q->decoration, q->toplevel);
        wire_send(q->decoration, 1, "u", 2u);
    }
    if (g_wl.scale && g_wl.viewporter) {
        q->scale    = wire_make(WL_SCALE, p);
        q->viewport = wire_make(WL_OTHER, NULL);
        wire_send(g_wl.scale, 1, "no", q->scale, q->surface);
        wire_send(g_wl.viewporter, 1, "no", q->viewport, q->surface);
    }
    if (g_wl.exporter) {
        q->exported = wire_make(WL_EXPORTED, p);
        wire_send(g_wl.exporter, 1, "no", q->exported, q->surface);
    }
    const char* token = getenv("XDG_ACTIVATION_TOKEN");
    wire_send(q->surface, 6, "");
    if (token && g_wl.activation) {
        wire_send(g_wl.activation, 2, "so", token, q->surface);
        unsetenv("XDG_ACTIVATION_TOKEN");
    }
    p->w->dpr = (f32)q->buffer_scale;
    if (g_wl.out_w > 0 && g_wl.out_h > 0) {
        const f32 k = (f32)q->buffer_scale;
        p->frame.w  = MIN(p->frame.w, (f32)g_wl.out_w / k * (frame ? 1 : .9f));
        p->frame.h  = MIN(p->frame.h, (f32)g_wl.out_h / k * (frame ? 1 : .88f));
    }
}

/**
 * Destroy a window.
 * @param p (PWin*)
 * @return (void)
 */
static void close_window(PWin* p) {
    WlWin* q = p->on;
    if (!q)
        return;
    for (int i = 0; i < FRAMES; i++) {
        if (p->frames[i].on)
            wl_give_back(p->frames[i].on);
        free(p->frames[i].on);
        p->frames[i] = (Frame){0};
    }
    shadow_drop(q);
    const u32 all[] = {q->exported, q->decoration, q->scale,  q->viewport,
                       q->toplevel, q->xdg,        q->surface};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (all[i]) {
            wire_send(all[i], 0, "");
            wire_forget(all[i]);
        }
    if (wl.over == q->surface)
        wl.over = 0;
    if (wl.hold == p)
        hold_pointer(p, false);
    if (wl.focus == q->surface) {
        wl.focus = 0;
        wl.held  = NO_REPEAT;
    }
    free(q);
    p->on = NULL;
    wire_flush();
}

/**
 * Set the title of a window.
 * @param p (PWin*)
 * @param title (const char*)
 * @return (void)
 */
static void set_title(PWin* p, const char* title) {
    wire_send(((WlWin*)p->on)->toplevel, 2, "s", title);
}

/**
 * Find a picture that the server is not reading, of the size of the window.
 * @param p (PWin*)
 * @param w (int)
 * @param h (int)
 * @return (Frame*) NULL while all are busy
 */
static Frame* free_frame(PWin* p, int w, int h) {
    Frame* f = NULL;
    for (int i = 0; i < FRAMES; i++) {
        Frame* k = &p->frames[i];
        if (k->busy)
            continue;
        if (k->s.px && k->s.w == w && k->s.h == h)
            return k;
        f = f && !f->s.px ? f : k;
    }
    if (!f)
        return NULL;
    if (!f->on)
        f->on = xcalloc(1, sizeof(Shared));
    wl_give_back(f->on);
    f->s      = (Surface){0};
    f->stale  = (Rect){0, 0, p->w->w, p->w->h};
    Shared* s = f->on;
    if (!wl_get_shared(w, h, WL_FORMAT_XRGB, WL_BUFFER, f, s))
        return NULL;
    f->s = (Surface){.px = s->p, .w = w, .h = h, .stride = w};
    return f;
}

/**
 * Show a picture.
 * @param p (PWin*)
 * @param f (Frame*)
 * @param damage (Rect) device pixels
 * @return (void)
 */
static void show(PWin* p, Frame* f, Rect damage) {
    WlWin* q = p->on;
    if (q->acked != p->serial) {
        wire_send(q->xdg, 4, "u", (u32)p->serial);
        wire_send(q->xdg, 3, "iiii", 0, 0, (i32)lroundf(p->w->w), (i32)lroundf(p->w->h));
        q->acked = p->serial;
    }
    shadow_fit(p);
    if (q->viewport)
        wire_send(q->viewport, 2, "ii", (i32)lroundf(p->w->w), (i32)lroundf(p->w->h));
    else
        wire_send(q->surface, 8, "i", (i32)lroundf(p->w->dpr));
    wire_send(q->surface, 1, "oii", ((Shared*)f->on)->buffer, 0, 0);
    wire_send(q->surface, 9, "iiii", (i32)damage.x, (i32)damage.y, (i32)damage.w, (i32)damage.h);
    wire_send(q->surface, 3, "n", wire_make(WL_FRAME, (void*)(uintptr_t)p->id));
    wire_send(q->surface, 6, "");
    f->busy  = true;
    p->waits = true;
}

/**
 * Follow the size and the state that the server gives a window; the size counts from the event of
 * its xdg_surface on.
 * @param p (PWin*)
 * @param m (WireMsg*)
 * @return (void)
 */
static void toplevel_event(PWin* p, WireMsg* m) {
    WlWin* q = p->on;
    if (m->op == 1)
        in_push((InEvent){.kind = IN_CLOSE, .win = p->id});
    if (m->op != 0)
        return;
    int w = wire_i(m), h = wire_i(m);
    Str states = wire_array(m);
    q->w       = CLAMP(w, 0, 16384);
    q->h       = CLAMP(h, 0, 16384);
    q->full = q->maximized = q->active = q->tiled = false;
    for (size_t i = 0; i + 4 <= states.n; i += 4) {
        u32 s;
        memcpy(&s, states.p + i, 4);
        q->full |= s == STATE_FULLSCREEN;
        q->maximized |= s == STATE_MAXIMIZED;
        q->active |= s == STATE_ACTIVATED;
        q->tiled |= s >= STATE_TILED && s <= STATE_TILED_LAST;
    }
}

/**
 * Take over a whole new state of a window.
 * @param p (PWin*)
 * @param serial (u32)
 * @return (void)
 */
static void configured(PWin* p, u32 serial) {
    WlWin* q  = p->on;
    p->serial = (int)serial;
    if (pwin_state(p, q->maximized, q->full, q->tiled) && !q->w && !q->h) {
        q->w = (int)p->loose.w;
        q->h = (int)p->loose.h;
    }
    tell_size(p);
}

/**
 * Follow the scale of a window.
 * @param p (PWin*)
 * @param scale (f32)
 * @param fine (bool) it may have a fraction
 * @return (void)
 */
static void scaled(PWin* p, f32 scale, bool fine) {
    WlWin* q = p->on;
    if (fine)
        q->dpr = scale;
    else
        q->buffer_scale = MAX(1, (int)scale);
    if (p->ready)
        tell_size(p);
}

/**
 * Move a window with the pointer.
 * @param p (PWin*)
 * @return (void)
 */
static void drag_window(PWin* p) {
    if (g_wl_serial)
        wire_send(((WlWin*)p->on)->toplevel, 5, "ou", g_wl.seat, g_wl_serial);
}

/**
 * Resize a window with the pointer.
 * @param p (PWin*)
 * @param edges (int) BORDER_ bits, which are those of the protocol
 * @return (void)
 */
static void resize_window(PWin* p, int edges) {
    wire_send(((WlWin*)p->on)->toplevel, 6, "ouu", g_wl.seat, g_wl_serial, (u32)edges);
}

/**
 * Change the state of a window.
 * @param p (PWin*)
 * @param s (WinState)
 * @param on (bool)
 * @return (void)
 */
static void set_state(PWin* p, WinState s, bool on) {
    u32 top = ((WlWin*)p->on)->toplevel;
    if (s == WS_MINIMIZE)
        wire_send(top, 13, "");
    else if (s == WS_MAXIMIZE)
        wire_send(top, on ? 9 : 10, "");
    else if (s == WS_FULLSCREEN && on)
        wire_send(top, 11, "o", 0u);
    else if (s == WS_FULLSCREEN)
        wire_send(top, 12, "");
    else if (g_wl.activation && getenv("XDG_ACTIVATION_TOKEN")) {
        wire_send(g_wl.activation, 2, "so", getenv("XDG_ACTIVATION_TOKEN"),
                  ((WlWin*)p->on)->surface);
        unsetenv("XDG_ACTIVATION_TOKEN");
    } else if (g_wl.activation) {
        u32 token = wire_make(WL_ACTIVATION_TOKEN, (void*)(uintptr_t)p->id);
        wire_send(g_wl.activation, 1, "n", token);
        if (g_wl_serial)
            wire_send(token, 0, "uo", g_wl_serial, g_wl.seat);
        wire_send(token, 3, "");
    }
}

/**
 * Give the pointer a shape: by its number, or with a picture of the theme.
 * @param css (int) a CUR_ value
 * @return (void)
 */
static void set_cursor(int css) {
    CursorPic pic;
    const PWin* p = wl_window(wl.over);
    if (!wl.pointer || !p)
        return;
    if (wl.hold)
        css = CUR_NONE;
    if (css == wl.shown)
        return;
    wl.shown = css;
    if (css == CUR_NONE) {
        wire_send(wl.pointer, 0, "uoii", wl.enter_serial, 0u, 0, 0);
        return;
    }
    if (wl.shape) {
        wire_send(wl.shape, 1, "uu", wl.enter_serial, css >= CUR_CONTEXT_MENU ? (u32)css - 1 : 1u);
        return;
    }
    int scale = MAX(1, (int)ceilf(p->w->dpr)), size = cursor_size() * scale;
    if (!cursor_load(css, size, &pic))
        return;
    int w = (pic.w + scale - 1) / scale * scale, h = (pic.h + scale - 1) / scale * scale;
    wl_give_back(&wl.cursor_mem);
    if (wl_get_shared(w, h, WL_FORMAT_ARGB, WL_CURSOR_BUFFER, NULL, &wl.cursor_mem)) {
        for (int y = 0; y < pic.h; y++)
            memcpy((u32*)wl.cursor_mem.p + (size_t)y * (size_t)w,
                   pic.px + (size_t)y * (size_t)pic.w, (size_t)pic.w * 4);
        if (!wl.cursor) {
            wl.cursor = wire_make(WL_OTHER, NULL);
            wire_send(g_wl.compositor, 0, "n", wl.cursor);
        }
        wire_send(wl.cursor, 8, "i", scale);
        wire_send(wl.cursor, 1, "oii", wl.cursor_mem.buffer, 0, 0);
        wire_send(wl.cursor, 9, "iiii", 0, 0, w, h);
        wire_send(wl.cursor, 6, "");
        wire_send(wl.pointer, 0, "uoii", wl.enter_serial, wl.cursor, pic.x / scale, pic.y / scale);
    }
    free(pic.px);
}

/**
 * Take a new cursor for a window.
 * @param p (PWin*)
 * @param css (int)
 * @return (void)
 */
static void window_cursor(PWin* p, int css) {
    if (((WlWin*)p->on)->surface == wl.over)
        set_cursor(css);
}

/**
 * Queue an event of the pointer where it is.
 * @param e (InEvent)
 * @return (void)
 */
static void push_pointer(InEvent e) {
    const PWin* p = wl_window(wl.over);
    if (!p)
        return;
    e.win = p->id;
    e.x   = wl.x;
    e.y   = wl.y;
    e.m   = xkb_held();
    e.t   = wl.time;
    in_push(e);
}

/**
 * Return the number of a button in the DOM.
 * @param code (u32) of evdev, BTN_LEFT and so on
 * @return (int)
 */
static int button_of(u32 code) {
    static const int dom[] = {0, 2, 1, 3, 4, 4, 3};
    return code >= 0x110 && code < 0x110 + ARRAY_LEN(dom) ? dom[code - 0x110] : 0;
}

/**
 * Queue what the wheel or the fingers did in a frame of events.
 * @return (void)
 */
static void scroll_frame(void) {
    if (wl.scrolled) {
        bool steps = wl.step_x != 0 || wl.step_y != 0;
        if (!steps && !wl.fingers) {
            wl.step_x = wl.dx / 10;
            wl.step_y = wl.dy / 10;
            steps     = true;
        }
        push_pointer((InEvent){.kind = steps ? IN_WHEEL : IN_PAN,
                               .dx   = steps ? wl.step_x : wl.dx,
                               .dy   = steps ? wl.step_y : wl.dy});
    }
    if (wl.stopped && wl.fingers)
        push_pointer((InEvent){.kind = IN_PAN_END});
    wl.dx = wl.dy = wl.step_x = wl.step_y = 0;
    wl.scrolled = wl.stopped = false;
}

/**
 * Follow the wheel or fingers on a touchpad.
 * @param m (WireMsg*)
 * @return (void)
 */
static void axis_event(WireMsg* m) {
    if (m->op == 4) {
        wl.time     = wire_u(m);
        u32 axis    = wire_u(m);
        f32 v       = wire_f(m);
        wl.scrolled = true;
        *(axis ? &wl.dx : &wl.dy) += v;
        if (g_wl.seat_v < 5)
            scroll_frame();
    } else if (m->op == 6) {
        u32 source = wire_u(m);
        wl.fingers = source == 1 || source == 2;
    } else if (m->op == 7) {
        wl.time    = wire_u(m);
        wl.stopped = true;
    } else if (m->op == 8 || m->op == 9) {
        u32 axis = wire_u(m);
        f32 v    = (f32)wire_i(m) / (m->op == 9 ? 120 : 1);
        *(axis ? &wl.step_x : &wl.step_y) += v;
    } else if (m->op == 5)
        scroll_frame();
}

/**
 * Follow the pointer.
 * @param m (WireMsg*)
 * @return (void)
 */
static void pointer_event(WireMsg* m) {
    if (m->op == 0) {
        wl.enter_serial = wire_u(m);
        wl.over         = wire_u(m);
        wl.x            = wire_f(m);
        wl.y            = wire_f(m);
        wl.shown        = -1;
        PWin* p         = wl_window(wl.over);
        if (pip_wl_over(wl.over))
            pip_wl_pointer(PIP_MOVE, wl.x, wl.y, false);
        else {
            if (p)
                set_cursor(MAX(p->w->cursor, CUR_DEFAULT));
            push_pointer((InEvent){.kind = IN_MOVE});
        }
    } else if (m->op == 1) {
        if (pip_wl_over(wl.over))
            pip_wl_pointer(PIP_LEAVE, wl.x, wl.y, false);
        else
            push_pointer((InEvent){.kind = IN_LEAVE});
        wl.over = 0;
    } else if (m->op == 2) {
        wl.time = wire_u(m);
        wl.x    = wire_f(m);
        wl.y    = wire_f(m);
        if (wl.hold)
            return;
        if (pip_wl_over(wl.over))
            pip_wl_pointer(PIP_DRAG, wl.x, wl.y, false);
        else
            push_pointer((InEvent){.kind = IN_MOVE});
    } else if (m->op == 3) {
        u32 serial = wire_u(m);
        wl.time    = wire_u(m);
        u32 code   = wire_u(m);
        bool down  = wire_u(m);
        if (down)
            g_wl_serial = serial;
        if (pip_wl_over(wl.over)) {
            if (button_of(code) == 0)
                pip_wl_pointer(down ? PIP_DOWN : PIP_UP, wl.x, wl.y, down);
        } else
            push_pointer((InEvent){.kind = IN_BUTTON, .code = button_of(code), .down = down});
    } else
        axis_event(m);
}

/**
 * Follow a pinch or a swipe on a touchpad; a swipe of three fingers goes back or forward.
 * @param m (WireMsg*)
 * @param pinch (bool)
 * @return (void)
 */
static void gesture_event(WireMsg* m, bool pinch) {
    if (m->op == 0) {
        wire_u(m);
        wire_u(m);
        wire_u(m);
        wl.swiped = wire_u(m) == 3 ? 0 : NAN;
    } else if (m->op == 1) {
        wire_u(m);
        wl.swiped += wire_f(m);
        wire_f(m);
        if (pinch)
            push_pointer((InEvent){.kind = IN_PINCH, .dx = wire_f(m)});
    } else if (pinch)
        push_pointer((InEvent){.kind = IN_PINCH_END});
    else if (fabsf(wl.swiped) > 120)
        in_push((InEvent){.kind = IN_COMMAND, .code = wl.swiped > 0 ? CMD_BACK : CMD_FORWARD});
}

/**
 * Tell the page of one Wayland finger.
 * @param p (const PWin*)
 * @param phase (int) TOUCH_
 * @param id (int)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void touch_page(const PWin* p, int phase, int id, f32 x, f32 y) {
    wl.taken |= win_touch(((PWin*)p)->w, phase, id, x, y,
                          &(TouchInfo){.n = 1, .p[0] = {.id = id, .x = x, .y = y}});
}

/**
 * End the first finger: pan on, or click if it never moved and the page did not take it.
 * @param p (const PWin*)
 * @param e (InEvent*)
 * @param op (u32)
 * @return (void)
 */
static void touch_up(const PWin* p, InEvent* e, u32 op) {
    wl.finger = -1;
    e->kind   = wl.panning ? IN_PAN_END : IN_MOVE;
    if (!wl.taken)
        in_push(*e);
    for (int i = 0; i < 2 && !wl.panning && !wl.taken && op == 1; i++) {
        e->kind = IN_BUTTON;
        e->down = i == 0;
        in_push(*e);
    }
    wl.taken = false;
}

/**
 * Take the first finger on the small window as a press, a drag or a release.
 * @param m (WireMsg*)
 * @param surface (u32)
 * @param id (i32)
 * @return (bool) true when the small window took it
 */
static bool touch_pip(WireMsg* m, u32 surface, i32 id) {
    if (!pip_wl_over(surface))
        return false;
    if (m->op == 0) {
        wl.finger  = id;
        wl.touched = surface;
        wl.sx = wl.tx = wire_f(m);
        wl.sy = wl.ty = wire_f(m);
        pip_wl_touch(TOUCH_START, wl.sx, wl.sy);
        return true;
    }
    if (m->op == 3)
        return true;
    if (wl.finger != id && m->op != 4)
        return true;
    if (m->op == 2) {
        wl.tx = wire_f(m);
        wl.ty = wire_f(m);
        pip_wl_touch(TOUCH_MOVE, wl.tx, wl.ty);
        return true;
    }
    pip_wl_touch(m->op == 4 ? TOUCH_CANCEL : TOUCH_END, wl.tx, wl.ty);
    wl.finger = -1;
    return true;
}

/**
 * Follow the first finger on a touch screen: it scrolls, or clicks when it has not moved.
 * @param m (WireMsg*)
 * @return (void)
 */
static void touch_event(WireMsg* m) {
    u32 serial = m->op <= 1 ? wire_u(m) : 0, time = m->op <= 2 ? wire_u(m) : 0;
    u32 surface   = m->op == 0 ? wire_u(m) : wl.touched;
    i32 id        = m->op <= 2 ? wire_i(m) : 0;
    const PWin* p = wl_window(surface);
    if (m->op == 0)
        g_wl_serial = serial;
    if (touch_pip(m, surface, id))
        return;
    if (m->op == 3 || !p || (wl.finger != (m->op == 0 ? -1 : id) && m->op != 4))
        return;
    InEvent e = {.win = p->id, .t = time, .x = wl.sx, .y = wl.sy};
    f32 x = m->op == 1 ? wl.tx : wire_f(m), y = m->op == 1 ? wl.ty : wire_f(m);
    int phase = TOUCH_END;
    if (m->op == 0)
        phase = TOUCH_START;
    else if (m->op == 2)
        phase = TOUCH_MOVE;
    else if (m->op == 4)
        phase = TOUCH_CANCEL;
    if (m->op == 0) {
        g_wl_serial = serial;
        wl.finger   = id;
        wl.touched  = surface;
        wl.sx = wl.tx = x;
        wl.sy = wl.ty = y;
        wl.panning = wl.taken = false;
    }
    touch_page(p, phase, id, x, y);
    if (m->op == 2) {
        wl.panning |= hypotf(x - wl.sx, y - wl.sy) > 8;
        if (wl.panning && !wl.taken)
            in_push((InEvent){.kind = IN_PAN,
                              .win  = p->id,
                              .t    = time,
                              .x    = wl.sx,
                              .y    = wl.sy,
                              .dx   = wl.tx - x,
                              .dy   = wl.ty - y});
        if (wl.panning) {
            wl.tx = x;
            wl.ty = y;
        }
        return;
    }
    if (m->op != 0)
        touch_up(p, &e, m->op);
}

/**
 * Queue a press or release of a key.
 * @param key (int) evdev
 * @param down (bool)
 * @param repeat (bool)
 * @return (void)
 */
static void push_key(int key, bool down, bool repeat) {
    const PWin* p = wl_window(wl.focus);
    Buf text      = {0};
    if (!p)
        return;
    InEvent e = {
        .kind = IN_KEY, .win = p->id, .code = key, .down = down, .repeat = repeat, .m = xkb_held()};
    xkb_type(key, down, &text, e.plain);
    e.level3 = xkb_level3(key);
    e.text   = text.p;
    in_push(e);
}

/**
 * Take over the keymap that the server sends.
 * @param m (WireMsg*)
 * @return (void)
 */
static void read_keymap(WireMsg* m) {
    u32 format = wire_u(m);
    int fd     = wire_take_fd();
    u32 n      = wire_u(m);
    if (format == 1 && fd >= 0 && n && n < 16 << 20) {
        void* p = mmap(NULL, n, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) {
            xkb_keymap(p, n);
            munmap(p, n);
        }
    }
    if (fd >= 0)
        close(fd);
}

/**
 * Follow the keyboard.
 * @param m (WireMsg*)
 * @return (void)
 */
static void keyboard_event(WireMsg* m) {
    if (m->op == 0)
        read_keymap(m);
    else if (m->op == 1 || m->op == 2) {
        g_wl_serial   = wire_u(m);
        u32 surface   = wire_u(m);
        const PWin* p = wl_window(surface);
        wl.focus      = m->op == 1 ? surface : 0;
        wl.held       = NO_REPEAT;
        if (p)
            in_push((InEvent){.kind = IN_FOCUS, .win = p->id, .down = m->op == 1});
    } else if (m->op == 3) {
        u32 serial = wire_u(m);
        wire_u(m);
        int key   = (int)wire_u(m);
        bool down = wire_u(m) == 1;
        if (down)
            g_wl_serial = serial;
        push_key(key, down, false);
        if (down && xkb_repeats(key) && wl.rate > 0) {
            wl.held  = key;
            wl.again = now_ms() + wl.delay;
        } else if (!down && key == wl.held)
            wl.held = NO_REPEAT;
    } else if (m->op == 4) {
        wire_u(m);
        u32 a = wire_u(m), b = wire_u(m), c = wire_u(m), group = wire_u(m);
        xkb_mods(a, b, c, group);
        in_push((InEvent){.kind = IN_MODS, .m = xkb_held()});
    } else if (m->op == 5) {
        wl.rate  = CLAMP(wire_i(m), 0, 200);
        wl.delay = CLAMP(wire_i(m), 50, 5000);
    }
}

/**
 * Press the held key again when it is time.
 * @return (void)
 */
static void repeat_key(void) {
    f64 now = now_ms();
    if (wl.held == NO_REPEAT || now < wl.again)
        return;
    push_key(wl.held, true, true);
    wl.again = MAX(wl.again + 1000. / wl.rate, now);
}

/**
 * Make or drop the devices of the seat.
 * @param caps (u32) pointer 1, keyboard 2, touch 4
 * @return (void)
 */
static void seat_event(u32 caps) {
    if (caps & 1 && !wl.pointer) {
        wl.pointer = wire_make(WL_POINTER, NULL);
        wire_send(g_wl.seat, 0, "n", wl.pointer);
        if (g_wl.cursor_shape) {
            wl.shape = wire_make(WL_OTHER, NULL);
            wire_send(g_wl.cursor_shape, 1, "no", wl.shape, wl.pointer);
        }
        if (g_wl.gestures) {
            wl.swipe = wire_make(WL_SWIPE, NULL);
            wl.pinch = wire_make(WL_PINCH, NULL);
            wire_send(g_wl.gestures, 0, "no", wl.swipe, wl.pointer);
            wire_send(g_wl.gestures, 1, "no", wl.pinch, wl.pointer);
        }
    }
    if (caps & 2 && !wl.keyboard) {
        wl.keyboard = wire_make(WL_KEYBOARD, NULL);
        wire_send(g_wl.seat, 1, "n", wl.keyboard);
    }
    if (caps & 4 && !wl.touch) {
        wl.touch = wire_make(WL_TOUCH, NULL);
        wire_send(g_wl.seat, 2, "n", wl.touch);
    }
}

/**
 * Bind a global object of the server.
 * @param name (u32) its number in the registry
 * @param what (const char*) its interface
 * @param version (int) that the server has
 * @param most (int) that we know
 * @param kind (WlKind)
 * @return (u32)
 */
static u32 bind(u32 name, const char* what, int version, int most, WlKind kind) {
    u32 id = wire_make(kind, NULL);
    wire_send(wl.registry, 0, "usun", name, what, (u32)MIN(version, most), id);
    return id;
}

/**
 * Take the global objects that we use.
 * @param m (WireMsg*)
 * @return (void)
 */
static void registry_event(WireMsg* m) {
    static const struct {
        const char* name;
        u32* id;
        int most, *version;
        WlKind kind;
    } known[] = {
        {"wl_compositor", &g_wl.compositor, 6, &g_wl.compositor_v, WL_OTHER},
        {"wl_subcompositor", &g_wl.subcompositor, 1, NULL, WL_OTHER},
        {"wl_shm", &g_wl.shm, 1, NULL, WL_OTHER},
        {"wl_seat", &g_wl.seat, 8, &g_wl.seat_v, WL_SEAT},
        {"xdg_wm_base", &g_wl.wm_base, 3, NULL, WL_WM_BASE},
        {"zxdg_decoration_manager_v1", &g_wl.decoration, 1, NULL, WL_OTHER},
        {"wp_fractional_scale_manager_v1", &g_wl.scale, 1, NULL, WL_OTHER},
        {"wp_viewporter", &g_wl.viewporter, 1, NULL, WL_OTHER},
        {"wl_data_device_manager", &g_wl.data, 3, &g_wl.data_v, WL_OTHER},
        {"zwp_primary_selection_device_manager_v1", &g_wl.primary, 1, NULL, WL_OTHER},
        {"zwp_text_input_manager_v3", &g_wl.text_input, 1, NULL, WL_OTHER},
        {"wp_cursor_shape_manager_v1", &g_wl.cursor_shape, 1, NULL, WL_OTHER},
        {"zwp_pointer_gestures_v1", &g_wl.gestures, 1, NULL, WL_OTHER},
        {"xdg_system_bell_v1", &g_wl.bell, 1, NULL, WL_OTHER},
        {"xdg_activation_v1", &g_wl.activation, 1, NULL, WL_OTHER},
        {"zxdg_exporter_v2", &g_wl.exporter, 1, NULL, WL_OTHER},
        {"zwlr_layer_shell_v1", &g_wl.layer_shell, 1, NULL, WL_OTHER},
        {"zwp_pointer_constraints_v1", &g_wl.constraints, 1, NULL, WL_OTHER},
        {"zwp_relative_pointer_manager_v1", &g_wl.relative, 1, NULL, WL_OTHER},
    };

    u32 name = wire_u(m);
    if (m->op == 1) {
        for (size_t i = 0; i < wl.outputs.n; i++)
            if (wl.outputs.p[i].name == name)
                vec_remove(&wl.outputs, i);
        return;
    }
    Str what    = wire_s(m);
    int version = wire_i(m);
    if (str_eq(what, S("wl_output")))
        vec_push(&wl.outputs, (Output){bind(name, "wl_output", version, 2, WL_OUTPUT), name, 1});
    for (size_t i = 0; i < ARRAY_LEN(known); i++) {
        if (*known[i].id || !str_eq(what, str_c(known[i].name)))
            continue;
        *known[i].id = bind(name, known[i].name, version, known[i].most, known[i].kind);
        if (known[i].version)
            *known[i].version = MIN(version, known[i].most);
    }
}

/**
 * Handle an event of a window's own objects.
 * @param m (WireMsg*)
 * @param kind (WlKind)
 * @param p (PWin*)
 * @return (void)
 */
static void window_event(WireMsg* m, WlKind kind, PWin* p) {
    WlWin* q = p->on;
    if (!q)
        return;
    if (kind == WL_TOPLEVEL)
        toplevel_event(p, m);
    else if (kind == WL_XDG_SURFACE)
        configured(p, wire_u(m));
    else if (kind == WL_DECORATION) {
        bool framed = wire_u(m) == 2;
        if (framed != p->w->framed) {
            p->w->framed = framed;
            win_resize(p->w, p->w->w, p->w->h, p->w->dpr);
        }
    } else if (kind == WL_SCALE)
        scaled(p, (f32)wire_u(m) / 120, true);
    else if (kind == WL_SURFACE && m->op == 2)
        scaled(p, (f32)wire_i(m), false);
    else if (kind == WL_SURFACE && m->op == 0 && g_wl.compositor_v < 6) {
        u32 output = wire_u(m);
        for (size_t i = 0; i < wl.outputs.n; i++)
            if (wl.outputs.p[i].id == output && q->buffer_scale != wl.outputs.p[i].scale)
                scaled(p, (f32)wl.outputs.p[i].scale, false);
    } else if (kind == WL_EXPORTED) {
        Str s = wire_s(m);
        snprintf(q->handle, sizeof q->handle, "wayland:" STR_FMT, STR_ARG(s));
    }
}

/**
 * Handle an event of the server itself or of a small object.
 * @param m (WireMsg*)
 * @param kind (WlKind)
 * @return (void)
 */
static void plain_event(WireMsg* m, WlKind kind) {
    if (kind == WL_DISPLAY && m->op == 0) {
        u32 object = wire_u(m), code = wire_u(m);
        Str text = wire_s(m);
        LOGE("wayland", "error %u of object %u (%d): " STR_FMT, code, object, wire_kind(object),
             STR_ARG(text));
        wl.lost = true;
    } else if (kind == WL_DISPLAY)
        wire_deleted(wire_u(m));
    else if (kind == WL_REGISTRY)
        registry_event(m);
    else if (kind == WL_SYNC)
        wl.sync = 0;
    else if (kind == WL_WM_BASE)
        wire_send(g_wl.wm_base, 3, "u", wire_u(m));
    else if (kind == WL_SEAT && m->op == 0)
        seat_event(wire_u(m));
    else if (kind == WL_OUTPUT && m->op == 1) {
        u32 flags = wire_u(m);
        i32 w = wire_i(m), h = wire_i(m);
        wire_i(m);
        if (flags & 1) {
            g_wl.out_w = MAX(g_wl.out_w, w);
            g_wl.out_h = MAX(g_wl.out_h, h);
        }
    } else if (kind == WL_OUTPUT && m->op == 3) {
        for (size_t i = 0; i < wl.outputs.n; i++)
            if (wl.outputs.p[i].id == m->object)
                wl.outputs.p[i].scale = MAX(1, wire_i(m));
    } else if (kind == WL_BUFFER) {
        Frame* f = wire_on(m->object);
        f->busy  = false;
    } else if (kind == WL_FRAME) {
        PWin* p = pwin_find((long)(uintptr_t)wire_on(m->object));
        wire_forget(m->object);
        if (p) {
            p->waits = false;
            p->paced = true;
        }
    } else if (kind == WL_ACTIVATION_TOKEN) {
        const PWin* p = pwin_find((long)(uintptr_t)wire_on(m->object));
        char* token   = str_dupz(wire_s(m));
        if (p)
            wire_send(g_wl.activation, 2, "so", token, ((WlWin*)p->on)->surface);
        free(token);
        wire_send(m->object, 4, "");
        wire_forget(m->object);
    }
}

/**
 * Drop the lock and the relative pointer, and show the cursor again.
 * @return (void)
 */
static void drop_hold(void) {
    PWin* p = wl.hold;
    if (wl.locked) {
        wire_send(wl.locked, 0, "");
        wire_forget(wl.locked);
        wl.locked = 0;
    }
    if (wl.relative) {
        wire_send(wl.relative, 0, "");
        wire_forget(wl.relative);
        wl.relative = 0;
    }
    wl.hold       = NULL;
    wl.lock_state = 0;
    if (p && wl.over) {
        wl.shown = -1;
        set_cursor(MAX(p->w->cursor, CUR_DEFAULT));
    }
    wire_flush();
}

/**
 * Note that the compositor has taken or given back the lock.
 * @param m (WireMsg*)
 * @return (void)
 */
static void locked_event(WireMsg* m) {
    if (m->op == 0)
        wl.lock_state = 2;
    else if (m->op == 1) {
        PWin* p       = wl.hold;
        wl.lock_state = 3;
        drop_hold();
        if (p && p->w && p->w->lock)
            pointer_back(p->w);
    }
}

/**
 * Move by the relative pointer while a window holds it.
 * @param m (WireMsg*)
 * @return (void)
 */
static void relative_event(WireMsg* m) {
    if (m->op != 0 || !wl.hold)
        return;
    wire_u(m);
    wire_u(m);
    wl.x += wire_f(m);
    wl.y += wire_f(m);
    wire_f(m);
    wire_f(m);
    push_pointer((InEvent){.kind = IN_MOVE});
}

/**
 * Lock the pointer to a window with the constraints of the compositor, or refuse.
 * @param p (PWin*)
 * @param on (bool)
 * @return (bool) false when the compositor cannot keep it
 */
static bool hold_pointer(PWin* p, bool on) {
    if (!on) {
        drop_hold();
        return true;
    }
    if (wl.hold == p)
        return wl.lock_state != 3;
    if (wl.hold)
        drop_hold();
    if (!p || !p->on || !wl.pointer || !g_wl.constraints || !g_wl.relative)
        return false;
    WlWin* q    = p->on;
    wl.locked   = wire_make(WL_LOCKED, p);
    wl.relative = wire_make(WL_RELATIVE, p);
    wire_send(g_wl.constraints, 1, "nooou", wl.locked, q->surface, wl.pointer, 0u, 2u);
    wire_send(g_wl.relative, 1, "no", wl.relative, wl.pointer);
    wl.hold       = p;
    wl.lock_state = 1;
    wl.shown      = -1;
    set_cursor(CUR_NONE);
    wire_flush();
    for (f64 end = now_ms() + 200; wl.lock_state == 1 && now_ms() < end;) {
        struct pollfd f = {wire_fd(), POLLIN, 0};
        if (!pump())
            break;
        if (wl.lock_state == 1)
            poll(&f, 1, 10);
    }
    if (!wl.hold || wl.lost || wl.lock_state == 3) {
        drop_hold();
        return false;
    }
    return true;
}

/**
 * Hand an event to what handles its object.
 * @param m (WireMsg*)
 * @return (void)
 */
static void dispatch(WireMsg* m) {
    if (pip_wl_owns(m->object)) {
        pip_wl_event(m);
        return;
    }
    WlKind kind = (WlKind)wire_kind(m->object);
    switch (kind) {
    case WL_NONE:
    case WL_OTHER:
    case WL_CURSOR_BUFFER:
        break;
    case WL_POINTER:
        pointer_event(m);
        break;
    case WL_KEYBOARD:
        keyboard_event(m);
        break;
    case WL_TOUCH:
        touch_event(m);
        break;
    case WL_PINCH:
    case WL_SWIPE:
        gesture_event(m, kind == WL_PINCH);
        break;
    case WL_LOCKED:
        locked_event(m);
        break;
    case WL_RELATIVE:
        relative_event(m);
        break;
    case WL_SURFACE:
    case WL_XDG_SURFACE:
    case WL_TOPLEVEL:
    case WL_DECORATION:
    case WL_SCALE:
    case WL_EXPORTED:
        window_event(m, kind, wire_on(m->object));
        break;
    default:
        if (kind >= WL_DATA_DEVICE)
            wldata_event(m, kind);
        else
            plain_event(m, kind);
        break;
    }
}

/**
 * Read and handle what the server has sent, and send what waits.
 * @return (bool) false when the connection has ended
 */
static bool pump(void) {
    WireMsg m;
    bool there = wire_read();
    while (!wl.lost && wire_next(&m))
        dispatch(&m);
    repeat_key();
    return wire_flush() && there && !wl.lost;
}

/**
 * Wait until the server has answered all that was asked.
 * @return (bool) false when it does not
 */
static bool round_trip(void) {
    wl.sync = wire_make(WL_SYNC, NULL);
    wire_send(1, 0, "n", wl.sync);
    for (f64 end = now_ms() + 5000; wl.sync;) {
        struct pollfd f = {wire_fd(), POLLIN, 0};
        if (!pump() || now_ms() > end)
            return false;
        if (wl.sync)
            poll(&f, 1, 100);
    }
    return true;
}

/**
 * Give everything of the connection back.
 * @return (void)
 */
static void stop(void) {
    if (wl.hold)
        hold_pointer(wl.hold, false);
    wl_give_back(&wl.cursor_mem);
    wldata_free();
    vec_free(&wl.outputs);
    wire_flush();
    wire_close();
    g_wl        = (WlGlobals){0};
    g_wl_serial = 0;
}

/**
 * Connect to the server and find out what it can do.
 * @return (bool) false when there is none, or when it lacks what a window needs
 */
static bool start(void) {
    if (!wire_open())
        return false;
    xkb_start();
    wire_make(WL_DISPLAY, NULL);
    wl.registry = wire_make(WL_REGISTRY, NULL);
    wire_send(1, 1, "n", wl.registry);
    if (!round_trip() || !g_wl.compositor || !g_wl.shm || !g_wl.wm_base || g_wl.compositor_v < 4) {
        stop();
        return false;
    }
    wldata_start();
    return round_trip();
}

/**
 * Return when a held key has to be pressed again.
 * @return (f64)
 */
static f64 due(void) { return wl.held == NO_REPEAT ? INFINITY : wl.again; }

/**
 * Ring the bell of the desktop, where it has one.
 * @return (void)
 */
static void beep(void) {
    if (g_wl.bell)
        wire_send(g_wl.bell, 1, "o", 0u);
}

/**
 * Return the name of a window for programs that open a dialog over it.
 * @param p (PWin*)
 * @return (const char*)
 */
static const char* parent_name(PWin* p) { return ((WlWin*)p->on)->handle; }

const Screen screen_wayland = {.name        = "wayland",
                               .start       = start,
                               .stop        = stop,
                               .fd          = wire_fd,
                               .pump        = pump,
                               .due         = due,
                               .open        = open_window,
                               .close       = close_window,
                               .title       = set_title,
                               .cursor      = window_cursor,
                               .drag        = drag_window,
                               .resize      = resize_window,
                               .state       = set_state,
                               .frame       = free_frame,
                               .show        = show,
                               .own         = wldata_own,
                               .own_picture = wldata_own_picture,
                               .disown      = wldata_disown,
                               .read        = wldata_read,
                               .caret       = wldata_caret,
                               .beep        = beep,
                               .parent      = parent_name,
                               .grab        = portal_quick_grab,
                               .lend        = wldata_lend,
                               .hold        = hold_pointer};
