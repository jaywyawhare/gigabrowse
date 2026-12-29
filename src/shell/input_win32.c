#include "keydown.h"
#include "os.h"
#include "win32.h"
#include "mirror.h"
#include <math.h>

#define PAN_STILL 15.f
#define NOTCH 100.f

/**
 * Return the modifier keys that are down.
 * @return (Mods)
 */
Mods w32_mods(void) {
    if (w32_script.now)
        return w32_script.m;
    return (Mods){.ctrl  = GetKeyState(VK_CONTROL) < 0,
                  .shift = GetKeyState(VK_SHIFT) < 0,
                  .alt   = GetKeyState(VK_MENU) < 0,
                  .meta  = GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0};
}

/**
 * Count a press: the second and third soon after and near the first are double and triple clicks.
 * @param p (PWin*)
 * @param button (int)
 * @param pt (POINT)
 * @return (int)
 */
static int count_click(PWin* p, int button, POINT pt) {
    DWORD now       = (DWORD)GetMessageTime();
    bool more       = p->click.button == button && now - p->click.at <= GetDoubleClickTime() &&
                      abs(pt.x - p->click.pt.x) <= GetSystemMetrics(SM_CXDOUBLECLK) &&
                      abs(pt.y - p->click.pt.y) <= GetSystemMetrics(SM_CYDOUBLECLK);
    p->click.n      = more ? p->click.n + 1 : 1;
    p->click.button = button;
    p->click.at     = now;
    p->click.pt     = pt;
    return p->click.n;
}

/**
 * Begin or end scrolling towards the pointer.
 * @param p (PWin*)
 * @param on (bool)
 * @param at (Point) where it begins
 * @return (void)
 */
static void pan(PWin* p, bool on, Point at) {
    if (!on && !p->pan.on)
        return;
    p->pan.on    = on;
    p->pan.moved = false;
    p->pan.at    = at;
    p->glide     = (Point){0};
    SetCursor(on ? LoadCursorW(NULL, (LPCWSTR)IDC_SIZEALL) : p->cursor);
    plat_wake();
}

/**
 * Tell whether the middle button scrolls at a place: on a page, but not on a link, which it opens.
 * @param w (Win*)
 * @param at (Point)
 * @return (bool)
 */
static bool can_pan(Win* w, Point at) {
    const u8 kind = (u8)chrome_hit(w, mirror_x(w, at.x), at.y).kind;
    return (kind == H_PAGE || kind == H_PAGE2) && w->cursor != CUR_POINTER && !w32_script.now;
}

/**
 * Return how fast the page moves when the pointer is some way off.
 * @param off (f32)
 * @return (f32) points in a millisecond
 */
static f32 pan_speed(f32 off) {
    return fabsf(off) < PAN_STILL ? 0 : copysignf(8e-6f * powf(fabsf(off), 2.2f), off);
}

/**
 * Scroll on towards the pointer.
 * @param p (PWin*)
 * @param dt (f64) ms since the frame before
 * @return (void)
 */
static void pan_on(PWin* p, f64 dt) {
    POINT c;
    if (GetForegroundWindow() != p->hwnd || !GetCursorPos(&c)) {
        pan(p, false, (Point){0});
        return;
    }
    ScreenToClient(p->hwnd, &c);
    Point at = p->pan.at;
    f32 x = pan_speed((f32)c.x / p->w->dpr - at.x), y = pan_speed((f32)c.y / p->w->dpr - at.y);
    if (x == 0 && y == 0)
        return;
    p->pan.moved = true;
    win_wheel(p->w, at.x, at.y, x * (f32)dt, y * (f32)dt, (Mods){0});
}

/**
 * Handle a press, a release or a movement of the mouse.
 * @param p (PWin*)
 * @param button (int) DOM number, or -1 for a movement
 * @param down (bool)
 * @param pt (POINT) in the window
 * @return (void)
 */
static void mouse(PWin* p, int button, bool down, POINT pt) {
    Win* w = p->w;
    f32 k = w->dpr, x = (f32)pt.x / k, y = (f32)pt.y / k;
    POINT s = pt;
    Mods m  = w32_mods();
    ClientToScreen(p->hwnd, &s);
    f32 sx = (f32)s.x / k, sy = (f32)s.y / k;
    if (button < 0)
        win_mouse_move(w, x, y, m, sx, sy);
    else if (down && !print_takes(w, x, y))
        return;
    else if (down) {
        p->alt = false;
        if (p->pan.on) {
            pan(p, false, (Point){0});
            return;
        }
        if (button == 1 && can_pan(w, (Point){x, y}))
            pan(p, true, (Point){x, y});
        if (button < 3 && !w32_script.now)
            SetCapture(p->hwnd);
        win_mouse_down(w, x, y, button, w32_script.now ? p->click.n : count_click(p, button, pt), m,
                       sx, sy);
    } else {
        if (!(GetKeyState(VK_LBUTTON) < 0 || GetKeyState(VK_RBUTTON) < 0 ||
              GetKeyState(VK_MBUTTON) < 0) &&
            GetCapture() == p->hwnd)
            ReleaseCapture();
        if (button == 1 && p->pan.moved)
            pan(p, false, (Point){0});
        win_mouse_up(w, x, y, button, MAX(p->click.n, 1), m, sx, sy);
    }
    plat_wake();
}

/**
 * Ask to be told when the pointer leaves the window or its title bar.
 * @param p (PWin*)
 * @param outside (bool) the title bar
 * @return (void)
 */
static void track(PWin* p, bool outside) {
    bool* on = outside ? &p->outside : &p->inside;
    if (*on)
        return;
    TRACKMOUSEEVENT t = {.cbSize    = sizeof t,
                         .dwFlags   = TME_LEAVE | (outside ? TME_NONCLIENT : 0),
                         .hwndTrack = p->hwnd};
    *on               = TrackMouseEvent(&t);
}

/**
 * Handle the mouse over the title bar, whose buttons are ours: the system only knows what they are.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM) from the hit test
 * @param lp (LPARAM) on the screen
 * @return (bool) false: the system does the rest
 */
static bool over_title(PWin* p, UINT msg, WPARAM wp, LPARAM lp) {
    POINT pt    = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    bool button = wp == HTMINBUTTON || wp == HTMAXBUTTON || wp == HTCLOSE;
    ScreenToClient(p->hwnd, &pt);
    switch (msg) {
    case WM_NCMOUSEMOVE:
        track(p, true);
        mouse(p, -1, false, pt);
        return button;
    case WM_NCMOUSELEAVE:
        p->outside = false;
        if (!p->inside)
            win_mouse_leave(p->w);
        plat_wake();
        return true;
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        p->alt = false;
        if (button)
            mouse(p, 0, true, pt);
        else if (wp == HTCAPTION && p->w->focus == FOCUS_ADDR)
            win_focus(p->w, FOCUS_PAGE);
        return button;
    default:
        return button && msg != WM_NCRBUTTONDOWN && msg != WM_NCRBUTTONUP;
    }
}

/**
 * Handle the messages of the mouse but for the wheel.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @param out (LRESULT*)
 * @return (bool) false: none of these
 */
static bool pointer(PWin* p, UINT msg, WPARAM wp, LPARAM lp, LRESULT* out) {
    static const struct {
        UINT msg;
        int button;
        bool down;
    } map[] = {
        {WM_MOUSEMOVE, -1, false},   {WM_LBUTTONDOWN, 0, true},   {WM_LBUTTONUP, 0, false},
        {WM_MBUTTONDOWN, 1, true},   {WM_MBUTTONUP, 1, false},    {WM_RBUTTONDOWN, 2, true},
        {WM_RBUTTONUP, 2, false},    {WM_XBUTTONDOWN, 3, true},   {WM_XBUTTONUP, 3, false},
        {WM_LBUTTONDBLCLK, 0, true}, {WM_MBUTTONDBLCLK, 1, true}, {WM_RBUTTONDBLCLK, 2, true}};

    for (size_t i = 0; i < ARRAY_LEN(map); i++) {
        if (map[i].msg != msg)
            continue;
        if (msg == WM_MOUSEMOVE)
            track(p, false);
        int b = map[i].button;
        mouse(p, b == 3 && GET_XBUTTON_WPARAM(wp) == XBUTTON2 ? 4 : b, map[i].down,
              (POINT){GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        *out = b == 3;
        return true;
    }
    if (msg == WM_MOUSELEAVE) {
        p->inside = false;
        if (!p->outside)
            win_mouse_leave(p->w);
        plat_wake();
        return true;
    }
    return msg >= WM_NCMOUSEMOVE && msg <= WM_NCMBUTTONDBLCLK && over_title(p, msg, wp, lp);
}

/**
 * Scroll by the wheel or a touchpad.
 * @param p (PWin*)
 * @param wp (WPARAM)
 * @param lp (LPARAM) on the screen
 * @param sideways (bool)
 * @return (void)
 */
static void wheel(PWin* p, WPARAM wp, LPARAM lp, bool sideways) {
    int delta = GET_WHEEL_DELTA_WPARAM(wp);
    UINT n    = 3;
    POINT pt  = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    Mods m    = w32_mods();
    SystemParametersInfoW(sideways ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &n, 0);
    if (m.ctrl)
        n = 3;
    f32 step = n == WHEEL_PAGESCROLL ? p->w->g.page.h * .9f : NOTCH / 3 * (f32)n;
    f32 by   = -(f32)delta / WHEEL_DELTA * step;
    ScreenToClient(p->hwnd, &pt);
    Point at = {(f32)pt.x / p->w->dpr, (f32)pt.y / p->w->dpr};
    bool x   = sideways || (m.shift && !m.ctrl);
    if (!print_takes(p->w, at.x, at.y))
        return;
    if (sideways)
        by = -by;
    p->alt = false;
    pan(p, false, (Point){0});
    if (m.ctrl || app.reduce_motion || delta % WHEEL_DELTA) {
        win_wheel(p->w, at.x, at.y, x ? by : 0, x ? 0 : by, m);
        plat_wake();
        return;
    }
    p->glide_at = at;
    if (x)
        p->glide.x += by;
    else
        p->glide.y = by * p->glide.y < 0 ? by : p->glide.y + by;
    plat_wake();
}

/**
 * Scroll by the next part of what the wheel has asked for.
 * @param p (PWin*)
 * @param dt (f64) ms since the frame before
 * @return (bool) true while there is more
 */
bool w32_glide(PWin* p, f64 dt) {
    Point* g = &p->glide;
    if (p->pan.on) {
        pan_on(p, dt);
        return true;
    }
    if (g->x == 0 && g->y == 0)
        return false;
    f32 k = 1 - expf(-(f32)dt / 40), x = g->x * k, y = g->y * k;
    if (fabsf(g->x) + fabsf(g->y) < 2) {
        x = g->x;
        y = g->y;
    }
    g->x -= x;
    g->y -= y;
    win_wheel(p->w, p->glide_at.x, p->glide_at.y, x, y, (Mods){0});
    return g->x != 0 || g->y != 0;
}

/**
 * WM_GESTURENOTIFY: ask for fingers that move the page in both directions, with the speed they
 * leave it at, and for two that zoom.
 * @param p (PWin*)
 * @return (void)
 */
static void touch_begin(PWin* p) {
    GESTURECONFIG want[] = {{GID_PAN,
                             GC_PAN | GC_PAN_WITH_SINGLE_FINGER_VERTICALLY |
                                 GC_PAN_WITH_SINGLE_FINGER_HORIZONTALLY | GC_PAN_WITH_INERTIA,
                             GC_PAN_WITH_GUTTER},
                            {GID_ZOOM, GC_ZOOM, 0}};
    SetGestureConfig(p->hwnd, 0, ARRAY_LEN(want), want, sizeof *want);
}

/**
 * WM_GESTURE: scroll with a finger, or zoom by a step when two have moved apart or together enough.
 * @param p (PWin*)
 * @param lp (LPARAM)
 * @return (bool) false: something else
 */
static bool touch(PWin* p, LPARAM lp) {
    GESTUREINFO g = {.cbSize = sizeof g};
    if (!GetGestureInfo((HGESTUREINFO)lp, &g) || (g.dwID != GID_PAN && g.dwID != GID_ZOOM))
        return false;
    POINT pt = {g.ptsLocation.x, g.ptsLocation.y};
    ScreenToClient(p->hwnd, &pt);
    f32 k = p->w->dpr, apart = (f32)(g.ullArguments & 0xFFFFFFFF);
    Point at = {(f32)pt.x / k, (f32)pt.y / k}, by = {p->touch.x - at.x, p->touch.y - at.y};
    if (g.dwFlags & GF_BEGIN)
        p->apart = apart;
    else if (g.dwID == GID_PAN)
        win_wheel(p->w, p->touch_at.x, p->touch_at.y, by.x, by.y, (Mods){0});
    else if (p->apart > 0 && (apart > p->apart * 1.1f || apart < p->apart / 1.1f)) {
        win_zoom_by(p->w, apart / p->apart);
        p->apart = apart;
    }
    p->touch = at;
    if (g.dwFlags & GF_BEGIN)
        p->touch_at = at;
    CloseGestureInfoHandle((HGESTUREINFO)lp);
    plat_wake();
    return true;
}

/**
 * Show a cursor given as a CUR_ value of CSS.
 * @param w (Win*)
 * @param k (int)
 * @return (void)
 */
void plat_cursor(Win* w, int k) {
    static const struct {
        u8 css;
        LPCTSTR id;
    } map[] = {{CUR_POINTER, IDC_HAND},
               {CUR_HELP, IDC_HELP},
               {CUR_PROGRESS, IDC_APPSTARTING},
               {CUR_WAIT, IDC_WAIT},
               {CUR_CELL, IDC_CROSS},
               {CUR_CROSSHAIR, IDC_CROSS},
               {CUR_TEXT, IDC_IBEAM},
               {CUR_VERTICAL_TEXT, IDC_IBEAM},
               {CUR_ALIAS, IDC_HAND},
               {CUR_MOVE, IDC_SIZEALL},
               {CUR_NO_DROP, IDC_NO},
               {CUR_NOT_ALLOWED, IDC_NO},
               {CUR_GRAB, IDC_HAND},
               {CUR_GRABBING, IDC_SIZEALL},
               {CUR_E_RESIZE, IDC_SIZEWE},
               {CUR_W_RESIZE, IDC_SIZEWE},
               {CUR_EW_RESIZE, IDC_SIZEWE},
               {CUR_COL_RESIZE, IDC_SIZEWE},
               {CUR_N_RESIZE, IDC_SIZENS},
               {CUR_S_RESIZE, IDC_SIZENS},
               {CUR_NS_RESIZE, IDC_SIZENS},
               {CUR_ROW_RESIZE, IDC_SIZENS},
               {CUR_NE_RESIZE, IDC_SIZENESW},
               {CUR_SW_RESIZE, IDC_SIZENESW},
               {CUR_NESW_RESIZE, IDC_SIZENESW},
               {CUR_NW_RESIZE, IDC_SIZENWSE},
               {CUR_SE_RESIZE, IDC_SIZENWSE},
               {CUR_NWSE_RESIZE, IDC_SIZENWSE},
               {CUR_ALL_SCROLL, IDC_SIZEALL}};

    PWin* p = w->plat;
    if (w->cursor == k && (!p || p->cursor || k == CUR_NONE))
        return;
    w->cursor = k;
    if (!p)
        return;
    LPCTSTR id = IDC_ARROW;
    for (size_t i = 0; i < ARRAY_LEN(map); i++)
        if (map[i].css == k)
            id = map[i].id;
    p->cursor = k == CUR_NONE ? NULL : LoadCursorW(NULL, (LPCWSTR)id);
    if (p->inside && !p->pan.on && !w32_script.now)
        SetCursor(p->cursor);
}

/**
 * Take the characters that a press has made out of the queue.
 * @param p (PWin*)
 * @param alt (bool) Alt was down
 * @param out (Buf*)
 * @return (void)
 */
static void take_text(PWin* p, bool alt, Buf* out) {
    MSG c;
    if (w32_script.now) {
        buf_puts(out, str_c(w32_script.text));
        return;
    }
    UINT first = alt ? WM_SYSCHAR : WM_CHAR;
    WCHAR units[16];
    int n = 0;
    while (PeekMessageW(&c, p->hwnd, first, first + 1, PM_REMOVE))
        if (c.message == first && n < (int)ARRAY_LEN(units))
            units[n++] = (WCHAR)c.wParam;
    w32_utf8(units, n, out);
}

/**
 * Append what a key types without Control and Alt.
 * @param vk (UINT)
 * @param scan (UINT)
 * @param out (Buf*)
 * @return (void)
 */
static void plain_text(UINT vk, UINT scan, Buf* out) {
    BYTE state[256];
    WCHAR units[8];
    const int keep = 4;
    if (w32_script.now) {
        buf_puts(out, str_c(w32_script.text));
        return;
    }
    GetKeyboardState(state);
    state[VK_CONTROL] = state[VK_LCONTROL] = state[VK_RCONTROL] = 0;
    state[VK_MENU] = state[VK_LMENU] = state[VK_RMENU] = 0;
    int n = ToUnicodeEx(vk, scan, state, units, ARRAY_LEN(units), keep, GetKeyboardLayout(0));
    if (n > 0)
        w32_utf8(units, n, out);
}

/**
 * Return our number of the key of a message.
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (int) -1 when it has none
 */
static int key_number(WPARAM wp, LPARAM lp) {
    int scan     = (int)(lp >> 16 & 0xFF);
    bool far_key = lp >> 24 & 1;
    if (!scan) {
        UINT code = MapVirtualKeyW((UINT)wp, MAPVK_VK_TO_VSC_EX);
        scan      = (int)(code & 0xFF);
        far_key   = code >> 8 == 0xE0;
    }
    if (wp == VK_PAUSE)
        return -1;
    bool digit = (wp >= VK_NUMPAD0 && wp <= VK_NUMPAD9) || wp == VK_DECIMAL;
    if (!far_key && scan >= 0x47 && scan <= 0x53 && scan != 0x4A && scan != 0x4C && scan != 0x4E &&
        !digit)
        far_key = true;
    return keys_from_scan(scan, far_key);
}

/**
 * Tell whether the system acts on a press with Alt itself: closing and switching windows.
 * @param wp (WPARAM)
 * @return (bool)
 */
static bool is_system_key(WPARAM wp) {
    return wp == VK_F4 || wp == VK_SPACE || wp == VK_TAB || wp == VK_ESCAPE;
}

/**
 * Handle a modifier key.
 * @param p (PWin*)
 * @param wp (WPARAM)
 * @param vk (int) our number
 * @param down (bool)
 * @param repeat (bool)
 * @return (void)
 */
static void modifier(PWin* p, WPARAM wp, int vk, bool down, bool repeat) {
    Mods m   = w32_mods();
    bool tap = wp == VK_MENU && !down && p->alt;
    p->alt   = wp == VK_MENU && down && !m.ctrl && !m.shift && !m.meta && (p->alt || !repeat);
    if (!repeat)
        keys_changed(p->w, vk, m, down);
    if (tap && !rect_empty(p->w->g.menu))
        access_enter(p->w, (HitId){H_MENU, 0});
}

/**
 * Hand a press or a release of a plain key to the window, with the text it makes.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @param vk (int) our number
 * @return (void)
 */
static void plain_key(PWin* p, UINT msg, WPARAM wp, LPARAM lp, int vk) {
    bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    Mods m    = w32_mods();
    Buf text = {0}, plain = {0};
    if (down)
        take_text(p, msg == WM_SYSKEYDOWN, &text);
    plain_text((UINT)wp, (UINT)(lp >> 16 & 0xFF), &plain);
    if (m.ctrl && m.alt && text.n && (u8)text.p[0] >= 32 &&
        !str_eq(buf_str(&text), buf_str(&plain)))
        m.ctrl = m.alt = false;
    if (text.n == 1 && (u8)text.p[0] < 32)
        text.n = 0;
    KeyIn k = {.vk     = vk,
               .m      = m,
               .text   = down ? buf_str(&text) : buf_str(&plain),
               .plain  = buf_str(&plain),
               .repeat = down && lp >> 30 & 1};
    if (vk == 109 && !m.shift && !m.ctrl && !m.alt && down && !rect_empty(p->w->g.menu))
        caption_menu(p->w);
    else if (down)
        keys_down(p->w, &k);
    else
        keys_up(p->w, &k);
    buf_free(&text);
    buf_free(&plain);
}

/**
 * Handle a press or a release of a key.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (bool) false: the system does the rest
 */
static bool key(PWin* p, UINT msg, WPARAM wp, LPARAM lp) {
    bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN, repeat = down && lp >> 30 & 1;
    if (wp == VK_PACKET)
        return true;
    if (wp == VK_PROCESSKEY) {
        KeyInfo k = {.key = S("Process"), .code = S(""), .keycode = 229, .composing = p->marked};
        if (down)
            win_key(p->w, &k, true);
        return false;
    }
    int vk = key_number(wp, lp);
    if (vk < 0)
        return false;
    if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU || wp == VK_LWIN || wp == VK_RWIN ||
        wp == VK_CAPITAL) {
        modifier(p, wp, vk, down, repeat);
        return true;
    }
    Mods m = w32_mods();
    p->alt = false;
    if (down && p->pan.on) {
        pan(p, false, (Point){0});
        return true;
    }
    if (m.alt && !m.ctrl && is_system_key(wp) && !w32_script.now)
        return false;
    plain_key(p, msg, wp, lp, vk);
    return true;
}

/**
 * Insert a character that no press of a key explains: from the emoji panel, a keyboard on the
 * screen, or a program.
 * @param p (PWin*)
 * @param c (WCHAR)
 * @return (void)
 */
static void lone_char(PWin* p, WCHAR c) {
    WCHAR pair[2] = {p->lead, c};
    Buf b         = {0};
    p->lead       = 0;
    if (IS_HIGH_SURROGATE(c)) {
        p->lead = c;
        return;
    }
    if (IS_LOW_SURROGATE(c) && pair[0])
        w32_utf8(pair, 2, &b);
    else if (c >= 32 && c != 127)
        w32_utf8(&c, 1, &b);
    if (b.n)
        win_insert_text(p->w, buf_str(&b));
    buf_free(&b);
    plat_wake();
}

/**
 * Read a text of the input method.
 * @param ime (HIMC)
 * @param what (DWORD) a GCS_ constant
 * @param out (Buf*)
 * @param caret (LONG) UTF-16 units
 * @return (u32) the caret in bytes
 */
static u32 ime_text(HIMC ime, DWORD what, Buf* out, LONG caret) {
    LONG n = ImmGetCompositionStringW(ime, what, NULL, 0);
    if (n <= 0)
        return 0;
    WCHAR* s = xcalloc((size_t)n / 2 + 1, sizeof *s);
    ImmGetCompositionStringW(ime, what, s, (DWORD)n);
    w32_utf8(s, (int)CLAMP(caret, 0, n / 2), out);
    u32 at = (u32)out->n;
    out->n = 0;
    w32_utf8(s, (int)(n / 2), out);
    free(s);
    return at;
}

/**
 * Tell the input method where the caret is, so that its list of words opens there.
 * @param p (PWin*)
 * @param ime (HIMC)
 * @return (void)
 */
static void ime_place(PWin* p, HIMC ime) {
    Rect r              = win_caret_rect(p->w);
    f32 k               = p->w->dpr;
    POINT at            = {(LONG)(r.x * k), (LONG)(r.y * k)};
    RECT line           = {at.x, at.y, at.x + 1, (LONG)((r.y + r.h) * k)};
    CANDIDATEFORM words = {.dwStyle = CFS_EXCLUDE, .ptCurrentPos = at, .rcArea = line};
    COMPOSITIONFORM own = {.dwStyle = CFS_POINT, .ptCurrentPos = at};
    ImmSetCandidateWindow(ime, &words);
    ImmSetCompositionWindow(ime, &own);
}

/**
 * Turn the input method off while there is nothing to type into: it would keep the letters that are
 * shortcuts of a page.
 * @param p (PWin*)
 * @return (void)
 */
void w32_ime_when(PWin* p) {
    Tab* t = win_tab(p->w);
    Rect r;
    if (!p->w->key || app.in_page)
        return;
    bool plain =
        !win_field(p->w) && !(t && t->page && page_layout(t->page) && page_caret_rect(t->page, &r));
    if (plain != p->plain)
        ImmAssociateContextEx(p->hwnd, NULL, plain ? 0 : IACE_DEFAULT);
    p->plain = plain;
}

/**
 * WM_IME_COMPOSITION: insert what is final and mark what is not.
 * @param p (PWin*)
 * @param lp (LPARAM) what has changed
 * @return (void)
 */
static void ime_change(PWin* p, LPARAM lp) {
    HIMC ime = ImmGetContext(p->hwnd);
    Buf b    = {0};
    if (!ime)
        return;
    if (lp & GCS_RESULTSTR) {
        ime_text(ime, GCS_RESULTSTR, &b, 0);
        p->marked = false;
        win_insert_text(p->w, buf_str(&b));
        b.n = 0;
    }
    if (p->w && (lp & GCS_COMPSTR || !lp)) {
        u32 at =
            ime_text(ime, GCS_COMPSTR, &b, ImmGetCompositionStringW(ime, GCS_CURSORPOS, NULL, 0));
        if (b.n || p->marked)
            win_mark_text(p->w, buf_str(&b), at, at);
        p->marked = b.n > 0;
    }
    if (p->w)
        ime_place(p, ime);
    ImmReleaseContext(p->hwnd, ime);
    buf_free(&b);
    plat_wake();
}

/**
 * Handle the messages of input methods.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @param out (LRESULT*)
 * @return (bool) false: the system does the rest
 */
static bool ime(PWin* p, UINT msg, WPARAM wp, LPARAM lp, LRESULT* out) {
    switch (msg) {
    case WM_IME_SETCONTEXT:
        *out = DefWindowProcW(p->hwnd, msg, wp, lp & ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW);
        return true;
    case WM_IME_STARTCOMPOSITION: {
        HIMC h = ImmGetContext(p->hwnd);
        if (h) {
            ime_place(p, h);
            ImmReleaseContext(p->hwnd, h);
        }
        return true;
    }
    case WM_IME_COMPOSITION:
        ime_change(p, lp);
        return true;
    case WM_IME_ENDCOMPOSITION:
        if (p->marked)
            win_mark_text(p->w, S(""), 0, 0);
        p->marked = false;
        plat_wake();
        return true;
    default:
        return false;
    }
}

/**
 * Drop the unfinished text of the input method, as when the focus moves.
 * @param w (Win*)
 * @return (void)
 */
void plat_ime_reset(Win* w) {
    PWin* p = w->plat;
    HIMC h  = p && p->marked ? ImmGetContext(p->hwnd) : NULL;
    if (!h)
        return;
    p->marked = false;
    ImmNotifyIME(h, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
    ImmReleaseContext(p->hwnd, h);
}

/**
 * Handle a message of the pointer, the keyboard or an input method.
 * @param p (PWin*)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @param out (LRESULT*)
 * @return (bool) false: not one of these, or the system does the rest
 */
bool w32_input(PWin* p, UINT msg, WPARAM wp, LPARAM lp, LRESULT* out) {
    switch (msg) {
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        wheel(p, wp, lp, msg == WM_MOUSEHWHEEL);
        return true;
    case WM_GESTURENOTIFY:
        touch_begin(p);
        return false;
    case WM_GESTURE:
        return touch(p, lp);
    case WM_SETCURSOR:
        if (LOWORD(lp) != HTCLIENT)
            return false;
        SetCursor(p->pan.on                               ? LoadCursorW(NULL, (LPCWSTR)IDC_SIZEALL)
                  : p->cursor || p->w->cursor == CUR_NONE ? p->cursor
                                                          : LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
        *out = TRUE;
        return true;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
        return key(p, msg, wp, lp);
    case WM_CHAR:
        lone_char(p, (WCHAR)wp);
        return true;
    case WM_SYSCHAR:
        return wp != ' ';
    default:
        return pointer(p, msg, wp, lp, out) || ime(p, msg, wp, lp, out);
    }
}
