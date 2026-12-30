#include "win32.h"

#define PIP_CLASS L"GigaBrowsePip"
#define PIP_STYLE (WS_POPUP | WS_THICKFRAME)
#define PIP_EX (WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)
#define EDGE 16.0
#define SNAP 90.0
#define TOOL_TIMER 1

static struct {
    HWND hwnd;
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ old_bitmap;
    void* bits;
    int bw, bh;
    int fade_ticks;
    POINT grab;
    bool pressed, dragging, moved, was_drag, sizing;
    f32 ratio;
} g_win;

/**
 * Return the scale of a screen: device pixels per logical point, over 96.
 * @param hwnd (HWND) may be NULL for the primary screen
 * @return (f32)
 */
static f32 scale_of(HWND hwnd) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
    if (!dpi)
        dpi = GetDpiForSystem();
    return dpi ? (f32)dpi / 96.0f : 1.0f;
}

/**
 * Grow a client rectangle to include the non-client border at a screen's DPI.
 * @param hwnd (HWND)
 * @param rect (RECT*)
 * @return (bool)
 */
static bool frame_rect(HWND hwnd, RECT* rect) {
    const RECT client = *rect;
    if (AdjustWindowRectExForDpi(rect, PIP_STYLE, FALSE, PIP_EX, (UINT)(scale_of(hwnd) * 96)))
        return true;
    *rect = client;
    return AdjustWindowRectEx(rect, PIP_STYLE, FALSE, PIP_EX) != 0;
}

/**
 * Return the non-client border width and height of the small window in device pixels.
 * @param hwnd (HWND) may be NULL for the primary screen
 * @param dw (int*)
 * @param dh (int*)
 * @return (void)
 */
static void frame_pad(HWND hwnd, int* dw, int* dh) {
    RECT pad = {0};
    if (!frame_rect(hwnd, &pad))
        pad = (RECT){0};
    *dw = pad.right - pad.left;
    *dh = pad.bottom - pad.top;
}

/**
 * Keep the fade timer running for a few seconds after pointer activity so controls can fade out.
 * @return (void)
 */
static void wake_fade(void) {
    if (!g_win.hwnd)
        return;
    if (!g_win.fade_ticks && !SetTimer(g_win.hwnd, TOOL_TIMER, 250, NULL))
        return;
    g_win.fade_ticks = 16;
}

/**
 * Return the work area of the screen a window is on, in device pixels.
 * @param hwnd (HWND) may be NULL for the primary screen
 * @return (RECT)
 */
static RECT work_of(HWND hwnd) {
    RECT work              = {0};
    MONITORINFO mi         = {.cbSize = sizeof mi};
    const HMONITOR monitor = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
                                  : MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (monitor && GetMonitorInfoW(monitor, &mi))
        return mi.rcWork;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        work = (RECT){0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    return work;
}

/**
 * Return the size of the small window for a picture, so that all of it is on the screen.
 * @param hwnd (HWND) may be NULL for the primary screen
 * @param w (f32) wanted, in logical points
 * @param ratio (f32) width by height
 * @return (Rect) in logical points
 */
static Rect fitted(HWND hwnd, f32 w, f32 ratio) {
    const RECT all = work_of(hwnd);
    const f32 k    = scale_of(hwnd);
    int dw, dh;
    frame_pad(hwnd, &dw, &dh);
    return pip_fit(w, ratio,
                   (Rect){0, 0, (all.right - all.left - dw) / k - 2 * EDGE,
                          (all.bottom - all.top - dh) / k - 2 * EDGE});
}

/**
 * Tell the shared code where the window is, keeping the desktop origin in device pixels and its
 * size in logical points. Scaling a desktop origin would make it ambiguous across monitor DPIs.
 * @return (void)
 */
static void placed(void) {
    if (!g_win.hwnd)
        return;
    RECT c;
    POINT at = {0, 0};
    if (!GetClientRect(g_win.hwnd, &c) || !ClientToScreen(g_win.hwnd, &at))
        return;
    const f32 k = scale_of(g_win.hwnd);
    pip_placed((Rect){(f32)at.x, (f32)at.y, (f32)c.right / k, (f32)c.bottom / k});
}

/**
 * Bring the window into the corner that it was dropped near, and in any case onto the screen.
 * @return (void)
 */
static void snap(void) {
    if (!g_win.hwnd)
        return;
    const RECT all = work_of(g_win.hwnd);
    const f32 k    = scale_of(g_win.hwnd);
    RECT c, frame;
    POINT at = {0, 0};
    if (!GetClientRect(g_win.hwnd, &c) || !ClientToScreen(g_win.hwnd, &at) ||
        !GetWindowRect(g_win.hwnd, &frame))
        return;
    f32 x = (f32)at.x / k, y = (f32)at.y / k;
    const f32 w = (f32)c.right / k, h = (f32)c.bottom / k;
    const f32 left = (f32)all.left / k + EDGE, low = (f32)all.top / k + EDGE,
              right = (f32)all.right / k - w - EDGE, high = (f32)all.bottom / k - h - EDGE;
    const bool nx = fabs(x - left) < SNAP || fabs(x - right) < SNAP;
    const bool ny = fabs(y - low) < SNAP || fabs(y - high) < SNAP;
    if (nx && ny) {
        x = fabs(x - left) < fabs(x - right) ? left : right;
        y = fabs(y - low) < fabs(y - high) ? low : high;
    }
    const int min_x = all.left + at.x - frame.left, max_x = all.right + at.x - frame.right;
    const int min_y = all.top + at.y - frame.top, max_y = all.bottom + at.y - frame.bottom;
    const int dx = CLAMP((int)lroundf(x * k), min_x, MAX(min_x, max_x)) - at.x;
    const int dy = CLAMP((int)lroundf(y * k), min_y, MAX(min_y, max_y)) - at.y;
    if (dx || dy)
        SetWindowPos(g_win.hwnd, NULL, frame.left + dx, frame.top + dy, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/**
 * Free the picture of the small window in memory.
 * @return (void)
 */
static void bits_free(void) {
    if (g_win.dc && g_win.old_bitmap)
        SelectObject(g_win.dc, g_win.old_bitmap);
    if (g_win.dc)
        DeleteDC(g_win.dc);
    if (g_win.bitmap)
        DeleteObject(g_win.bitmap);
    g_win.dc         = NULL;
    g_win.bitmap     = NULL;
    g_win.old_bitmap = NULL;
    g_win.bits       = NULL;
    g_win.bw = g_win.bh = 0;
}

/**
 * Make the picture of the small window anew in another size.
 * @param w (int) device pixels
 * @param h (int) device pixels
 * @return (void)
 */
static void bits_size(int w, int h) {
    bits_free();
    if (w < 1 || h < 1 || w > 32767 || h > 32767 || (u64)w * (u64)h * 4 > 1u << 30)
        return;
    BITMAPINFO info = {.bmiHeader = {.biSize        = sizeof info.bmiHeader,
                                     .biWidth       = w,
                                     .biHeight      = -h,
                                     .biPlanes      = 1,
                                     .biBitCount    = 32,
                                     .biCompression = BI_RGB}};
    g_win.dc        = CreateCompatibleDC(NULL);
    g_win.bitmap =
        g_win.dc ? CreateDIBSection(g_win.dc, &info, DIB_RGB_COLORS, &g_win.bits, NULL, 0) : NULL;
    if (!g_win.dc || !g_win.bitmap || !g_win.bits) {
        bits_free();
        return;
    }
    g_win.old_bitmap = SelectObject(g_win.dc, g_win.bitmap);
    if (!g_win.old_bitmap || g_win.old_bitmap == HGDI_ERROR) {
        g_win.old_bitmap = NULL;
        bits_free();
        return;
    }
    g_win.bw = w;
    g_win.bh = h;
}

/**
 * Paint the video and what lies over it into a part of the window.
 * @param dc (HDC)
 * @param part (const RECT*)
 * @return (void)
 */
static void paint_into(HDC dc, const RECT* part) {
    if (!g_win.hwnd)
        return;
    RECT c;
    if (!GetClientRect(g_win.hwnd, &c) || c.right < 1 || c.bottom < 1)
        return;
    if (g_win.bw != c.right || g_win.bh != c.bottom)
        bits_size(c.right, c.bottom);
    if (!g_win.bits)
        pip_failed();
    else {
        GdiFlush();
        memset(g_win.bits, 0, (size_t)g_win.bw * (size_t)g_win.bh * 4);
        Surface s = {.px = g_win.bits, .w = g_win.bw, .h = g_win.bh, .stride = g_win.bw};
        if (pip_picture(&s, scale_of(g_win.hwnd)) &&
            BitBlt(dc, part->left, part->top, part->right - part->left, part->bottom - part->top,
                   g_win.dc, part->left, part->top, SRCCOPY))
            return;
    }
    FillRect(dc, part, (HBRUSH)GetStockObject(BLACK_BRUSH));
}

/**
 * End a cancelled pointer gesture without pressing any button.
 * @return (void)
 */
static void cancel_mouse(void) {
    if (!g_win.pressed)
        return;
    const bool moved = g_win.dragging && g_win.moved;
    g_win.pressed = g_win.dragging = g_win.moved = g_win.was_drag = false;
    pip_mouse(PIP_CANCEL, 0, 0);
    if (moved)
        plat_pip_shape(g_win.ratio);
}

/**
 * Move the small window or update its controls while the pointer moves.
 * @param hwnd (HWND)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (void)
 */
static void mouse_move(HWND hwnd, WPARAM wp, LPARAM lp) {
    TRACKMOUSEEVENT track = {.cbSize = sizeof track, .dwFlags = TME_LEAVE, .hwndTrack = hwnd};
    TrackMouseEvent(&track);
    const f32 k = scale_of(hwnd);
    const f32 x = (f32)GET_X_LPARAM(lp) / k, y = (f32)GET_Y_LPARAM(lp) / k;
    if (g_win.pressed && !(wp & MK_LBUTTON)) {
        cancel_mouse();
        if (GetCapture() == hwnd)
            ReleaseCapture();
    }
    if (g_win.dragging && (wp & MK_LBUTTON)) {
        POINT at;
        RECT frame;
        if (GetCursorPos(&at) && GetWindowRect(hwnd, &frame)) {
            const int nx = at.x - g_win.grab.x, ny = at.y - g_win.grab.y;
            if (nx != frame.left || ny != frame.top) {
                g_win.moved = true;
                SetWindowPos(hwnd, NULL, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    } else if (g_win.pressed)
        pip_mouse(PIP_DRAG, x, y);
    else
        pip_mouse(PIP_MOVE, x, y);
}

/**
 * Start a pointer press on a button or begin dragging the small window.
 * @param hwnd (HWND)
 * @param lp (LPARAM)
 * @return (void)
 */
static void mouse_down(HWND hwnd, LPARAM lp) {
    cancel_mouse();
    SetCapture(hwnd);
    if (GetCapture() != hwnd)
        return;
    const f32 k = scale_of(hwnd);
    RECT frame;
    POINT cur;
    g_win.pressed     = true;
    g_win.moved       = false;
    const bool button = pip_mouse(PIP_DOWN, (f32)GET_X_LPARAM(lp) / k, (f32)GET_Y_LPARAM(lp) / k);
    g_win.dragging    = !button && GetWindowRect(hwnd, &frame) && GetCursorPos(&cur);
    if (g_win.dragging)
        g_win.grab = (POINT){cur.x - frame.left, cur.y - frame.top};
    g_win.was_drag = g_win.dragging;
}

/**
 * Take what the pointer does on the small window.
 * @param hwnd (HWND)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (bool) true when handled
 */
static bool mouse_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CAPTURECHANGED:
        if ((HWND)lp != hwnd)
            cancel_mouse();
        return true;
    case WM_CANCELMODE:
        cancel_mouse();
        if (GetCapture() == hwnd)
            ReleaseCapture();
        return true;
    case WM_MOUSEMOVE:
        mouse_move(hwnd, wp, lp);
        return true;
    case WM_MOUSELEAVE:
        pip_mouse(PIP_LEAVE, 0, 0);
        return true;
    case WM_LBUTTONDOWN:
        mouse_down(hwnd, lp);
        return true;
    case WM_LBUTTONUP: {
        if (!g_win.pressed)
            return true;
        const f32 k = scale_of(hwnd);
        if (g_win.dragging && g_win.moved)
            plat_pip_shape(g_win.ratio);
        g_win.was_drag = g_win.dragging && !g_win.moved;
        g_win.pressed = g_win.dragging = g_win.moved = false;
        pip_mouse(PIP_UP, (f32)GET_X_LPARAM(lp) / k, (f32)GET_Y_LPARAM(lp) / k);
        if (GetCapture() == hwnd)
            ReleaseCapture();
        return true;
    }
    case WM_LBUTTONDBLCLK:
        if (g_win.was_drag) {
            g_win.was_drag = false;
            pip_press(PIP_BACK);
            return true;
        }
        mouse_down(hwnd, lp);
        return true;
    default:
        return false;
    }
}

/**
 * Keep the client area in the picture's proportions while the user resizes the small window.
 * @param hwnd (HWND)
 * @param wp (WPARAM) WMSZ_* edge
 * @param r (RECT*) outer window rect to adjust
 * @return (void)
 */
static void keep_aspect(HWND hwnd, WPARAM wp, RECT* r) {
    if (!(g_win.ratio > .05f && g_win.ratio < 20))
        return;
    int dw = 0, dh = 0;
    frame_pad(hwnd, &dw, &dh);
    const f32 k         = scale_of(hwnd);
    const f32 cw        = MAX((f64)r->right - r->left - dw, 1) / k;
    const f32 ch        = MAX((f64)r->bottom - r->top - dh, 1) / k;
    const bool vertical = wp == WMSZ_TOP || wp == WMSZ_BOTTOM;
    const Rect size     = fitted(hwnd, vertical ? ch * g_win.ratio : cw, g_win.ratio);
    if (rect_empty(size))
        return;
    const int nw = MAX((int)(size.w * k), 1) + dw;
    const int nh = MAX((int)(size.h * k), 1) + dh;
    if (wp == WMSZ_TOP || wp == WMSZ_LEFT || wp == WMSZ_TOPLEFT || wp == WMSZ_BOTTOMLEFT)
        r->left = r->right - nw;
    else
        r->right = r->left + nw;
    if (wp == WMSZ_TOP || wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT)
        r->top = r->bottom - nh;
    else
        r->bottom = r->top + nh;
}

/**
 * Apply the DPI change and keep the pointer anchored during a move.
 * @param hwnd (HWND)
 * @param r (const RECT*)
 * @return (void)
 */
static void dpi_changed(HWND hwnd, const RECT* r) {
    SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    if (g_win.dragging) {
        RECT frame;
        POINT cursor;
        if (GetWindowRect(hwnd, &frame) && GetCursorPos(&cursor))
            g_win.grab = (POINT){cursor.x - frame.left, cursor.y - frame.top};
    } else
        plat_pip_shape(g_win.ratio);
    placed();
}

/**
 * Set the minimum and maximum track sizes of the small window for the current screen.
 * @param hwnd (HWND)
 * @param info (MINMAXINFO*)
 * @return (void)
 */
static void size_limits(HWND hwnd, MINMAXINFO* info) {
    const f32 k = scale_of(hwnd);
    int dw = 0, dh = 0;
    frame_pad(hwnd, &dw, &dh);
    const Rect min  = fitted(hwnd, 180, g_win.ratio);
    const RECT work = work_of(hwnd);
    const Rect max  = fitted(hwnd, (f32)(work.right - work.left) / k, g_win.ratio);
    if (rect_empty(min) || rect_empty(max))
        return;
    info->ptMinTrackSize = (POINT){MAX((LONG)(min.w * k), 1) + dw, MAX((LONG)(min.h * k), 1) + dh};
    info->ptMaxTrackSize = (POINT){MAX((LONG)(max.w * k), 1) + dw, MAX((LONG)(max.h * k), 1) + dh};
}

/**
 * Balance the modal resize loop wait if the small window was inside one.
 * @return (void)
 */
static void end_size_move(void) {
    if (!g_win.sizing)
        return;
    g_win.sizing = false;
    w32_wait_end();
}

/**
 * Handle the messages of the small window.
 * @param hwnd (HWND)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (LRESULT)
 */
static LRESULT CALLBACK on_pip(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (mouse_message(hwnd, msg, wp, lp))
        return 0;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (dc)
            paint_into(dc, &ps.rcPaint);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_SIZE:
    case WM_MOVE:
        placed();
        return 0;
    case WM_DPICHANGED:
        dpi_changed(hwnd, (const RECT*)lp);
        return 0;
    case WM_GETMINMAXINFO:
        size_limits(hwnd, (MINMAXINFO*)lp);
        return 0;
    case WM_ENTERSIZEMOVE:
        if (!g_win.sizing) {
            g_win.sizing = true;
            w32_wait_begin();
        }
        return 0;
    case WM_EXITSIZEMOVE:
        end_size_move();
        return 0;
    case WM_SIZING:
        keep_aspect(hwnd, wp, (RECT*)lp);
        return TRUE;
    case WM_TIMER:
        if (wp != TOOL_TIMER)
            return DefWindowProcW(hwnd, msg, wp, lp);
        InvalidateRect(hwnd, NULL, FALSE);
        if (g_win.fade_ticks > 0 && !--g_win.fade_ticks)
            KillTimer(hwnd, TOOL_TIMER);
        return 0;
    case WM_CLOSE:
        pip_press(PIP_CLOSE);
        return 0;
    case WM_DESTROY:
        end_size_move();
        KillTimer(hwnd, TOOL_TIMER);
        g_win.fade_ticks = 0;
        g_win.hwnd       = NULL;
        bits_free();
        g_win.pressed = g_win.dragging = g_win.moved = g_win.was_drag = false;
        pip_failed();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/**
 * Find a screen for a saved desktop position, or use the browser's current screen.
 * @param owner (HWND)
 * @param r (Rect)
 * @param at_place (bool)
 * @return (POINT) a device-pixel position on the screen
 */
static POINT start_at(HWND owner, Rect r, bool at_place) {
    const RECT work = work_of(owner);
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (at_place && r.x >= x && r.y >= y && r.x < (f64)x + w && r.y < (f64)y + h) {
        const POINT saved      = {(LONG)r.x, (LONG)r.y};
        const HMONITOR monitor = MonitorFromPoint(saved, MONITOR_DEFAULTTONULL);
        MONITORINFO mi         = {.cbSize = sizeof mi};
        if (monitor && GetMonitorInfoW(monitor, &mi))
            return (POINT){mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left) / 2,
                           mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top) / 2};
    }
    return (POINT){work.left + (work.right - work.left) / 2,
                   work.top + (work.bottom - work.top) / 2};
}

/**
 * Fit the initially hidden window to its screen, using the DPI of the actual window.
 * @param r (Rect)
 * @param at_place (bool)
 * @return (bool)
 */
static bool place_window(Rect r, bool at_place) {
    const f32 k    = scale_of(g_win.hwnd);
    const Rect fit = fitted(g_win.hwnd, r.w, g_win.ratio);
    if (rect_empty(fit))
        return false;
    RECT want = {0, 0, MAX((LONG)(fit.w * k), 1), MAX((LONG)(fit.h * k), 1)};
    if (!frame_rect(g_win.hwnd, &want))
        return false;
    const RECT all = work_of(g_win.hwnd);
    const int edge = (int)(EDGE * k);
    const int w = want.right - want.left, h = want.bottom - want.top;
    const int max_x = MAX(all.left, all.right - w), max_y = MAX(all.top, all.bottom - h);
    const int x = at_place && isfinite(r.x) ? (int)CLAMP((f64)r.x + want.left, all.left, max_x)
                                            : MAX(all.left, max_x - edge);
    const int y = at_place && isfinite(r.y) ? (int)CLAMP((f64)r.y + want.top, all.top, max_y)
                                            : MAX(all.top, max_y - edge);
    return SetWindowPos(g_win.hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE) != 0;
}

/**
 * Open the small window; it is not shown when a script drives the browser out of sight.
 * @param r (Rect) its size, and its place on the screen if at_place
 * @param at_place (bool)
 * @return (void)
 */
void plat_pip_open(Rect r, bool at_place) {
    if (g_win.hwnd)
        return;
    static bool registered;
    if (!registered) {
        HINSTANCE us    = GetModuleHandleW(NULL);
        WNDCLASSEXW cls = {.cbSize        = sizeof cls,
                           .style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS,
                           .lpfnWndProc   = on_pip,
                           .hInstance     = us,
                           .hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                           .hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH),
                           .lpszClassName = PIP_CLASS};
        registered      = RegisterClassExW(&cls) != 0;
        if (!registered) {
            pip_failed();
            return;
        }
    }
    g_win.ratio    = r.w / MAX(r.h, 1);
    PWin* front    = w32_front();
    const POINT at = start_at(front ? front->hwnd : NULL, r, at_place);
    g_win.hwnd = CreateWindowExW(PIP_EX, PIP_CLASS, L"", PIP_STYLE, at.x, at.y, 1, 1, NULL, NULL,
                                 GetModuleHandleW(NULL), NULL);
    if (!g_win.hwnd) {
        pip_failed();
        return;
    }
    if (!place_window(r, at_place)) {
        DestroyWindow(g_win.hwnd);
        return;
    }
    wake_fade();
    if (w32_running && !drive_asks())
        ShowWindow(g_win.hwnd, SW_SHOWNOACTIVATE);
    placed();
}

/**
 * Give the window the proportions of the picture, which it keeps when it is resized.
 * @param ratio (f32) width by height
 * @return (void)
 */
void plat_pip_shape(f32 ratio) {
    if (!g_win.hwnd || !isfinite(ratio) || ratio <= 0)
        return;
    g_win.ratio = CLAMP(ratio, 1.f / 16, 1.f / .06f);
    RECT c, frame;
    if (!GetClientRect(g_win.hwnd, &c) || !GetWindowRect(g_win.hwnd, &frame))
        return;
    const f32 k     = scale_of(g_win.hwnd);
    const Rect size = fitted(g_win.hwnd, (f32)c.right / k, g_win.ratio);
    if (rect_empty(size))
        return;
    const int dw = (frame.right - frame.left) - c.right, dh = (frame.bottom - frame.top) - c.bottom;
    SetWindowPos(g_win.hwnd, NULL, 0, 0, MAX((int)(size.w * k), 1) + dw,
                 MAX((int)(size.h * k), 1) + dh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    snap();
}

/**
 * Show a picture. The shared code keeps the frame and paints it over the buttons.
 * @param f (const struct MediaFrame*) stays alive until the next one is shown
 * @return (void)
 */
void plat_pip_frame(const struct MediaFrame* f) {
    (void)f;
    if (g_win.hwnd)
        InvalidateRect(g_win.hwnd, NULL, FALSE);
}

/**
 * What lies over the picture has changed.
 * @return (void)
 */
void plat_pip_dirty(void) {
    if (!g_win.hwnd)
        return;
    wake_fade();
    InvalidateRect(g_win.hwnd, NULL, FALSE);
}

/**
 * Close the small window.
 * @return (void)
 */
void plat_pip_close(void) {
    if (!g_win.hwnd)
        return;
    DestroyWindow(g_win.hwnd);
}
