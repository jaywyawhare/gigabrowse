#include "win32.h"
#include "drive.h"
#include "media.h"
#include "shell.h"

#define CLASS L"" APP_NAME "Pip"

enum { BUTTONS_GO = 1, BUTTONS_MS = 2500, LEAST_W = 180 };

static struct {
    HWND hwnd;
    POINT grab;
    f32 ratio;
    bool dragging, moved, inside;
} win;

/**
 * Return the device pixels of one point of the window.
 * @return (f32)
 */
static f32 scale(void) { return (f32)GetDpiForWindow(win.hwnd) / 96; }

/**
 * Return the free part of the screen that a rectangle is on, in points of the window.
 * @param at (const RECT*) pixels
 * @param k (f32) pixels of one point
 * @return (Rect)
 */
static Rect screen_of(const RECT* at, f32 k) {
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromRect(at, MONITOR_DEFAULTTONEAREST), &mi);
    return (Rect){(f32)mi.rcWork.left / k, (f32)mi.rcWork.top / k,
                  (f32)(mi.rcWork.right - mi.rcWork.left) / k,
                  (f32)(mi.rcWork.bottom - mi.rcWork.top) / k};
}

/**
 * Tell the shared code where the window is.
 * @return (void)
 */
static void placed(void) {
    RECT r;
    if (!win.hwnd || !GetWindowRect(win.hwnd, &r))
        return;
    const f32 k = scale();
    pip_placed((Rect){(f32)r.left / k, (f32)r.top / k, (f32)(r.right - r.left) / k,
                      (f32)(r.bottom - r.top) / k});
}

/**
 * Put the window at a place, without giving it the keyboard.
 * @param r (Rect) points
 * @param k (f32) pixels of one point
 * @return (void)
 */
static void move_to(Rect r, f32 k) {
    SetWindowPos(win.hwnd, HWND_TOPMOST, (int)lroundf(r.x * k), (int)lroundf(r.y * k),
                 (int)lroundf(r.w * k), (int)lroundf(r.h * k), SWP_NOACTIVATE);
}

/**
 * Return the size of the window for a picture, so that all of it is on the screen.
 * @param w (f32) wanted
 * @param ratio (f32) width to height
 * @param screen (Rect)
 * @return (Rect)
 */
static Rect fitted(f32 w, f32 ratio, Rect screen) {
    return pip_fit(w, ratio, (Rect){0, 0, screen.w - 2 * PIP_EDGE, screen.h - 2 * PIP_EDGE});
}

/**
 * Bring the window into the corner that it was dropped near.
 * @return (void)
 */
static void snap(void) {
    RECT r;
    GetWindowRect(win.hwnd, &r);
    const f32 k   = scale();
    const Rect at = screen_of(&r, k);
    Rect to       = pip_snap((Rect){(f32)r.left / k - at.x, (f32)r.top / k - at.y,
                                    (f32)(r.right - r.left) / k, (f32)(r.bottom - r.top) / k},
                             at.w, at.h);
    to.x += at.x;
    to.y += at.y;
    move_to(to, k);
}

/**
 * Draw the picture and what lies over it.
 * @param dc (HDC)
 * @return (void)
 */
static void paint(HDC dc) {
    RECT c;
    GetClientRect(win.hwnd, &c);
    Surface* s = surface_new(c.right, c.bottom);
    if (!s)
        return;
    if (!pip_picture(s, scale())) {
        Canvas* black = canvas_new(s);
        canvas_clear(black, (Color){0, 0, 0, 1});
        canvas_free(black);
    }
    const BITMAPINFO info = {.bmiHeader = {.biSize        = sizeof info.bmiHeader,
                                           .biWidth       = s->stride,
                                           .biHeight      = -s->h,
                                           .biPlanes      = 1,
                                           .biBitCount    = 32,
                                           .biCompression = BI_RGB}};
    SetDIBitsToDevice(dc, 0, 0, (DWORD)s->w, (DWORD)s->h, 0, 0, 0, (UINT)s->h, s->px, &info,
                      DIB_RGB_COLORS);
    surface_free(s);
}

/**
 * Say which edge or corner a point is on, for resizing.
 * @param at (POINT) on the screen
 * @return (LRESULT) HT*
 */
static LRESULT edge_at(POINT at) {
    RECT r;
    GetWindowRect(win.hwnd, &r);
    const LONG grip           = (LONG)(8 * scale());
    const int col             = at.x < r.left + grip ? 0 : at.x >= r.right - grip ? 2 : 1;
    const int row             = at.y < r.top + grip ? 0 : at.y >= r.bottom - grip ? 2 : 1;
    static const u8 hit[3][3] = {{HTTOPLEFT, HTTOP, HTTOPRIGHT},
                                 {HTLEFT, HTCLIENT, HTRIGHT},
                                 {HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT}};
    return hit[row][col];
}

/**
 * Keep the proportions of the picture while the window is resized.
 * @param edge (WPARAM) WMSZ_*
 * @param r (RECT*) the place that is asked for
 * @return (void)
 */
static void shaped(WPARAM edge, RECT* r) {
    const LONG least = (LONG)(LEAST_W * scale());
    LONG w           = MAX(r->right - r->left, least);
    if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM)
        w = MAX((LONG)((f32)(r->bottom - r->top) * win.ratio), least);
    const LONG h = (LONG)((f32)w / win.ratio);
    if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT)
        r->left = r->right - w;
    else
        r->right = r->left + w;
    if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT)
        r->top = r->bottom - h;
    else
        r->bottom = r->top + h;
}

/**
 * Do what the pointer does: the buttons and the slider, else drag the window.
 * @param msg (UINT)
 * @param lp (LPARAM)
 * @return (void)
 */
static void pointer(UINT msg, LPARAM lp) {
    const f32 k = scale(), x = (f32)GET_X_LPARAM(lp) / k, y = (f32)GET_Y_LPARAM(lp) / k;
    if (!win.inside) {
        TrackMouseEvent(&(TRACKMOUSEEVENT){sizeof(TRACKMOUSEEVENT), TME_LEAVE, win.hwnd, 0});
        win.inside = true;
    }
    SetTimer(win.hwnd, BUTTONS_GO, BUTTONS_MS, NULL);
    if (msg == WM_LBUTTONDOWN) {
        SetCapture(win.hwnd);
        win.grab     = (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        win.moved    = false;
        win.dragging = !pip_mouse(PIP_DOWN, x, y);
    } else if (msg == WM_LBUTTONUP) {
        const bool drop = win.dragging && win.moved;
        win.dragging    = false;
        ReleaseCapture();
        if (drop)
            snap();
        pip_mouse(PIP_UP, x, y);
    } else if (msg == WM_LBUTTONDBLCLK) {
        if (!pip_mouse(PIP_DOWN, x, y))
            pip_press(PIP_BACK);
    } else if (win.dragging) {
        POINT at;
        GetCursorPos(&at);
        win.moved = true;
        SetWindowPos(win.hwnd, NULL, at.x - win.grab.x, at.y - win.grab.y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    } else
        pip_mouse(GetCapture() == win.hwnd ? PIP_DRAG : PIP_MOVE, x, y);
}

/**
 * Window procedure of the small window.
 * @param hwnd (HWND)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (LRESULT)
 */
static LRESULT CALLBACK on_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (hwnd != win.hwnd)
        return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        paint(BeginPaint(hwnd, &ps));
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCCALCSIZE:
        return 0;
    case WM_NCHITTEST:
        return edge_at((POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
        pointer(msg, lp);
        return 0;
    case WM_MOUSELEAVE:
        win.inside = false;
        pip_mouse(PIP_LEAVE, -1, -1);
        return 0;
    case WM_TIMER:
        KillTimer(hwnd, wp);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_SIZING:
        shaped(wp, (RECT*)lp);
        return TRUE;
    case WM_DPICHANGED: {
        const RECT* r = (const RECT*)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_MOVE:
    case WM_SIZE:
        placed();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_CLOSE:
        pip_press(PIP_CLOSE);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/**
 * Open the small window; it is not shown when a script drives the browser out of sight.
 * @param r (Rect) its size, and its place on the screen if at_place
 * @param at_place (bool)
 * @return (void)
 */
void plat_pip_open(Rect r, bool at_place) {
    static bool made;
    HINSTANCE us = GetModuleHandleW(NULL);
    if (win.hwnd)
        return;
    if (!made) {
        const WNDCLASSEXW c = {.cbSize        = sizeof c,
                               .style         = CS_DBLCLKS,
                               .lpfnWndProc   = on_message,
                               .hInstance     = us,
                               .hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                               .lpszClassName = CLASS};
        made                = RegisterClassExW(&c) != 0;
    }
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, CLASS, CLASS,
                             WS_POPUP | WS_THICKFRAME, 0, 0, 1, 1, NULL, NULL, us, NULL);
    if (!h)
        return;
    win.hwnd          = h;
    win.ratio         = r.w / MAX(r.h, 1);
    win.dragging      = false;
    const DWORD round = 2;
    DwmSetWindowAttribute(h, 33, &round, sizeof round);
    const f32 k       = scale();
    const RECT asked  = {at_place ? (LONG)(r.x * k) : 0, at_place ? (LONG)(r.y * k) : 0,
                         at_place ? (LONG)((r.x + r.w) * k) : 1,
                         at_place ? (LONG)((r.y + r.h) * k) : 1};
    const Rect screen = screen_of(&asked, k);
    Rect at           = fitted(r.w, win.ratio, screen);
    at.x              = at_place ? r.x : screen.x + screen.w - at.w - PIP_EDGE;
    at.y              = at_place ? r.y : screen.y + screen.h - at.h - PIP_EDGE;
    move_to(at, k);
    if (!drive_asks())
        ShowWindow(h, SW_SHOWNOACTIVATE);
    placed();
}

/**
 * Give the window the proportions of the picture, which it keeps when it is resized.
 * @param ratio (f32) width by height
 * @return (void)
 */
void plat_pip_shape(f32 ratio) {
    if (!win.hwnd || !(ratio > .05f && ratio < 20))
        return;
    RECT r;
    GetWindowRect(win.hwnd, &r);
    const f32 k       = scale();
    const Rect screen = screen_of(&r, k);
    Rect at           = fitted((f32)(r.right - r.left) / k, ratio, screen);
    win.ratio         = ratio;
    at.x              = (f32)r.left / k;
    at.y              = (f32)r.bottom / k - at.h;
    move_to(at, k);
    snap();
}

/**
 * Show a picture.
 * @param f (const MediaFrame*) stays alive until the next one is shown
 * @return (void)
 */
void plat_pip_frame(const MediaFrame* f) { plat_pip_dirty(); }

/**
 * What the window shows has changed.
 * @return (void)
 */
void plat_pip_dirty(void) {
    if (win.hwnd)
        InvalidateRect(win.hwnd, NULL, FALSE);
}

/**
 * Close the small window.
 * @return (void)
 */
void plat_pip_close(void) {
    HWND h   = win.hwnd;
    win.hwnd = NULL;
    if (h)
        DestroyWindow(h);
}
