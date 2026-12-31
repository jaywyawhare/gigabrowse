#include "../../src/shell/win32.h"
#include "../../src/shell/drive.h"
#include "../../src/shell/shell.h"
#include "../test.h"
#include "media.h"

/**
 * The small window opens in place, keeps its shape and goes away.
 * @return (int)
 */
int main(void) {
    static char file[] = "hidden";
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    _putenv("DRIVE_HIDDEN=1");
    drive_file        = file;
    const WCHAR* name = L"" APP_NAME "Pip";
    CHECK(!FindWindowW(name, NULL));
    plat_pip_open((Rect){48, 64, 320, 180}, true);
    HWND h = FindWindowW(name, NULL);
    CHECK(h && !IsWindowVisible(h));
    if (h) {
        const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        CHECK(ex & WS_EX_TOPMOST && ex & WS_EX_NOACTIVATE && ex & WS_EX_TOOLWINDOW);
        const f32 k = (f32)GetDpiForWindow(h) / 96;
        RECT r, c;
        GetWindowRect(h, &r);
        GetClientRect(h, &c);
        CHECK(r.left == (LONG)(48 * k) && r.top == (LONG)(64 * k));
        CHECK(c.right == (LONG)(320 * k) && c.bottom == (LONG)(180 * k));
        const MediaFrame f = {.w = 32, .h = 18};
        plat_pip_frame(&f);
        plat_pip_dirty();
        SendMessageW(h, WM_PAINT, 0, 0);
        RECT want = {0, 0, (LONG)(400 * k), (LONG)(400 * k)};
        SendMessageW(h, WM_SIZING, WMSZ_RIGHT, (LPARAM)&want);
        CHECK(labs((want.bottom - want.top) * 16 - (want.right - want.left) * 9) <= 16);
        plat_pip_shape(1);
        GetClientRect(h, &c);
        CHECK(c.right == c.bottom);
    }
    plat_pip_close();
    CHECK(!FindWindowW(name, NULL));
    plat_pip_close();
    TEST_DONE();
}
