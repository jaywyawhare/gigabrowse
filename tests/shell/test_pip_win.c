#include "../../src/shell/win32.h"
#define FAKE_ENGINE_NO_MAIN
#include "fake_engine.c"
#include "../test.h"

/**
 * Find the small window created by the current test thread.
 * @param hwnd (HWND)
 * @param arg (LPARAM)
 * @return (BOOL)
 */
static BOOL CALLBACK find_pip(HWND hwnd, LPARAM arg) {
    WCHAR cls[64];
    if (!GetClassNameW(hwnd, cls, ARRAY_LEN(cls)) || wcscmp(cls, L"GigaBrowsePip"))
        return TRUE;
    *(HWND*)arg = hwnd;
    return FALSE;
}

/**
 * Return the small window, if present.
 * @return (HWND)
 */
static HWND small_window(void) {
    HWND hwnd = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_pip, (LPARAM)&hwnd);
    return hwnd;
}

/**
 * Verify that the first small window opens in the lower-right corner without activating.
 * @return (void)
 */
static void check_first_corner(void) {
    plat_pip_open((Rect){0, 0, 400, 225}, false);
    HWND hwnd = small_window();
    CHECK(hwnd != NULL);
    if (!hwnd)
        return;
    CHECK((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE) != 0);
    CHECK(SendMessageW(hwnd, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE);
    RECT frame;
    MONITORINFO mi = {.cbSize = sizeof mi};
    CHECK(GetWindowRect(hwnd, &frame));
    CHECK(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi));
    CHECK(frame.left >= mi.rcWork.left && frame.top >= mi.rcWork.top);
    CHECK(frame.right <= mi.rcWork.right && frame.bottom <= mi.rcWork.bottom);
    CHECK(mi.rcWork.right - frame.right < frame.left - mi.rcWork.left);
    CHECK(mi.rcWork.bottom - frame.bottom < frame.top - mi.rcWork.top);
    SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
    SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    plat_pip_close();
    CHECK(small_window() == NULL);
}

/**
 * Verify that an expired saved position and extreme picture ratio fit the current screen.
 * @return (void)
 */
static void check_placement(void) {
    plat_pip_open((Rect){1e30f, -1e30f, 400, 225}, true);
    HWND hwnd = small_window();
    CHECK(hwnd != NULL);
    if (!hwnd)
        return;
    CHECK(!IsWindowVisible(hwnd));
    CHECK((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    plat_pip_shape(.06f);
    RECT frame, client;
    MONITORINFO mi = {.cbSize = sizeof mi};
    CHECK(GetWindowRect(hwnd, &frame));
    CHECK(GetClientRect(hwnd, &client));
    CHECK(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi));
    CHECK(frame.left >= mi.rcWork.left && frame.top >= mi.rcWork.top);
    CHECK(frame.right <= mi.rcWork.right && frame.bottom <= mi.rcWork.bottom);
    CHECK(client.right > 0 && client.bottom > 0);
    CHECK(fabs((f64)client.right / client.bottom - .0625) < .01);
    MINMAXINFO info = {0};
    SendMessageW(hwnd, WM_GETMINMAXINFO, 0, (LPARAM)&info);
    CHECK(info.ptMinTrackSize.x <= info.ptMaxTrackSize.x);
    CHECK(info.ptMinTrackSize.y <= info.ptMaxTrackSize.y);
    CHECK(info.ptMaxTrackSize.x <= mi.rcWork.right - mi.rcWork.left);
    CHECK(info.ptMaxTrackSize.y <= mi.rcWork.bottom - mi.rcWork.top);
    RECT resize = {0, 0, 30000, 30000};
    SendMessageW(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&resize);
    CHECK(resize.right - resize.left <= info.ptMaxTrackSize.x);
    CHECK(resize.bottom - resize.top <= info.ptMaxTrackSize.y);
    plat_pip_close();
    CHECK(small_window() == NULL);
}

/**
 * Force hidden windows to paint and resize, then verify that their GDI objects are released.
 * @return (void)
 */
static void check_gdi(void) {
    const HANDLE process = GetCurrentProcess();
    DWORD baseline       = 0;
    for (int i = 0; i < 3; i++) {
        plat_pip_open((Rect){0, 0, 400, 225}, false);
        HWND hwnd = small_window();
        CHECK(hwnd != NULL);
        if (!hwnd)
            return;
        InvalidateRect(hwnd, NULL, FALSE);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        const DWORD drawn = GetGuiResources(process, GR_GDIOBJECTS);
        plat_pip_shape(.75f);
        InvalidateRect(hwnd, NULL, FALSE);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        CHECK(GetGuiResources(process, GR_GDIOBJECTS) == drawn);
        plat_pip_close();
        const DWORD closed = GetGuiResources(process, GR_GDIOBJECTS);
        CHECK(drawn >= closed + 2);
        if (i == 0)
            baseline = closed;
        else
            CHECK(closed == baseline);
    }
}

/**
 * Check normal clicks and cancellation after another window or mode takes pointer capture.
 * @return (void)
 */
static void check_capture(void) {
    ScratchPath dir;
    const bool made = scratch_new(dir, "cbpip");
    CHECK(made);
    if (!made)
        return;
    bool busy;
    const bool ready = app_init(dir, false, &busy);
    CHECK(ready);
    if (!ready) {
        scratch_free(dir);
        return;
    }
    app_open_initial(NULL, 0);
    Win* w     = app.wins.p[0];
    Tab* t     = win_open(w, S("http://film.test/"), true, -1);
    AvInfo* av = fake_media(t->page);
    *av        = (AvInfo){.video    = true,
                          .may_pip  = true,
                          .started  = true,
                          .time     = 5,
                          .duration = 60,
                          .w        = 640,
                          .h        = 360};
    player_changed(t);
    win_command(w, CMD_PIP);
    HWND hwnd = small_window();
    CHECK(hwnd != NULL && av->pip);
    if (hwnd) {
        RECT client = {0};
        CHECK(GetClientRect(hwnd, &client));
        const LPARAM middle = MAKELPARAM(client.right / 2, client.bottom / 2);
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, middle);
        CHECK(GetCapture() == hwnd);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, middle);
        CHECK(av->paused && GetCapture() != hwnd);
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, middle);
        CHECK(GetCapture() == hwnd);
        ReleaseCapture();
        SendMessageW(hwnd, WM_LBUTTONUP, 0, middle);
        CHECK(av->paused);
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, middle);
        CHECK(GetCapture() == hwnd);
        SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, middle);
        CHECK(av->paused && GetCapture() != hwnd);
        const Rect logical = pip_size();
        const f32 btn      = CLAMP(logical.w / 9, 26, 46);
        const LPARAM more  = MAKELPARAM(
            (int)((logical.w / 2 + btn * 1.4f) * client.right / logical.w), client.bottom / 2);
        av->time = 5;
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, more);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, more);
        CHECK(fabs(av->time - 15) < 1e-6);
        SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, more);
        CHECK(GetCapture() == hwnd);
        SendMessageW(hwnd, WM_LBUTTONUP, 0, more);
        CHECK(fabs(av->time - 25) < 1e-6 && GetCapture() != hwnd);
    }
    app_free();
    CHECK(small_window() == NULL);
    CHECK(scratch_free(dir));
}

/**
 * Run the Windows small-window checks without showing a browser window.
 * @return (int)
 */
int main(void) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    check_first_corner();
    check_placement();
    check_gdi();
    check_capture();
    TEST_DONE();
}
