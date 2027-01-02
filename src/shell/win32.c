#include "win32.h"
#include "links.h"
#include "release.h"
#include "drive.h"
#include "keydown.h"
#include "os.h"
#include "media.h"
#include "mirror.h"
#include <math.h>
#include <stdio.h>

#define CLASS_NAME L"GigaBrowse"
#define OWNER_CLASS L"GigaBrowseProfile"
#define MIN_W 420
#define MIN_H 240

enum { TIMER_ROUND = 1 };

bool w32_running;
static bool ending;
static int waits;
static f64 pump_at;
static HWND owner;
static HANDLE bell_timer;
static PWin* late;

/**
 * Convert UTF-8 to allocated UTF-16.
 * @param s (Str)
 * @return (WCHAR*)
 */
WCHAR* w32_wide(Str s) {
    WCHAR* out                 = xcalloc(utf8_to_utf16_len(s) + 1, sizeof *out);
    out[utf8_to_utf16(s, out)] = 0;
    return out;
}

/**
 * Append UTF-16 as UTF-8.
 * @param s (const WCHAR*)
 * @param n (int) below 0: up to its NUL
 * @param out (Buf*)
 * @return (void)
 */
void w32_utf8(const WCHAR* s, int n, Buf* out) {
    utf16_to_utf8(s, n < 0 ? wcslen(s) : (size_t)n, out);
}

/**
 * Bring a part of a window to the screen as its layers are now.
 * @param w (Win*)
 * @param d (Rect) window points
 * @return (void)
 */
static void show(Win* w, Rect d) {
    PWin* p = w->plat;
    if (!p->view.px)
        return;
    layers_compose(w, &p->layers, &p->view, d);
    f32 k  = w->dpr;
    RECT r = {(LONG)floorf(d.x * k), (LONG)floorf(d.y * k), (LONG)ceilf((d.x + d.w) * k),
              (LONG)ceilf((d.y + d.h) * k)};
    w32_show(p, &r);
}

/**
 * Draw a frame of a window.
 * @param w (Win*)
 * @return (void)
 */
static void tick(Win* w) {
    PWin* p = w->plat;
    app_enter(w->owner);
    f64 now = now_ms(), dt = p->ticked > 0 ? MIN(now - p->ticked, 50) : 16;
    p->ticked = now;
    if (drive_file)
        drive_frame();
    if (w->plat != p)
        return;
    w32_glide(p, dt);
    if (w->plat != p)
        return;
    Rect d;
    if (layers_draw(w, &p->layers, &d))
        show(w, d);
    app_painted(w);
    if (w->plat == p)
        w32_ime_when(p);
}

/**
 * Tell whether a window has to be drawn again.
 * @param w (Win*)
 * @return (bool)
 */
static bool wants(Win* w) {
    const PWin* p = w->plat;
    if (!p || IsIconic(p->hwnd))
        return false;
    return (win_wants_frame(w) || p->pan.on || p->glide.x != 0 || p->glide.y != 0 ||
            drive_wants_frame());
}

/**
 * Draw a frame of every window that wants one.
 * @return (void)
 */
void plat_tick(void) {
    KEEP_APP;
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            if (wants(a->wins.p[i]))
                tick(a->wins.p[i]);
    }
}

/**
 * Show what has changed in a window now, not with the next frame.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_flush(Win* w) {
    KEEP_APP;
    if (w32_running && w->plat)
        tick(w);
    app_enter(kept_app);
}

/**
 * Ask for a run of the event pump; frames are looked for by the loop.
 * @return (void)
 */
void plat_wake(void) { pump_at = 0; }

/**
 * Draw the frames of the windows of an App that are due and whose screen takes them.
 * @param a (const App*)
 * @param next (f64) when there is something else to do
 * @return (f64) when to call again
 */
static f64 tick_due(const App* a, f64 next) {
    for (size_t i = 0; i < a->wins.n; i++) {
        Win* w = a->wins.p[i];
        if (!wants(w))
            continue;
        PWin* p = w->plat;
        f64 due = p->ticked + w32_period(p->hwnd) - .5;
        if (now_ms() < due)
            next = MIN(next, due);
        else if (p->gpu.free || !p->gpu.ready || now_ms() - p->ticked > 100) {
            tick(w);
            next = 0;
        } else {
            late = p;
            next = MIN(next, p->ticked + 100);
        }
    }
    return next;
}

static bool pumping;

/**
 * Do what is due: events of a script, the pages, frames.
 * @return (f64) when to call again
 */
static f64 round_once(void) {
    KEEP_APP;
    if (drive_file)
        w32_script_run();
    f64 now = now_ms(), next = now + 1000;
    if (!pumping && now >= pump_at) {
        pumping = true;
        frame_log.pumps++;
        pump_at = INFINITY;
        f64 due = apps_pump(8);
        pump_at = MIN(pump_at, due);
        w32_taskbar_round();
        pumping = false;
    }
    late             = NULL;
    EACH_APP(a) next = tick_due(a, next);
    if (drive_file && !w32_script.resting)
        next = MIN(next, now_ms() + 4);
    return pumping ? next : MIN(next, pump_at);
}

/**
 * Do what is due while a loop of the system has the thread.
 * @return (void)
 */
void w32_round(void) { round_once(); }

/**
 * Note that a loop of the system begins, and have a timer call us in it.
 * @return (void)
 */
void w32_wait_begin(void) {
    w32_script.now = false;
    if (!waits++)
        SetTimer(owner, TIMER_ROUND, USER_TIMER_MINIMUM, NULL);
}

/**
 * Note that a loop of the system has ended.
 * @return (void)
 */
void w32_wait_end(void) {
    if (!--waits)
        KillTimer(owner, TIMER_ROUND);
    plat_wake();
}

/**
 * Sleep until the bell of the browser rings, a message comes or it is time.
 * @param when (f64) of now_ms()
 * @return (void)
 */
static void rest(f64 when) {
    enum { BELLS = 32 };

    HANDLE on[BELLS + 2];
    int fds[BELLS];
    DWORD n  = 0, bells;
    f64 left = CLAMP(when - now_ms(), 0, 1000);
    if (left < .02)
        return;
    for (const int all = apps_bells(fds, BELLS); (int)n < all; n++)
        on[n] = (HANDLE)(intptr_t)fds[n];
    bells             = n;
    LARGE_INTEGER due = {.QuadPart = -(LONGLONG)(left * 10000)};
    if (bell_timer && SetWaitableTimer(bell_timer, &due, 0, NULL, NULL, FALSE))
        on[n++] = bell_timer;
    if (late)
        on[n++] = late->gpu.ready;
    DWORD r =
        MsgWaitForMultipleObjectsEx(n, on, (DWORD)ceil(left), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (r >= WAIT_OBJECT_0 + n)
        return;
    if (late && on[r - WAIT_OBJECT_0] == late->gpu.ready)
        late->gpu.free = true;
    if (r - WAIT_OBJECT_0 < bells)
        plat_wake();
}

/**
 * Do nothing: the loop waits for the network of every browser.
 * @param watch (void**)
 * @param b (Browser*)
 * @return (void)
 */
void plat_net_watch(void** watch, Browser* b) {}

/**
 * Count the windows that are open, the private ones too.
 * @return (size_t)
 */
static size_t open_windows(void) {
    size_t n = 0;
    EACH_APP(a) n += a->wins.n;
    return n;
}

/**
 * Close what was left open when there is no window any more, or ask for one again.
 * @return (void)
 */
static void last_window(void) {
    if (open_windows() || ending || drive_file)
        return;
    if (app_ask_quit())
        ending = true;
    else {
        app_enter(app_home());
        win_new(NULL, true);
    }
}

/**
 * Handle the messages that are there, but not longer than a frame may wait.
 * @return (void)
 */
static void messages(void) {
    f64 until = now_ms() + 6;
    MSG m;
    while (!ending && now_ms() < until && PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT)
            ending = true;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

/**
 * Do what is due and wait for more for up to 10 ms: for a script that is asked something.
 * @return (void)
 */
void plat_turn(void) {
    w32_script.now = false;
    f64 next       = round_once();
    messages();
    rest(MIN(next, now_ms() + 10));
}

/**
 * Tell whether a key that went down is a way to leave a page: Escape, F5, or Control or Alt with a
 * key that closes, loads again or goes back.
 * @param key (WPARAM)
 * @return (bool)
 */
static bool leaves(WPARAM key) {
    static const struct {
        int with, key;
    } ways[] = {{VK_CONTROL, 'W'},  {VK_CONTROL, 'R'},   {VK_CONTROL, VK_F4},
                {VK_MENU, VK_LEFT}, {VK_MENU, VK_RIGHT}, {VK_MENU, VK_F4}};

    if (key == VK_ESCAPE || key == VK_F5)
        return true;
    for (size_t i = 0; i < ARRAY_LEN(ways); i++)
        if (GetAsyncKeyState(ways[i].with) < 0 && GetAsyncKeyState(ways[i].key) < 0)
            return true;
    return false;
}

/**
 * Look, while a script keeps the main thread, whether the user has pressed a key or the mouse in
 * the meantime.
 * @return (int) WAITS_
 */
int plat_user_waits(void) {
    static const UINT presses[] = {WM_KEYDOWN, WM_SYSKEYDOWN, WM_LBUTTONDOWN, WM_NCLBUTTONDOWN};
    int r                       = WAITS_NOT;
    if (drive_asks())
        return drive_waits() ? WAITS_TO_LEAVE : WAITS_NOT;
    for (size_t i = 0; i < ARRAY_LEN(presses); i++) {
        MSG m;
        if (!PeekMessageW(&m, NULL, presses[i], presses[i], PM_NOREMOVE | PM_QS_INPUT))
            continue;
        r = WAITS;
        if (i < 2 && leaves(m.wParam))
            return WAITS_TO_LEAVE;
    }
    return r;
}

static VEC(MSG) kept_msgs;

/**
 * Handle a message while the notice about a stuck page is shown.
 * @param m (const MSG*)
 * @param keep (bool*) set when it is to be handled later
 * @return (int) STUCK_
 */
static int stuck_message(const MSG* m, bool* keep) {
    if (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN) {
        const WPARAM k = m->wParam;
        if (GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0) {
            if (k == VK_ESCAPE || k == VK_RETURN || k == VK_SPACE)
                return stuck_key(k == VK_ESCAPE ? SK_STOP : SK_PRESS);
            if (k == VK_TAB || k == VK_LEFT || k == VK_RIGHT)
                return stuck_key(SK_NEXT);
        }
        *keep = true;
        return leaves(k) ? STUCK_STOP : STUCK_GO_ON;
    }
    const bool down = m->message == WM_LBUTTONDOWN || m->message == WM_LBUTTONDBLCLK;
    if (!down && m->message != WM_LBUTTONUP && m->message != WM_MOUSEMOVE) {
        *keep = m->message == WM_NCLBUTTONDOWN;
        return *keep ? STUCK_STOP : STUCK_GO_ON;
    }
    PWin* p = (PWin*)GetWindowLongPtrW(m->hwnd, GWLP_USERDATA);
    if (!p || !p->w)
        return STUCK_GO_ON;
    return stuck_pointer(p->w,
                         down                         ? 1
                         : m->message == WM_LBUTTONUP ? -1
                                                      : 0,
                         (f32)GET_X_LPARAM(m->lParam) / p->w->dpr,
                         (f32)GET_Y_LPARAM(m->lParam) / p->w->dpr, keep);
}

/**
 * Hand the keys and clicks that came to the notice about a stuck page.
 * @param w (Win*)
 * @return (int) STUCK_
 */
int plat_stuck_turn(Win* w) {
    int say = STUCK_GO_ON;
    MSG m;
    while (w32_running && say == STUCK_GO_ON &&
           PeekMessageW(&m, NULL, 0, 0, PM_REMOVE | PM_QS_INPUT)) {
        bool keep = false;
        say       = stuck_message(&m, &keep);
        if (keep && kept_msgs.n < 256)
            vec_push(&kept_msgs, m);
    }
    return say;
}

/**
 * Give the messages back that were not for the notice.
 * @return (void)
 */
void plat_stuck_end(void) {
    for (size_t i = 0; i < kept_msgs.n; i++)
        PostMessageW(kept_msgs.p[i].hwnd, kept_msgs.p[i].message, kept_msgs.p[i].wParam,
                     kept_msgs.p[i].lParam);
    kept_msgs.n = 0;
}

/**
 * Paint one layer of a window now and show it, also in the middle of a frame.
 * @param w (Win*)
 * @param l (LayerId) none that shows a page
 * @return (void)
 */
void plat_paint_layer(Win* w, LayerId l) {
    PWin* p = w->plat;
    Rect damage;
    if (p && layers_draw_one(w, &p->layers, l, &damage))
        show(w, damage);
}

/**
 * Handle events until a function says that it is enough.
 * @param going (bool (*)(void))
 * @return (void)
 */
void plat_nest(bool (*going)(void)) {
    const bool was = pumping;
    pumping        = false;
    plat_wake();
    while (w32_running && !ending && going()) {
        const f64 next = round_once();
        messages();
        if (going())
            rest(next);
    }
    pumping = was;
    plat_wake();
}

/**
 * Return how thick the border is by which the user sizes a window.
 * @param hwnd (HWND)
 * @return (int) device pixels
 */
static int border_of(HWND hwnd) {
    UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
           GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

/**
 * WM_NCCALCSIZE: our picture has the place of the title bar.
 * @param p (PWin*)
 * @param lp (LPARAM) the frame, which becomes the client area
 * @return (LRESULT)
 */
static LRESULT client_area(PWin* p, LPARAM lp) {
    RECT* r = (RECT*)lp;
    if (p->w && p->w->fullscreen)
        return 0;
    LONG top = r->top;
    DefWindowProcW(p->hwnd, WM_NCCALCSIZE, FALSE, lp);
    r->top = top;
    if (!IsZoomed(p->hwnd))
        return 0;
    r->top += border_of(p->hwnd);
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &mi);
    for (UINT edge = ABE_LEFT; edge <= ABE_BOTTOM; edge++) {
        APPBARDATA bar = {.cbSize = sizeof bar, .uEdge = edge, .rc = mi.rcMonitor};
        if (!SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar))
            continue;
        r->left += edge == ABE_LEFT;
        r->top += edge == ABE_TOP;
        r->right -= edge == ABE_RIGHT;
        r->bottom -= edge == ABE_BOTTOM;
    }
    return 0;
}

/**
 * WM_NCHITTEST: tell what a point is to the system.
 * @param p (PWin*)
 * @param lp (LPARAM)
 * @return (LRESULT)
 */
static LRESULT frame_part(PWin* p, LPARAM lp) {
    LRESULT hit = DefWindowProcW(p->hwnd, WM_NCHITTEST, 0, lp);
    if (hit != HTCLIENT || !p->w || p->w->fullscreen)
        return hit;
    POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    RECT c;
    ScreenToClient(p->hwnd, &pt);
    GetClientRect(p->hwnd, &c);
    f32 k   = p->w->dpr;
    HitId h = chrome_hit(p->w, mirror_x(p->w, (f32)pt.x / k), (f32)pt.y / k);
    int b = border_of(p->hwnd), top = h.kind == H_CAPTION ? b / 3 : b;
    if (!IsZoomed(p->hwnd) && pt.y < top)
        return pt.x < b ? HTTOPLEFT : pt.x >= c.right - b ? HTTOPRIGHT : HTTOP;
    if (h.kind == H_CAPTION)
        return h.i == CAPTION_MIN ? HTMINBUTTON : h.i == CAPTION_MAX ? HTMAXBUTTON : HTCLOSE;
    return h.kind == H_TITLEBAR ? HTCAPTION : HTCLIENT;
}

/**
 * Pass the size and scale of a window on to its model, and draw it.
 * @param p (PWin*)
 * @return (void)
 */
static void resized(PWin* p) {
    RECT c;
    Win* w = p->w;
    if (!w || !GetClientRect(p->hwnd, &c) || c.right < 1 || c.bottom < 1 || IsIconic(p->hwnd))
        return;
    f32 k = (f32)GetDpiForWindow(p->hwnd) / 96;
    if (w->zoomed != (IsZoomed(p->hwnd) != 0)) {
        w->zoomed = !w->zoomed;
        win_dirty(w, DIRTY(L_CAPTION));
    }
    if (p->view.w == c.right && p->view.h == c.bottom && w->dpr == k)
        return;
    w32_view_size(p, c.right, c.bottom);
    win_resize(w, (f32)c.right / k, (f32)c.bottom / k, k);
    p->layers.shown[L_PAGE] = false;
    layers_draw(w, &p->layers, &(Rect){0});
    if (!p->view.px || w->plat != p)
        return;
    layers_compose(w, &p->layers, &p->view, (Rect){0, 0, w->w, w->h});
    w32_show(p, &c);
}

/**
 * WM_DPICHANGED: take the place that the system suggests on the other screen.
 * @param p (PWin*)
 * @param lp (LPARAM)
 * @return (void)
 */
static void dpi_changed(PWin* p, LPARAM lp) {
    const RECT* r = (const RECT*)lp;
    SetWindowPos(p->hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    resized(p);
}

/**
 * Close a window as its user does: the last one ends the program, once the pages agree.
 * @param p (PWin*)
 * @return (void)
 */
static void close_asked(PWin* p) {
    if (open_windows() == 1)
        plat_quit();
    else if (win_may_end(p->w))
        plat_window_close(p->w);
}

/**
 * Do what a mouse or a keyboard with keys of its own for browsers asks for.
 * @param w (Win*)
 * @param lp (LPARAM) of WM_APPCOMMAND
 * @return (bool)
 */
static bool app_command(Win* w, LPARAM lp) {
    static const struct {
        int key, cmd;
    } map[] = {{APPCOMMAND_BROWSER_BACKWARD, CMD_BACK},
               {APPCOMMAND_BROWSER_FORWARD, CMD_FORWARD},
               {APPCOMMAND_BROWSER_REFRESH, CMD_RELOAD},
               {APPCOMMAND_BROWSER_STOP, CMD_STOP},
               {APPCOMMAND_BROWSER_SEARCH, CMD_LOCATION},
               {APPCOMMAND_BROWSER_FAVORITES, CMD_BOOKMARKS},
               {APPCOMMAND_BROWSER_HOME, CMD_HOME},
               {APPCOMMAND_NEW, CMD_NEW_WINDOW},
               {APPCOMMAND_OPEN, CMD_OPEN_FILE},
               {APPCOMMAND_CLOSE, CMD_CLOSE_TAB},
               {APPCOMMAND_FIND, CMD_FIND},
               {APPCOMMAND_SAVE, CMD_SAVE_PAGE}};

    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        if (map[i].key == GET_APPCOMMAND_LPARAM(lp)) {
            win_command(w, map[i].cmd);
            plat_wake();
            return true;
        }
    return false;
}

/**
 * Handle what concerns the frame, the size and the state of a window.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @param out (LRESULT*)
 * @return (bool) false: the system does the rest
 */
static bool frame_message(PWin* p, UINT msg, WPARAM wp, LPARAM lp, LRESULT* out) {
    switch (msg) {
    case WM_NCCALCSIZE:
        *out = client_area(p, lp);
        return true;
    case WM_NCHITTEST:
        *out = frame_part(p, lp);
        return true;
    case WM_NCACTIVATE:
        *out = DefWindowProcW(p->hwnd, msg, wp, -1);
        return true;
    case WM_ACTIVATE:
        DwmExtendFrameIntoClientArea(p->hwnd, &(MARGINS){0, 0, 1, 0});
        win_set_key(p->w, LOWORD(wp) != WA_INACTIVE);
        p->alt = false;
        plat_wake();
        return false;
    case WM_GETMINMAXINFO: {
        f32 k                             = (f32)GetDpiForWindow(p->hwnd) / 96;
        ((MINMAXINFO*)lp)->ptMinTrackSize = (POINT){(LONG)(MIN_W * k), (LONG)(MIN_H * k)};
        return true;
    }
    case WM_SIZE:
        resized(p);
        app.session_due = app.session_due ? app.session_due : now_ms() + 1000;
        return true;
    case WM_MOVE:
        app.session_due = app.session_due ? app.session_due : now_ms() + 1000;
        return true;
    case WM_DPICHANGED:
        dpi_changed(p, lp);
        return true;
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
        w32_wait_begin();
        return false;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
        w32_wait_end();
        return false;
    default:
        return false;
    }
}

/**
 * Show again what a window has under a part that was covered.
 * @param p (PWin*)
 * @return (void)
 */
static void paint(PWin* p) {
    PAINTSTRUCT ps;
    BeginPaint(p->hwnd, &ps);
    if (p->view.px && !p->gpu.chain)
        BitBlt(ps.hdc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left,
               ps.rcPaint.bottom - ps.rcPaint.top, p->dc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
    EndPaint(p->hwnd, &ps);
}

/**
 * Handle the other messages of a window.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @param out (LRESULT*)
 * @return (bool) false: the system does the rest
 */
static bool other_message(PWin* p, UINT msg, WPARAM wp, LPARAM lp, LRESULT* out) {
    switch (msg) {
    case WM_PAINT:
        paint(p);
        return true;
    case WM_ERASEBKGND:
        *out = 1;
        return true;
    case WM_CLOSE:
        close_asked(p);
        return true;
    case WM_SYSCOMMAND:
        return (wp & 0xFFF0) == SC_KEYMENU && lp != ' ';
    case WM_APPCOMMAND:
        *out = app_command(p->w, lp);
        return *out != 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        w32_look();
        return false;
    case WM_QUERYENDSESSION:
    case WM_ENDSESSION:
        app_enter(app_home());
        if (wp || msg == WM_QUERYENDSESSION)
            app_save_session();
        *out = TRUE;
        return true;
    case WM_GETOBJECT:
        *out = w32_uia(p, wp, lp);
        return *out != 0;
    case W32_UIA_ACT:
        w32_uia_act(p, wp, lp);
        return true;
    default:
        return false;
    }
}

/**
 * Window procedure of the windows.
 * @param hwnd (HWND)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (LRESULT)
 */
static LRESULT on_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PWin* p     = (PWin*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    LRESULT out = 0;
    if (msg == WM_NCCREATE) {
        p       = ((CREATESTRUCTW*)lp)->lpCreateParams;
        p->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
    }
    if (!p || !p->w || !w32_running)
        return p && msg == WM_NCCALCSIZE ? client_area(p, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    if (w32_taskbar_message(msg))
        return 0;
    KEEP_APP;
    app_enter(p->w->owner);
    if (frame_message(p, msg, wp, lp, &out) || other_message(p, msg, wp, lp, &out) ||
        w32_input(p, msg, wp, lp, &out))
        return out;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/**
 * Return the hidden window that hears of the system.
 * @return (HWND) NULL before the start and after the end
 */
HWND w32_owner(void) { return w32_running ? owner : NULL; }

enum { SENT_TABS, SENT_WINDOW, SENT_PRIVATE };

/**
 * Open the addresses that another copy of the browser was started with, never in a private window.
 * @param text (Str) one a line
 * @param how (ULONG_PTR) SENT_
 * @return (void)
 */
static void open_sent(Str text, ULONG_PTR how) {
    KEEP_APP;
    app_enter(app_home());
    if (how == SENT_PRIVATE) {
        VEC(Str) all = {0};
        for (Str left = text, one; left.n;) {
            const ptrdiff_t end = str_find_ch(left, '\n');
            one                 = end < 0 ? left : str_sub(left, 0, (size_t)end);
            left                = end < 0 ? S("") : str_sub(left, (size_t)end + 1, left.n);
            if (one.n && !str_starts(one, S("about:")))
                vec_push(&all, one);
        }
        open_private(all.p, (int)all.n);
        vec_free(&all);
        app_enter(app_private());
        plat_window_raise(app_front());
        plat_wake();
        return;
    }
    Win* w   = how == SENT_WINDOW ? NULL : win_main();
    bool any = false;
    for (size_t i = 0; i < text.n;) {
        size_t e = i;
        while (e < text.n && text.p[e] != '\n')
            e++;
        Str s = str_sub(text, i, e);
        i     = e + 1;
        Buf u = {0};
        if (!str_starts(s, S("about:")) && omni_classify(s, app.prof.set.engine, &u) == OMNI_URL) {
            any = true;
            if (how == SENT_TABS)
                link_arrived(buf_str(&u), S(""));
            else
                win_open(w ? w : (w = win_new(NULL, false)), buf_str(&u), true, -1);
        }
        buf_free(&u);
    }
    if (!any) {
        w = w ? w : win_new(NULL, false);
        win_open(w, S(""), true, -1);
    }
    if (w && !(any && how == SENT_TABS))
        plat_window_raise(w);
    plat_wake();
}

/**
 * Window procedure of the hidden window: timers, and what other copies of the browser send.
 * @param hwnd (HWND)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (LRESULT)
 */
static LRESULT on_owner(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER && w32_running) {
        w32_round();
        return 0;
    }
    if (msg == WM_HOTKEY && w32_running) {
        if (!waits)
            quick_summon();
        plat_wake();
        return 0;
    }
    if (msg == WM_COPYDATA && w32_running) {
        const COPYDATASTRUCT* d = (const COPYDATASTRUCT*)lp;
        if (waits || app.in_page || d->cbData > 1 << 16)
            return FALSE;
        char* text = str_dupz(str_n(d->lpData, d->cbData));
        open_sent(str_c(text), d->dwData);
        free(text);
        return TRUE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/**
 * Give the addresses of this start to the browser that has the profile.
 * @param dir (const char*)
 * @param urls (const Str*)
 * @param n (int)
 * @return (bool) false when it does not answer
 */
bool plat_hand_over(const char* dir, const Str* urls, int n) {
    Buf full = {0}, text = {0};
    if (!os_full_path(dir, &full))
        return false;
    WCHAR* title = w32_wide(str_c(full.p));
    HWND to      = FindWindowExW(HWND_MESSAGE, NULL, OWNER_CLASS, title);
    DWORD_PTR ok = 0;
    DWORD pid;
    for (int i = 0; i < n; i++) {
        Buf path  = {0};
        char* one = str_dupz(urls[i]);
        bool file = os_readable(one) && os_full_path(one, &path);
        buf_puts(&text, file ? str_c(path.p) : urls[i]);
        buf_putc(&text, '\n');
        buf_free(&path);
        free(one);
    }
    COPYDATASTRUCT d = {.dwData = start_private  ? SENT_PRIVATE
                                  : start_window ? SENT_WINDOW
                                                 : SENT_TABS,
                        .cbData = (DWORD)text.n,
                        .lpData = text.p};
    if (to) {
        GetWindowThreadProcessId(to, &pid);
        AllowSetForegroundWindow(pid);
        SendMessageTimeoutW(to, WM_COPYDATA, 0, (LPARAM)&d, SMTO_ABORTIFHUNG, 5000, &ok);
    }
    free(title);
    buf_free(&full);
    buf_free(&text);
    return ok != 0;
}

/**
 * Return the frame for a new window: the one it had, if a screen shows it, else one in the middle
 * of the screen, each a little further.
 * @param frame (const Rect*) or NULL
 * @param quick (const Win*) a quick window, which has a size of its own; or NULL
 * @return (RECT)
 */
static RECT first_frame(const Rect* frame, const Win* quick) {
    if (frame && frame->w >= 300 && frame->h >= 200) {
        RECT r   = {(LONG)frame->x, (LONG)frame->y, (LONG)(frame->x + frame->w),
                    (LONG)(frame->y + frame->h)};
        RECT bar = {r.left, r.top, r.right, r.top + 30};
        if (MonitorFromRect(&bar, MONITOR_DEFAULTTONULL))
            return r;
    }
    PWin* before    = w32_front();
    HMONITOR screen = before ? MonitorFromWindow(before->hwnd, MONITOR_DEFAULTTONEAREST)
                             : MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi  = {.cbSize = sizeof mi};
    GetMonitorInfoW(screen, &mi);
    f32 k   = (f32)(before ? GetDpiForWindow(before->hwnd) : GetDpiForSystem()) / 96;
    LONG aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top;
    LONG w    = MIN((LONG)((quick ? quick->w : 1280) * k), aw * 86 / 100),
         h    = MIN((LONG)((quick ? quick->h : 860) * k), ah * 9 / 10);
    LONG step = (LONG)(24 * k) * (LONG)((open_windows() - 1) % 8);
    LONG x    = MIN(mi.rcWork.left + (aw - w) / 2 + step, mi.rcWork.right - w);
    LONG y    = MIN(mi.rcWork.top + (ah - h) * 2 / 5 + step, mi.rcWork.bottom - h);
    return (RECT){x, y, x + w, y + h};
}

/**
 * Create the window of w and show it.
 * @param w (Win*)
 * @param frame (const Rect*) NULL for the default place
 * @return (void)
 */
void plat_window_open(Win* w, const Rect* frame) {
    if (!w32_running)
        return;
    PWin* p = xcalloc(1, sizeof *p);
    RECT r  = first_frame(frame, w->quick ? w : NULL);
    p->w    = w;
    w->plat = p;
    CreateWindowExW(0, CLASS_NAME, L"" APP_NAME, WS_OVERLAPPEDWINDOW, r.left, r.top,
                    r.right - r.left, r.bottom - r.top, NULL, NULL, GetModuleHandleW(NULL), p);
    if (!p->hwnd) {
        fprintf(stderr, "browser: no window: error %lu\n", GetLastError());
        exit(1);
    }
    w32_look_window(p->hwnd);
    DwmExtendFrameIntoClientArea(p->hwnd, &(MARGINS){0, 0, 1, 0});
    SetWindowPos(p->hwnd, NULL, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    w32_drop_on(p);
    resized(p);
    w->key = false;
    if (drive_asks())
        return;
    ShowWindow(p->hwnd, drive_file ? SW_SHOWNOACTIVATE : SW_SHOW);
}

/**
 * Bring a window to the front and give it the keyboard.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_raise(Win* w) {
    PWin* p = w->plat;
    if (!p || drive_asks())
        return;
    if (IsIconic(p->hwnd))
        ShowWindow(p->hwnd, SW_RESTORE);
    SetForegroundWindow(p->hwnd);
}

/**
 * Bring a window to the front after a click on a notification.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_front(Win* w) { plat_window_raise(w); }

/**
 * Close the window of w; w is freed later.
 * @param w (Win*)
 * @return (void)
 */
void plat_window_close(Win* w) {
    PWin* p = w->plat;
    if (p) {
        late    = NULL;
        p->w    = NULL;
        w->plat = NULL;
        w32_uia_off(p);
        w32_drop_off(p);
        SetWindowLongPtrW(p->hwnd, GWLP_USERDATA, 0);
        w32_show_free(p);
        DestroyWindow(p->hwnd);
        layers_free(&p->layers);
        free(p);
    }
    win_free(w);
}

/**
 * Set the title of a window, up to 200 bytes; an empty one shows the application's name.
 * @param w (Win*)
 * @param title (const char*)
 * @return (void)
 */
void plat_window_title(Win* w, const char* title) {
    PWin* p = w->plat;
    if (!p)
        return;
    Buf b = {0};
    if (title && *title)
        buf_printf(&b, STR_FMT " - ", STR_ARG(str_cut(str_c(title), 200)));
    buf_puts(&b, S(APP_NAME));
    WCHAR* t = w32_wide(buf_str(&b));
    SetWindowTextW(p->hwnd, t);
    free(t);
    buf_free(&b);
}

/**
 * Store the frame of a window as it is when it is neither maximized nor in full screen.
 * @param w (Win*)
 * @param out (Rect*) device pixels
 * @return (bool) false without one
 */
bool plat_window_frame(Win* w, Rect* out) {
    PWin* p = w->plat;
    if (!p)
        return false;
    WINDOWPLACEMENT at = {.length = sizeof at};
    RECT r;
    GetWindowRect(p->hwnd, &r);
    if (w->fullscreen)
        at = p->before;
    else if (IsZoomed(p->hwnd) || IsIconic(p->hwnd))
        GetWindowPlacement(p->hwnd, &at);
    if (!IsRectEmpty(&at.rcNormalPosition)) {
        MONITORINFO mi = {.cbSize = sizeof mi};
        r              = at.rcNormalPosition;
        GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
        OffsetRect(&r, mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top);
    }
    *out = (Rect){(f32)r.left, (f32)r.top, (f32)(r.right - r.left), (f32)(r.bottom - r.top)};
    return true;
}

/**
 * Let the system move the window with the button that is down.
 * @param w (Win*)
 * @return (void)
 */
void plat_drag_window(Win* w) {
    PWin* p = w->plat;
    if (!p || w32_script.now)
        return;
    POINT at;
    GetCursorPos(&at);
    ReleaseCapture();
    SendMessageW(p->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(at.x, at.y));
}

/**
 * Maximize a window or make it as large as before.
 * @param w (Win*)
 * @return (void)
 */
void plat_titlebar_double_click(Win* w) { plat_caption(w, CAPTION_MAX); }

/**
 * Do what a button of the window is for.
 * @param w (Win*)
 * @param button (int) CaptionButton
 * @return (void)
 */
void plat_caption(Win* w, int button) {
    PWin* p = w->plat;
    if (!p)
        return;
    WPARAM what = button == CAPTION_MIN     ? SC_MINIMIZE
                  : button == CAPTION_CLOSE ? SC_CLOSE
                  : IsZoomed(p->hwnd)       ? SC_RESTORE
                                            : SC_MAXIMIZE;
    PostMessageW(p->hwnd, WM_SYSCOMMAND, what, 0);
}

/**
 * Enter or leave full screen.
 * @param w (Win*)
 * @return (void)
 */
void plat_fullscreen(Win* w) {
    PWin* p = w->plat;
    if (!p)
        return;
    LONG style = GetWindowLongW(p->hwnd, GWL_STYLE);
    UINT how   = SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED;
    if (!w->fullscreen) {
        MONITORINFO mi   = {.cbSize = sizeof mi};
        p->before.length = sizeof p->before;
        GetWindowPlacement(p->hwnd, &p->before);
        GetMonitorInfoW(MonitorFromWindow(p->hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        w->fullscreen = true;
        SetWindowLongW(p->hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        RECT r = mi.rcMonitor;
        SetWindowPos(p->hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     how & ~SWP_NOZORDER);
    } else {
        w->fullscreen = false;
        SetWindowLongW(p->hwnd, GWL_STYLE, (style | WS_OVERLAPPEDWINDOW) & ~WS_MAXIMIZE);
        SetWindowPlacement(p->hwnd, &p->before);
        SetWindowPos(p->hwnd, NULL, 0, 0, 0, 0, how | SWP_NOMOVE | SWP_NOSIZE);
    }
    p->view.w = 0;
    resized(p);
}

/**
 * Refuse: the pointer cannot be held here yet.
 * @param w (Win*)
 * @param on (bool)
 * @return (bool) false
 */
bool plat_hold_pointer(Win* w, bool on) { return false; }

/**
 * Read the game controllers: there are none here.
 * @param out (PadState*)
 * @return (u32) 0
 */
u32 plat_pads(PadState* out) { return 0; }

/**
 * Shake a controller: there are none here.
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
void plat_rumble(int pad, f32 strong, f32 weak, u32 ms) {}

/**
 * Return the window in front.
 * @return (PWin*) or NULL
 */
PWin* w32_front(void) {
    KEEP_APP;
    app_enter(app_ahead());
    return app.wins.n ? app_front()->plat : NULL;
}

/**
 * Lend out the page of a tab as it was painted last, if a layer still has it.
 * @param t (Tab*)
 * @param use (void (*)(Tab*, const Surface*))
 * @return (void)
 */
void plat_last_frame(Tab* t, void (*use)(Tab*, const Surface*)) {
    PWin* p = t->win ? t->win->plat : NULL;
    if (p)
        layers_last_frame(&p->layers, t, use);
}

/**
 * Put the layers of a window together.
 * @param w (Win*)
 * @param out (Surface*) device pixels
 * @return (bool) false when there is no window
 */
bool plat_compose(Win* w, Surface* out) {
    PWin* p = w->plat;
    if (!p)
        return false;
    layers_compose(w, &p->layers, out, (Rect){0, 0, w->w, w->h});
    return true;
}

/**
 * Do nothing: the color around pages is painted with every picture.
 * @param w (Win*)
 * @return (void)
 */
void plat_backdrop(Win* w) {}

/**
 * Do nothing: no menu lists the bookmarks.
 * @return (void)
 */
void plat_marks_changed(void) {}

/**
 * Have the system start the browser again after a crash or an update, with the same profile; the
 * session comes back by itself.
 * @return (void)
 */
static void restart_after_crash(void) {
    WCHAR line[MAX_PATH + 32];
    WCHAR* dir = w32_wide(str_c(app.prof.dir ? app.prof.dir : ""));
    if (!drive_file && swprintf(line, ARRAY_LEN(line), L"\"--profile=%ls\"", dir) > 0)
        RegisterApplicationRestart(line, 0);
    free(dir);
}

/**
 * Register the classes of our windows and make the hidden one.
 * @return (void)
 */
static void start(void) {
    HINSTANCE us  = GetModuleHandleW(NULL);
    HICON icon    = LoadIconW(us, MAKEINTRESOURCEW(1));
    WNDCLASSEXW c = {.cbSize        = sizeof c,
                     .style         = CS_HREDRAW | CS_VREDRAW,
                     .lpfnWndProc   = on_message,
                     .hInstance     = us,
                     .hIcon         = icon ? icon : LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION),
                     .hCursor       = NULL,
                     .lpszClassName = CLASS_NAME};
    RegisterClassExW(&c);
    c = (WNDCLASSEXW){
        .cbSize = sizeof c, .lpfnWndProc = on_owner, .hInstance = us, .lpszClassName = OWNER_CLASS};
    RegisterClassExW(&c);
    Buf full = {0};
    if (app.prof.dir)
        os_full_path(app.prof.dir, &full);
    WCHAR* title = w32_wide(str_c(full.n ? full.p : ""));
    owner = CreateWindowExW(0, OWNER_CLASS, title, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, us, NULL);
    free(title);
    buf_free(&full);
    bell_timer =
        CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
}

/**
 * Run the browser until it quits.
 * @return (int) the exit status
 */
int plat_run(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(NULL);
    app.own_frame = true;
    plat_media_init();
    media_set_silent(drive_file != NULL);
    start();
    w32_look();
    w32_running = true;
    w32_taskbar_begin();
    app_begin();
    w32_quick_begin();
    restart_after_crash();
    frame_log.launched = now_ms();
    while (!ending) {
        messages();
        f64 next = ending ? 0 : round_once();
        last_window();
        if (!ending)
            rest(next);
    }
    EACH_APP(a) {
        app_enter(a);
        while (app.wins.n)
            plat_window_close(vec_last(&app.wins));
    }
    app_enter(app_home());
    w32_running = false;
    app_free();
    w32_taskbar_end();
    DestroyWindow(owner);
    OleUninitialize();
    update_hand_over();
    return 0;
}

/**
 * End the program once the user has agreed; the loop sees to the rest.
 * @return (void)
 */
void plat_quit(void) {
    if (w32_running && !ending && !waits && app_ask_quit())
        ending = true;
}

/**
 * Say in a window why the browser cannot start: a program with windows has no console here.
 * @param busy (bool) another copy uses the profile, not: it cannot be written
 * @param dir (const char*)
 * @return (void)
 */
void plat_refuse_start(bool busy, const char* dir) {
    Buf b = {0};
    buf_printf(&b,
               busy ? "Another copy of the browser is running with the profile in %s, and does not "
                      "answer."
                    : "The folder of the profile cannot be written: %s",
               dir);
    WCHAR* s = w32_wide(buf_str(&b));
    MessageBoxW(NULL, s, L"" APP_NAME, MB_OK | MB_ICONERROR);
    free(s);
    buf_free(&b);
}
