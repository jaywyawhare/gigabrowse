#include "linux_app.h"
#include "linux_cursor.h"
#include "linux_xlib.h"
#include "os.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>

enum { MOVE_GRIP = 8 };

typedef struct XWin {
    Window id;
    void* gc;
    void* ic;
    int w, h;
    int css;
    f32 x, y;
} XWin;

typedef struct XPic {
    XShmSegmentInfo seg;
    XImage image;
    u32* own;
} XPic;

typedef struct Wheel {
    int device, number;
    bool across, known;
    f64 step, at;
} Wheel;

Xlib g_x;
static Visual* visual;
static XID colormap, cursors[CUR_ZOOM_OUT + 1];
static bool shm, managed, failed;
static int shm_done, xi_opcode;
static VEC(Wheel) wheels;
static long last_key;

static struct {
    PWin* p;
    f32 lock_x, lock_y, see_x, see_y, dev_x, dev_y;
    bool warp, hidden;
} held;

/**
 * Return an atom of the server; each is asked for once.
 * @param name (const char*) a literal
 * @return (Atom_)
 */
Atom_ x_atom(const char* name) {
    static Map known;
    Atom_ a = (Atom_)(uintptr_t)map_get(&known, str_c(name));
    if (!a) {
        a = g_x.XInternAtom(g_x.d, name, 0);
        map_set(&known, str_c(name), (void*)(uintptr_t)a);
    }
    return a;
}

/**
 * Find the window that an event is for.
 * @param id (Window)
 * @return (PWin*) or NULL
 */
static PWin* window_of(Window id) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++) {
            PWin* p = a->wins.p[i]->plat;
            if (p && p->on && ((XWin*)p->on)->id == id)
                return p;
        }
    }
    return NULL;
}

/**
 * Error handler: note it; a window that has just gone is not worth ending for.
 * @param d (XDisplay*)
 * @param e (XErrorEvent*)
 * @return (int)
 */
static int on_error(XDisplay* d, XErrorEvent* e) {
    LOGI("x11", "error %d of request %d.%d", e->error, e->request, e->minor);
    failed = true;
    return 0;
}

/**
 * Tell whether a request failed since this was asked last.
 * @return (bool)
 */
bool x_failed(void) {
    g_x.XSync(g_x.d, 0);
    const bool did = failed;
    failed         = false;
    return did;
}

/**
 * Error handler: the server has gone, and Xlib ends the program when this returns.
 * @param d (XDisplay*)
 * @return (int)
 */
static int on_lost(XDisplay* d) {
    fprintf(stderr, "browser: the display is gone\n");
    if (!app.in_page) {
        app_enter(app_home());
        app_save_session();
    }
    _Exit(1);
}

/**
 * Set a property of a window.
 * @param w (Window)
 * @param name (const char*) a literal
 * @param type (Atom_)
 * @param format (int) 8 or 32; items of 32 are longs
 * @param data (const void*)
 * @param n (size_t)
 * @return (void)
 */
static void set_property(Window w, const char* name, Atom_ type, int format, const void* data,
                         size_t n) {
    g_x.XChangeProperty(g_x.d, w, x_atom(name), type, format, 0, data, (int)n);
}

/**
 * Ask the window manager for something.
 * @param w (Window)
 * @param what (const char*) a literal
 * @param l (const long[5])
 * @return (void)
 */
static void ask_manager(Window w, const char* what, const long l[5]) {
    XEvent e              = {0};
    e.client.type         = ClientMessage;
    e.client.window       = w;
    e.client.format       = 32;
    e.client.message_type = x_atom(what);
    memcpy(e.client.data.l, l, sizeof e.client.data.l);
    g_x.XSendEvent(g_x.d, g_x.root, 0, SubstructureNotifyMask | SubstructureRedirectMask, &e);
}

/**
 * Give the memory of a picture back.
 * @param f (Frame*)
 * @return (void)
 */
static void drop_picture(Frame* f) {
    XPic* k = f->on;
    if (!k)
        return;
    if (k->seg.shmaddr) {
        g_x.XShmDetach(g_x.d, &k->seg);
        shmdt(k->seg.shmaddr);
    }
    free(k->own);
    free(k);
    *f = (Frame){0};
}

/**
 * Get memory that the server can read, too.
 * @param k (XPic*)
 * @param n (size_t)
 * @return (bool) false when the server is on another machine, for one
 */
static bool share(XPic* k, size_t n) {
    k->seg.shmid = shm ? shmget(IPC_PRIVATE, n, IPC_CREAT | 0600) : -1;
    if (k->seg.shmid < 0)
        return false;
    void* at = shmat(k->seg.shmid, NULL, 0);
    failed   = at == (void*)-1;
    if (!failed) {
        k->seg.shmaddr = at;
        g_x.XShmAttach(g_x.d, &k->seg);
        g_x.XSync(g_x.d, 0);
    }
    shmctl(k->seg.shmid, IPC_RMID, NULL);
    if (failed && k->seg.shmaddr) {
        shmdt(k->seg.shmaddr);
        k->seg.shmaddr = NULL;
        shm            = false;
    }
    return k->seg.shmaddr != NULL;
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
    drop_picture(f);
    XPic* k  = xcalloc(1, sizeof *k);
    size_t n = (size_t)w * (size_t)h * 4;
    if (!share(k, n))
        k->own = xcalloc(1, n);
    k->image = (XImage){.width          = w,
                        .height         = h,
                        .format         = 2,
                        .data           = k->own ? (char*)k->own : k->seg.shmaddr,
                        .bitmap_unit    = 32,
                        .bitmap_pad     = 32,
                        .depth          = 24,
                        .bytes_per_line = w * 4,
                        .bits_per_pixel = 32,
                        .red_mask       = 0xff0000,
                        .green_mask     = 0xff00,
                        .blue_mask      = 0xff,
                        .obdata         = &k->seg};
    g_x.XInitImage(&k->image);
    f->on    = k;
    f->stale = (Rect){0, 0, p->w->w, p->w->h};
    f->s     = (Surface){.px = (u32*)(void*)k->image.data, .w = w, .h = h, .stride = w};
    return f;
}

/**
 * Show a picture.
 * @param p (PWin*)
 * @param f (Frame*)
 * @param r (Rect) device pixels
 * @return (void)
 */
static void show(PWin* p, Frame* f, Rect r) {
    XWin* q = p->on;
    XPic* k = f->on;
    int x = (int)r.x, y = (int)r.y;
    if (k->own) {
        g_x.XPutImage(g_x.d, q->id, q->gc, &k->image, x, y, x, y, (unsigned)r.w, (unsigned)r.h);
        return;
    }
    g_x.XShmPutImage(g_x.d, q->id, q->gc, &k->image, x, y, x, y, (unsigned)r.w, (unsigned)r.h, 1);
    f->busy = true;
}

/**
 * Note that the server has read a picture.
 * @param e (const XEvent*) an XShmCompletionEvent
 * @return (void)
 */
static void picture_read(const XEvent* e) {
    const struct {
        X_HEAD;
        Window drawable;
        int major, minor;
        XID seg;
    }* done = (const void*)e;

    PWin* p = window_of(done->drawable);
    for (int i = 0; p && i < FRAMES; i++) {
        const XPic* k = p->frames[i].on;
        if (k && k->seg.seg == done->seg)
            p->frames[i].busy = false;
    }
}

/**
 * Draw our icon for the task bar.
 * @param w (Window)
 * @return (void)
 */
static void set_icon(Window w) {
    static const int sizes[] = {32, 64, 128};
    VEC(long) out            = {0};
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++) {
        int n      = sizes[i];
        Surface* s = surface_new(n, n);
        if (!s)
            continue;
        Canvas* c = canvas_new(s);
        ui_app_icon(c, (f32)n);
        canvas_free(c);
        vec_push(&out, n);
        vec_push(&out, n);
        for (int k = 0; k < n * n; k++) {
            u32 v = s->px[k / n * s->stride + k % n], a = v >> 24;
            u32 r = a ? MIN((v >> 16 & 255) * 255 / a, 255u) : 0,
                g = a ? MIN((v >> 8 & 255) * 255 / a, 255u) : 0,
                b = a ? MIN((v & 255) * 255 / a, 255u) : 0;
            vec_push(&out, (long)(a << 24 | r << 16 | g << 8 | b));
        }
        surface_free(s);
    }
    set_property(w, "_NET_WM_ICON", XA_CARDINAL, 32, out.p, out.n);
    vec_free(&out);
}

/**
 * Tell the window manager who we are and what we understand.
 * @param w (Window)
 * @return (void)
 */
static void introduce(Window w) {
    static const char class[] = "gigabrowse\0" APP_ID;
    Atom_ take[]              = {x_atom("WM_DELETE_WINDOW"), x_atom("_NET_WM_PING")};
    Atom_ normal              = x_atom("_NET_WM_WINDOW_TYPE_NORMAL");
    long pid                  = getpid();
    const char* startup       = getenv("DESKTOP_STARTUP_ID");
    char host[256]            = "";
    g_x.XChangeProperty(g_x.d, w, XA_WM_CLASS, XA_STRING, 8, 0, (const u8*)class, sizeof class);
    g_x.XSetWMProtocols(g_x.d, w, take, ARRAY_LEN(take));
    set_property(w, "_NET_WM_PID", XA_CARDINAL, 32, &pid, 1);
    set_property(w, "_NET_WM_WINDOW_TYPE", XA_ATOM, 32, &normal, 1);
    if (gethostname(host, sizeof host - 1) == 0)
        set_property(w, "WM_CLIENT_MACHINE", XA_STRING, 8, host, strlen(host));
    if (startup) {
        set_property(w, "_NET_STARTUP_ID", x_atom("UTF8_STRING"), 8, startup, strlen(startup));
        unsetenv("DESKTOP_STARTUP_ID");
    }
    set_icon(w);
}

/**
 * Ask for the events of buttons and motion by XInput 2, which knows how far a wheel has turned.
 * @param w (Window)
 * @return (void)
 */
static void select_input(Window w) {
    unsigned char bits[2]   = {0};
    XIEventMask m           = {XIAllMasterDevices, sizeof bits, bits};
    static const int want[] = {XI_DeviceChanged, XI_ButtonPress, XI_ButtonRelease,
                               XI_Motion,        XI_Enter,       XI_Leave};
    long core               = KeyPressMask | KeyReleaseMask | ExposureMask | StructureNotifyMask |
                              FocusChangeMask | PropertyChangeMask;
    if (!xi_opcode)
        core |= ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask |
                LeaveWindowMask;
    g_x.XSelectInput(g_x.d, w, core);
    for (size_t i = 0; i < ARRAY_LEN(want); i++)
        bits[want[i] >> 3] |= (unsigned char)(1 << (want[i] & 7));
    if (xi_opcode)
        g_x.XISelectEvents(g_x.d, w, &m, 1);
}

/**
 * Create a window and show it.
 * @param p (PWin*)
 * @param frame (const Rect*) NULL: the window manager chooses the place
 * @return (void)
 */
static void open_window(PWin* p, const Rect* frame) {
    XWin* q = xcalloc(1, sizeof *q);
    int sw = g_x.XDisplayWidth(g_x.d, g_x.screen), sh = g_x.XDisplayHeight(g_x.d, g_x.screen);
    f32 k                  = g_x.dpr;
    p->on                  = q;
    p->w->dpr              = k;
    p->w->framed           = managed;
    p->frame.w             = MIN(p->frame.w, (f32)sw / k * (frame ? 1 : .9f));
    p->frame.h             = MIN(p->frame.h, (f32)sh / k * (frame ? 1 : .88f));
    q->w                   = (int)lroundf(p->frame.w * k);
    q->h                   = (int)lroundf(p->frame.h * k);
    q->css                 = -1;
    XSetWindowAttributes a = {
        .colormap = colormap, .bit_gravity = 1, .background_pixel = app.dark ? 0x202124 : 0xf0f0f3};
    int x = (int)(CLAMP(p->frame.x, 0, MAX(0, (f32)sw / k - p->frame.w)) * k),
        y = (int)(CLAMP(p->frame.y, 0, MAX(0, (f32)sh / k - p->frame.h)) * k);
    q->id = g_x.XCreateWindow(g_x.d, g_x.root, x, y, (unsigned)q->w, (unsigned)q->h, 0, 24, 1,
                              visual, CWBackPixel | CWBorderPixel | CWBitGravity | CWColormap, &a);
    XSizeHints h = {.flags      = 16 | 8 | (frame ? 1 | 2 : 0),
                    .x          = x,
                    .y          = y,
                    .width      = q->w,
                    .height     = q->h,
                    .min_width  = (int)(420 * k),
                    .min_height = (int)(240 * k)};
    g_x.XSetWMNormalHints(g_x.d, q->id, &h);
    introduce(q->id);
    select_input(q->id);
    xclip_accept_drags(q->id);
    q->gc = g_x.XCreateGC(g_x.d, q->id, 0, NULL);
    q->ic = xim_open(q->id, p->id);
    g_x.XMapWindow(g_x.d, q->id);
    in_push((InEvent){.kind = IN_SIZE, .win = p->id, .x = p->frame.w, .y = p->frame.h, .dx = k});
    if (!managed)
        g_x.XSetInputFocus(g_x.d, g_x.root, 2, 0);
}

static XID load_cursor(int css);
static void set_cursor(PWin* p, int css);

/**
 * Hide or show the cursor of a window that holds the pointer.
 * @param p (PWin*)
 * @param on (bool)
 * @return (void)
 */
static void hide_hold(PWin* p, bool on) {
    XWin* q = p->on;
    if (!q)
        return;
    if (g_x.XFixesHideCursor) {
        if (on)
            g_x.XFixesHideCursor(g_x.d, q->id);
        else
            g_x.XFixesShowCursor(g_x.d, q->id);
        held.hidden = on;
        return;
    }
    q->css = -1;
    if (on) {
        if (!cursors[CUR_NONE])
            cursors[CUR_NONE] = load_cursor(CUR_NONE);
        g_x.XDefineCursor(g_x.d, q->id, cursors[CUR_NONE]);
    } else
        set_cursor(p, p->w->cursor);
}

/**
 * Grab the pointer of a window, hide it and keep relative motion, or let it go.
 * @param p (PWin*)
 * @param on (bool)
 * @return (bool) false when the grab fails
 */
static bool hold_pointer(PWin* p, bool on) {
    if (!on) {
        PWin* had = held.p;
        if (!had)
            return true;
        held.p = NULL;
        hide_hold(had, false);
        g_x.XUngrabPointer(g_x.d, 0);
        held.warp = held.hidden = false;
        g_x.XFlush(g_x.d);
        return true;
    }
    if (held.p == p)
        return true;
    if (held.p)
        hold_pointer(held.p, false);
    if (!p || !p->on)
        return false;
    XWin* q = p->on;
    unsigned mask =
        ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask | LeaveWindowMask;
    if (g_x.XGrabPointer(g_x.d, q->id, 1, mask, GrabModeAsync, GrabModeAsync, q->id, 0, 0) !=
        GrabSuccess)
        return false;
    held.p      = p;
    held.lock_x = p->w->w > 0 ? p->w->w / 2 : q->x;
    held.lock_y = p->w->h > 0 ? p->w->h / 2 : q->y;
    held.see_x = held.dev_x = q->x;
    held.see_y = held.dev_y = q->y;
    hide_hold(p, true);
    held.warp = true;
    g_x.XWarpPointer(g_x.d, 0, q->id, 0, 0, 0, 0, (int)lroundf(held.lock_x * p->w->dpr),
                     (int)lroundf(held.lock_y * p->w->dpr));
    g_x.XFlush(g_x.d);
    return true;
}

/**
 * Destroy a window.
 * @param p (PWin*)
 * @return (void)
 */
static void close_window(PWin* p) {
    XWin* q = p->on;
    if (!q)
        return;
    if (held.p == p)
        hold_pointer(p, false);
    for (int i = 0; i < FRAMES; i++)
        drop_picture(&p->frames[i]);
    xim_close(q->ic);
    g_x.XFreeGC(g_x.d, q->gc);
    g_x.XDestroyWindow(g_x.d, q->id);
    g_x.XFlush(g_x.d);
    free(q);
    p->on = NULL;
}

/**
 * Set the title of a window.
 * @param p (PWin*)
 * @param title (const char*)
 * @return (void)
 */
static void set_title(PWin* p, const char* title) {
    Window w = ((XWin*)p->on)->id;
    set_property(w, "_NET_WM_NAME", x_atom("UTF8_STRING"), 8, title, strlen(title));
    set_property(w, "WM_NAME", x_atom("UTF8_STRING"), 8, title, strlen(title));
}

/**
 * Load a cursor: from the theme of the user, else one of the old ones of the server.
 * @param css (int) a CUR_ value
 * @return (XID)
 */
static XID load_cursor(int css) {
    static const struct {
        int css;
        unsigned shape;
    } old[] = {{CUR_POINTER, 60},    {CUR_TEXT, 152},       {CUR_WAIT, 150},
               {CUR_CROSSHAIR, 34},  {CUR_MOVE, 52},        {CUR_EW_RESIZE, 108},
               {CUR_NS_RESIZE, 116}, {CUR_COL_RESIZE, 108}, {CUR_ROW_RESIZE, 116},
               {CUR_GRABBING, 52},   {CUR_NWSE_RESIZE, 14}, {CUR_NESW_RESIZE, 136}};

    XID id         = 0;
    char color[16] = {0};
    if (css == CUR_NONE) {
        XID bits = g_x.XCreateBitmapFromData(g_x.d, g_x.root, color, 1, 1);
        return g_x.XCreatePixmapCursor(g_x.d, bits, bits, color, color, 0, 0);
    }
    if (g_x.XcursorLibraryLoadCursor) {
        id = g_x.XcursorLibraryLoadCursor(g_x.d, cursor_name(css));
        id = id ? id : g_x.XcursorLibraryLoadCursor(g_x.d, cursor_old_name(css));
    }
    for (size_t i = 0; i < ARRAY_LEN(old) && !id; i++)
        if (old[i].css == css)
            id = g_x.XCreateFontCursor(g_x.d, old[i].shape);
    return id ? id : g_x.XCreateFontCursor(g_x.d, 68);
}

/**
 * Show a cursor over a window.
 * @param p (PWin*)
 * @param css (int) a CUR_ value
 * @return (void)
 */
static void set_cursor(PWin* p, int css) {
    XWin* q = p->on;
    int i   = css > CUR_AUTO && css <= CUR_ZOOM_OUT ? css : CUR_DEFAULT;
    if (held.p == p || q->css == i)
        return;
    q->css = i;
    if (!cursors[i])
        cursors[i] = load_cursor(i);
    g_x.XDefineCursor(g_x.d, q->id, cursors[i]);
}

/**
 * Let the window manager move or resize a window with the pointer.
 * @param p (PWin*)
 * @param how (int) an edge as _NET_WM_MOVERESIZE counts them, or MOVE_GRIP
 * @return (void)
 */
static void grip(PWin* p, int how) {
    const XWin* q = p->on;
    f32 k         = p->w->dpr;
    int x, y;
    Window child;
    g_x.XTranslateCoordinates(g_x.d, q->id, g_x.root, (int)(q->x * k), (int)(q->y * k), &x, &y,
                              &child);
    ask_manager(q->id, "_NET_WM_MOVERESIZE", (long[5]){x, y, how, 1, 1});
}

/**
 * Move a window with the pointer.
 * @param p (PWin*)
 * @return (void)
 */
static void drag_window(PWin* p) { grip(p, MOVE_GRIP); }

/**
 * Resize a window with the pointer.
 * @param p (PWin*)
 * @param edges (int) BORDER_ bits
 * @return (void)
 */
static void resize_window(PWin* p, int edges) {
    static const int ways[] = {[BORDER_TOP | BORDER_LEFT] = 0,     [BORDER_TOP] = 1,
                               [BORDER_TOP | BORDER_RIGHT] = 2,    [BORDER_RIGHT] = 3,
                               [BORDER_BOTTOM | BORDER_RIGHT] = 4, [BORDER_BOTTOM] = 5,
                               [BORDER_BOTTOM | BORDER_LEFT] = 6,  [BORDER_LEFT] = 7};
    grip(p, ways[edges & 15]);
}

/**
 * Change the state of a window; without a window manager we give it the whole screen ourselves.
 * @param p (PWin*)
 * @param s (WinState)
 * @param on (bool)
 * @return (void)
 */
static void set_state(PWin* p, WinState s, bool on) {
    const XWin* q = p->on;
    f32 k         = p->w->dpr;
    if (s == WS_MINIMIZE)
        g_x.XIconifyWindow(g_x.d, q->id, g_x.screen);
    else if (s == WS_RAISE) {
        g_x.XRaiseWindow(g_x.d, q->id);
        if (managed)
            ask_manager(q->id, "_NET_ACTIVE_WINDOW", (long[5]){1, (long)g_x.now, 0, 0, 0});
        else
            g_x.XSetInputFocus(g_x.d, q->id, 2, 0);
    } else if (managed) {
        bool full = s == WS_FULLSCREEN;
        long a = (long)x_atom(full ? "_NET_WM_STATE_FULLSCREEN" : "_NET_WM_STATE_MAXIMIZED_VERT"),
             b = full ? 0 : (long)x_atom("_NET_WM_STATE_MAXIMIZED_HORZ");
        ask_manager(q->id, "_NET_WM_STATE", (long[5]){on, a, b, 1, 0});
    } else {
        static Rect before;
        if (on)
            before = p->frame;
        Rect r       = on ? (Rect){0, 0, (f32)g_x.XDisplayWidth(g_x.d, g_x.screen) / k,
                                   (f32)g_x.XDisplayHeight(g_x.d, g_x.screen) / k}
                          : before;
        p->w->zoomed = s == WS_MAXIMIZE && on;
        if (s == WS_FULLSCREEN)
            p->w->fullscreen = on;
        win_dirty(p->w, DIRTY_UI);
        g_x.XMoveResizeWindow(g_x.d, q->id, (int)(r.x * k), (int)(r.y * k), (unsigned)(r.w * k),
                              (unsigned)(r.h * k));
    }
}

/**
 * Follow the state that the window manager has given a window.
 * @param p (PWin*)
 * @return (void)
 */
static void read_state(PWin* p) {
    Atom_ type;
    Buf b     = {0};
    bool full = false, max = false;
    x_property(((XWin*)p->on)->id, x_atom("_NET_WM_STATE"), &type, &b, false);
    for (size_t i = 0; i + sizeof(long) <= b.n; i += sizeof(long)) {
        Atom_ a;
        memcpy(&a, b.p + i, sizeof a);
        full |= a == x_atom("_NET_WM_STATE_FULLSCREEN");
        max |= a == x_atom("_NET_WM_STATE_MAXIMIZED_VERT");
    }
    buf_free(&b);
    pwin_state(p, max, full, false);
}

/**
 * Return the modifier keys in the state of an event.
 * @param s (unsigned)
 * @return (Mods)
 */
static Mods mods_of(unsigned s) {
    return (Mods){
        .shift = s & ShiftMask, .ctrl = s & ControlMask, .alt = s & Mod1Mask, .meta = s & Mod4Mask};
}

/**
 * Queue an event of the pointer.
 * @param p (PWin*)
 * @param e (InEvent)
 * @param x (f64) device pixels
 * @param y (f64)
 * @param state (unsigned)
 * @return (void)
 */
static void push_pointer(PWin* p, InEvent e, f64 x, f64 y, unsigned state) {
    XWin* q = p->on;
    q->x    = (f32)x / p->w->dpr;
    q->y    = (f32)y / p->w->dpr;
    e.win   = p->id;
    e.x     = q->x;
    e.y     = q->y;
    e.m     = mods_of(state);
    e.t     = (f64)g_x.now;
    if (held.p == p && e.kind == IN_MOVE) {
        if (held.warp && fabsf(q->x - held.lock_x) < 1.5f && fabsf(q->y - held.lock_y) < 1.5f) {
            held.warp  = false;
            held.dev_x = q->x;
            held.dev_y = q->y;
            return;
        }
        held.see_x += q->x - held.dev_x;
        held.see_y += q->y - held.dev_y;
        held.dev_x = held.lock_x;
        held.dev_y = held.lock_y;
        e.x = q->x = held.see_x;
        e.y = q->y = held.see_y;
        held.warp  = true;
        g_x.XWarpPointer(g_x.d, 0, q->id, 0, 0, 0, 0, (int)lroundf(held.lock_x * p->w->dpr),
                         (int)lroundf(held.lock_y * p->w->dpr));
    }
    in_push(e);
}

/**
 * Handle a press or release of a button; four of them stand for notches of the wheel.
 * @param p (PWin*)
 * @param n (int) as X11 counts them
 * @param down (bool)
 * @param x (f64)
 * @param y (f64)
 * @param state (unsigned)
 * @return (void)
 */
static void press(PWin* p, int n, bool down, f64 x, f64 y, unsigned state) {
    if (n >= 4 && n <= 7) {
        InEvent e = {.kind = IN_WHEEL,
                     .dx   = n == 6   ? -1
                             : n == 7 ? 1
                                      : 0,
                     .dy   = n == 4   ? -1
                             : n == 5 ? 1
                                      : 0};
        if (down)
            push_pointer(p, e, x, y, state);
        return;
    }
    InEvent e = {.kind = IN_BUTTON, .down = down, .code = n >= 8 ? n - 5 : n - 1};
    if (n < 10)
        push_pointer(p, e, x, y, state);
}

/**
 * Learn how the wheels of all pointers count.
 * @return (void)
 */
static void find_wheels(void) {
    int n;
    XIDeviceInfo* all = g_x.XIQueryDevice(g_x.d, XIAllMasterDevices, &n);
    wheels.n          = 0;
    for (int i = 0; all && i < n; i++)
        for (int k = 0; k < all[i].num_classes; k++) {
            const XIScrollClassInfo* s = (const void*)all[i].classes[k];
            if (s->type != XIScrollClass || s->increment == 0)
                continue;
            Wheel w = {all[i].deviceid, s->number, s->scroll_type != 1, false, s->increment, 0};
            for (int j = 0; j < all[i].num_classes; j++) {
                const XIValuatorClassInfo* v = (const void*)all[i].classes[j];
                if (v->type == XIValuatorClass && v->number == w.number) {
                    w.at    = v->value;
                    w.known = true;
                }
            }
            vec_push(&wheels, w);
        }
    if (all)
        g_x.XIFreeDeviceInfo(all);
}

/**
 * Handle a movement that XInput 2 tells of: of the pointer, or of a wheel in parts of a notch.
 * @param p (PWin*)
 * @param e (const XIDeviceEvent*)
 * @return (void)
 */
static void moved(PWin* p, const XIDeviceEvent* e) {
    f32 dx = 0, dy = 0;
    bool other    = false;
    const f64* at = e->valuators.values;
    for (int i = 0; i < e->valuators.which.len * 8; i++) {
        if (!(e->valuators.which.mask[i >> 3] & 1 << (i & 7)))
            continue;
        f64 v       = *at++;
        bool turned = false;
        for (size_t k = 0; k < wheels.n; k++) {
            Wheel* w = &wheels.p[k];
            if (w->device != e->deviceid || w->number != i)
                continue;
            if (w->known)
                *(w->across ? &dx : &dy) += (f32)((v - w->at) / w->step);
            w->at  = v;
            turned = w->known = true;
        }
        other |= !turned;
    }
    if (dx != 0 || dy != 0)
        push_pointer(p, (InEvent){.kind = IN_WHEEL, .dx = dx, .dy = dy}, e->event_x, e->event_y,
                     (unsigned)e->mods.effective);
    if (other)
        push_pointer(p, (InEvent){.kind = IN_MOVE}, e->event_x, e->event_y,
                     (unsigned)e->mods.effective);
}

/**
 * Handle an event of XInput 2.
 * @param c (XGenericEventCookie*)
 * @return (void)
 */
static void xi_event(XGenericEventCookie* c) {
    if (c->extension != xi_opcode || !g_x.XGetEventData(g_x.d, c))
        return;
    const XIDeviceEvent* e = c->data;
    if (c->evtype == XI_DeviceChanged)
        find_wheels();
    else {
        PWin* p = window_of(e->event);
        g_x.now = e->time;
        if (!p && pip_x11_ours(e->event))
            pip_x11_xi(e->event, c->evtype, e->event_x, e->event_y, e->detail);
        else if (p && c->evtype == XI_Motion)
            moved(p, e);
        else if (p && (c->evtype == XI_ButtonPress || c->evtype == XI_ButtonRelease)) {
            if (!(e->flags & XIPointerEmulated))
                press(p, e->detail, c->evtype == XI_ButtonPress, e->event_x, e->event_y,
                      (unsigned)e->mods.effective);
        } else if (p && c->evtype == XI_Leave && held.p != p)
            in_push((InEvent){.kind = IN_LEAVE, .win = p->id});
        else if (c->evtype == XI_Enter)
            find_wheels();
    }
    g_x.XFreeEventData(g_x.d, c);
}

/**
 * Queue a press or release of a key.
 * @param p (PWin*)
 * @param e (XPlaceEvent*)
 * @return (void)
 */
static void key_event(PWin* p, XPlaceEvent* e) {
    InEvent k = {.kind = IN_KEY,
                 .win  = p->id,
                 .code = (int)e->code - 8,
                 .down = e->type == KeyDown,
                 .m    = mods_of(e->state)};
    Buf text  = {0};
    k.repeat  = k.down && last_key == k.code;
    last_key  = k.down ? k.code : last_key == k.code ? 0 : last_key;
    if (e->code == 0) {
        xim_type(((XWin*)p->on)->ic, e, &text, k.plain);
        in_push((InEvent){.kind = IN_COMMIT, .win = p->id, .text = text.p});
        return;
    }
    k.level3 = xim_type(((XWin*)p->on)->ic, e, &text, k.plain) == KEY_LEVEL3;
    k.text   = text.p;
    in_push(k);
}

/**
 * Follow the size and the place of a window.
 * @param p (PWin*)
 * @param e (const XConfigureEvent*)
 * @return (void)
 */
static void configured(PWin* p, const XConfigureEvent* e) {
    XWin* q = p->on;
    int x = 0, y = 0;
    Window child;
    g_x.XTranslateCoordinates(g_x.d, q->id, g_x.root, 0, 0, &x, &y, &child);
    f32 k      = g_x.dpr;
    p->frame.x = (f32)x / k;
    p->frame.y = (f32)y / k;
    q->w       = e->width;
    q->h       = e->height;
    if ((int)lroundf(p->w->w * k) == e->width && (int)lroundf(p->w->h * k) == e->height && p->ready)
        return;
    in_push((InEvent){
        .kind = IN_SIZE, .win = p->id, .x = (f32)e->width / k, .y = (f32)e->height / k, .dx = k});
}

/**
 * Handle a message of the window manager.
 * @param p (PWin*)
 * @param e (const XClientMessageEvent*)
 * @return (void)
 */
static void message(PWin* p, const XClientMessageEvent* e) {
    if (e->message_type != x_atom("WM_PROTOCOLS"))
        return;
    if ((Atom_)e->data.l[0] == x_atom("WM_DELETE_WINDOW"))
        in_push((InEvent){.kind = IN_CLOSE, .win = p->id});
    else if ((Atom_)e->data.l[0] == x_atom("_NET_WM_PING")) {
        XEvent back        = {.client = *e};
        back.client.window = g_x.root;
        g_x.XSendEvent(g_x.d, g_x.root, 0, SubstructureNotifyMask | SubstructureRedirectMask,
                       &back);
    }
}

/**
 * Handle an event of one of our windows.
 * @param p (PWin*)
 * @param e (XEvent*)
 * @return (void)
 */
static void window_event(PWin* p, XEvent* e) {
    XWin* q = p->on;
    switch (e->type) {
    case KeyDown:
    case KeyRelease:
        g_x.now = e->place.time;
        key_event(p, &e->place);
        break;
    case ButtonPress:
    case ButtonRelease:
        g_x.now = e->place.time;
        press(p, (int)e->place.code, e->type == ButtonPress, e->place.x, e->place.y,
              e->place.state);
        break;
    case MotionNotify:
        g_x.now = e->place.time;
        push_pointer(p, (InEvent){.kind = IN_MOVE}, e->place.x, e->place.y, e->place.state);
        break;
    case LeaveNotify:
        if (held.p != p)
            in_push((InEvent){.kind = IN_LEAVE, .win = p->id});
        break;
    case FocusIn:
    case FocusOut:
        if (e->focus.mode == 1 || e->focus.mode == 2 || e->focus.detail == 5)
            break;
        last_key = 0;
        xim_focus(q->ic, e->type == FocusIn);
        in_push((InEvent){.kind = IN_FOCUS, .win = p->id, .down = e->type == FocusIn});
        break;
    case Expose:
        app_damage(p->w, (Rect){(f32)e->expose.x / g_x.dpr, (f32)e->expose.y / g_x.dpr,
                                (f32)e->expose.width / g_x.dpr, (f32)e->expose.height / g_x.dpr});
        break;
    case ConfigureNotify:
        configured(p, &e->configure);
        break;
    case PropertyNotify:
        if (e->property.atom == x_atom("_NET_WM_STATE"))
            read_state(p);
        break;
    case ClientMessage:
        message(p, &e->client);
        break;
    default:
        break;
    }
}

/**
 * Read and handle what the server has sent.
 * @return (bool)
 */
static bool pump(void) {
    while (g_x.XPending(g_x.d)) {
        XEvent e;
        g_x.XNextEvent(g_x.d, &e);
        if (g_x.XFilterEvent(&e, 0))
            continue;
        if (e.type == GenericEvent) {
            xi_event(&e.cookie);
            continue;
        }
        if (e.type == shm_done) {
            picture_read(&e);
            continue;
        }
        if (e.type == MappingNotify)
            g_x.XRefreshKeyboardMapping(&e);
        if (e.type == KeyDown && e.any.window == g_x.root) {
            g_x.now = e.place.time;
            in_push((InEvent){.kind = IN_QUICK});
            continue;
        }
        if (pip_x11_event(&e))
            continue;
        PWin* p = xclip_event(&e) ? NULL : window_of(e.any.window);
        if (p)
            window_event(p, &e);
    }
    g_x.XFlush(g_x.d);
    return true;
}

/**
 * Load functions out of a library.
 * @param name (const char*)
 * @param to (void**) where they go, one after another
 * @param names (const char* const*) ends with NULL
 * @return (bool) false when one of them is missing; none is set then
 */
static bool load(const char* name, void** to, const char* const* names) {
    void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    bool ok   = lib != NULL;
    size_t n  = 0;
    for (; ok && names[n]; n++) {
        to[n] = dlsym(lib, names[n]);
        ok    = to[n] != NULL;
        if (!ok)
            LOGW("x11", "%s has no %s", name, names[n]);
    }
    for (size_t i = 0; !ok && names[i]; i++)
        to[i] = NULL;
    return ok;
}

/**
 * Load Xlib, and the extensions that are there.
 * @return (bool)
 */
static bool load_all(void) {
#define X_NAME(result, name, parameters) #name,
    static const char* const x11[]    = {X11_FUNCTIONS(X_NAME) NULL};
    static const char* const ext[]    = {XEXT_FUNCTIONS(X_NAME) NULL};
    static const char* const xi[]     = {XI_FUNCTIONS(X_NAME) NULL};
    static const char* const cursor[] = {XCURSOR_FUNCTIONS(X_NAME) NULL};
    static const char* const fixes[]  = {XFIXES_FUNCTIONS(X_NAME) NULL};
    if (!load("libX11.so.6", (void**)&g_x.XOpenDisplay, x11))
        return false;
    load("libXext.so.6", (void**)&g_x.XShmQueryExtension, ext);
    load("libXi.so.6", (void**)&g_x.XIQueryVersion, xi);
    load("libXcursor.so.1", (void**)&g_x.XcursorLibraryLoadCursor, cursor);
    if (!load("libXfixes.so.3", (void**)&g_x.XFixesHideCursor, fixes))
        load("libXfixes.so", (void**)&g_x.XFixesHideCursor, fixes);
    return true;
}

/**
 * Tell whether a window manager runs that draws title bars.
 * @return (bool)
 */
static bool find_manager(void) {
    Atom_ type;
    Buf b    = {0};
    Window w = 0;
    if (x_property(g_x.root, x_atom("_NET_SUPPORTING_WM_CHECK"), &type, &b, false) &&
        b.n >= sizeof w)
        memcpy(&w, b.p, sizeof w);
    buf_free(&b);
    failed    = false;
    bool runs = w && x_property(w, x_atom("_NET_SUPPORTING_WM_CHECK"), &type, &b, false) && !failed;
    buf_free(&b);
    return runs;
}

/**
 * Return the scale that the user has set for the text of the desktop.
 * @return (f32) device pixels per point
 */
static f32 find_scale(void) {
    const char *s = g_x.XResourceManagerString(g_x.d), *own = getenv("GDK_SCALE");
    const char* at = s ? strstr(s, "Xft.dpi:") : NULL;
    f32 k          = own ? (f32)atof(own) : at ? (f32)atof(at + 8) / 96 : 1;
    return k >= .5f && k <= 8 ? roundf(k * 20) / 20 : 1;
}

/**
 * Connect to the server.
 * @return (bool) false when there is none, or no Xlib
 */
static bool start(void) {
    int event, error, major = 2, minor = 2;
    XVisualInfo v;
    if (!getenv("DISPLAY") || !load_all() || !(g_x.d = g_x.XOpenDisplay(NULL)))
        return false;
    g_x.XSetErrorHandler(on_error);
    g_x.XSetIOErrorHandler(on_lost);
    g_x.screen = g_x.XDefaultScreen(g_x.d);
    g_x.root   = g_x.XDefaultRootWindow(g_x.d);
    if (!g_x.XMatchVisualInfo(g_x.d, g_x.screen, 24, 4, &v) || v.red_mask != 0xff0000) {
        fprintf(stderr, "browser: this display has no 24-bit colors\n");
        g_x.XCloseDisplay(g_x.d);
        return false;
    }
    visual   = v.visual;
    colormap = g_x.XCreateColormap(g_x.d, g_x.root, visual, 0);
    shm      = g_x.XShmQueryExtension && g_x.XShmQueryExtension(g_x.d);
    shm_done = shm ? g_x.XShmGetEventBase(g_x.d) : -1;
    if (g_x.XIQueryVersion &&
        g_x.XQueryExtension(g_x.d, "XInputExtension", &xi_opcode, &event, &error) &&
        g_x.XIQueryVersion(g_x.d, &major, &minor) == 0 && major * 10 + minor >= 21)
        find_wheels();
    else
        xi_opcode = 0;
    g_x.XkbSetDetectableAutoRepeat(g_x.d, 1, &event);
    g_x.dpr  = find_scale();
    g_x.self = g_x.XCreateWindow(g_x.d, g_x.root, -10, -10, 1, 1, 0, 0, 2, NULL, 0, NULL);
    g_x.XSelectInput(g_x.d, g_x.self, PropertyChangeMask);
    managed = find_manager();
    xclip_settings();
    xim_start();
    return true;
}

/**
 * Leave the server.
 * @return (void)
 */
static void stop(void) {
    if (held.p)
        hold_pointer(held.p, false);
    xim_stop();
    xclip_free();
    vec_free(&wheels);
    g_x.XCloseDisplay(g_x.d);
}

/**
 * Return the descriptor to wait on.
 * @return (int)
 */
static int descriptor(void) { return g_x.XConnectionNumber(g_x.d); }

/**
 * Return when pump has to run: at once when Xlib has read events already.
 * @return (f64)
 */
static f64 due(void) { return g_x.XPending(g_x.d) ? 0 : INFINITY; }

/**
 * Tell the input method where the caret is.
 * @param p (PWin*)
 * @param r (Rect) window points; empty: nothing takes text
 * @param reset (bool)
 * @return (void)
 */
static void caret(PWin* p, Rect r, bool reset) {
    f32 k = p->w->dpr;
    xim_caret(((XWin*)p->on)->ic, (Rect){r.x * k, r.y * k, r.w * k, r.h * k}, reset);
}

/**
 * Ring the bell.
 * @return (void)
 */
static void beep(void) { g_x.XBell(g_x.d, 0); }

/**
 * Change the size of a window.
 * @param p (PWin*)
 * @param w (f32) points
 * @param h (f32)
 * @return (void)
 */
static void set_size(PWin* p, f32 w, f32 h) {
    g_x.XResizeWindow(g_x.d, ((XWin*)p->on)->id, (unsigned)lroundf(w * p->w->dpr),
                      (unsigned)lroundf(h * p->w->dpr));
}

/**
 * Tell whether the desktop is dark.
 * @return (int) -1: it does not say
 */
static int is_dark(void) { return g_x.has_dark ? g_x.dark : -1; }

/**
 * Return the name of a window for programs that open a dialog over it.
 * @param p (PWin*)
 * @return (const char*) valid until the next call
 */
static const char* parent_name(PWin* p) {
    static char name[32];
    snprintf(name, sizeof name, "x11:%lx", ((XWin*)p->on)->id);
    return name;
}

const Screen screen_x11 = {.name        = "x11",
                           .start       = start,
                           .stop        = stop,
                           .fd          = descriptor,
                           .pump        = pump,
                           .due         = due,
                           .open        = open_window,
                           .close       = close_window,
                           .title       = set_title,
                           .cursor      = set_cursor,
                           .drag        = drag_window,
                           .resize      = resize_window,
                           .state       = set_state,
                           .frame       = free_frame,
                           .show        = show,
                           .own         = xclip_own,
                           .own_picture = xclip_own_picture,
                           .disown      = xclip_disown,
                           .read        = xclip_read,
                           .caret       = caret,
                           .beep        = beep,
                           .size        = set_size,
                           .dark        = is_dark,
                           .parent      = parent_name,
                           .grab        = xquick_grab,
                           .lend        = xclip_lend,
                           .hold        = hold_pointer};
