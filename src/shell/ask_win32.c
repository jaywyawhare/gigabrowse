#include "image.h"
#include "keydown.h"
#include "os.h"
#include "win32.h"
#include "release.h"
#include "mirror.h"
#include <shlwapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <uxtheme.h>

enum { ID_FIELD = 100, ID_SECRET, ID_QUIET };

typedef struct Ask {
    int kind;
    WCHAR *heading, *msg, *deflt;
    Buf* out;
    bool* suppress;
    HFONT font, bold;
    HBRUSH ground;
    int dpi;
} Ask;

static Buf script_clip;

/**
 * Convert a measure of the design to device pixels.
 * @param a (const Ask*)
 * @param v (int)
 * @return (int)
 */
static int dip(const Ask* a, int v) { return MulDiv(v, a->dpi, 96); }

/**
 * Return how tall a text is in lines of a width, up to a limit.
 * @param h (HWND)
 * @param f (HFONT)
 * @param s (const WCHAR*)
 * @param width (int)
 * @param most (int)
 * @return (int)
 */
static int text_height(HWND h, HFONT f, const WCHAR* s, int width, int most) {
    RECT r      = {0, 0, width, 0};
    HDC dc      = GetDC(h);
    HGDIOBJ old = SelectObject(dc, f);
    DrawTextW(dc, s, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(h, dc);
    return MIN((int)r.bottom, most);
}

/**
 * Add a control to a dialog.
 * @param h (HWND)
 * @param a (const Ask*)
 * @param cls (const WCHAR*)
 * @param text (const WCHAR*)
 * @param style (DWORD)
 * @param id (int)
 * @param r (RECT) left, top, width, height
 * @return (HWND)
 */
static HWND add(HWND h, const Ask* a, const WCHAR* cls, const WCHAR* text, DWORD style, int id,
                RECT r) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, r.left, r.top, r.right,
                             r.bottom, h, (HMENU)(intptr_t)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)(id < 0 ? a->bold : a->font), 0);
    w32_dark_controls(c);
    return c;
}

/**
 * Add a line to write in.
 * @param h (HWND)
 * @param a (const Ask*)
 * @param label (const WCHAR*) what stands over it, or NULL
 * @param id (int) ID_FIELD or ID_SECRET
 * @param at (RECT) left, top and width
 * @return (int) how much room it takes
 */
static int add_field(HWND h, const Ask* a, const WCHAR* label, int id, RECT at) {
    int above = label ? dip(a, 20) : 0;
    if (label)
        add(h, a, L"STATIC", label, SS_NOPREFIX, 0, (RECT){at.left, at.top, at.right, above});
    add(h, a, L"EDIT", id == ID_FIELD ? a->deflt : L"",
        WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL | (id == ID_SECRET ? ES_PASSWORD : 0), id,
        (RECT){at.left, at.top + above, at.right, dip(a, 26)});
    return above + dip(a, 38);
}

/**
 * Append what is in a field.
 * @param field (HWND)
 * @param out (Buf*)
 * @return (void)
 */
static void field_text(HWND field, Buf* out) {
    int n       = GetWindowTextLengthW(field);
    size_t size = ((size_t)n + 1) * sizeof(WCHAR);
    WCHAR* s    = xcalloc(1, size);
    n           = GetWindowTextW(field, s, n + 1);
    w32_utf8(s, n, out);
    SecureZeroMemory(s, size);
    free(s);
}

/**
 * Return how wide a text is in the font of the dialogs.
 * @param h (HWND)
 * @param a (const Ask*)
 * @param s (const WCHAR*)
 * @return (int)
 */
static int line_width(HWND h, const Ask* a, const WCHAR* s) {
    SIZE z      = {0};
    HDC dc      = GetDC(h);
    HGDIOBJ old = SelectObject(dc, a->font);
    GetTextExtentPoint32W(dc, s, (int)wcslen(s), &z);
    SelectObject(dc, old);
    ReleaseDC(h, dc);
    return (int)z.cx;
}

/**
 * Add the buttons, the first one left of the other.
 * @param h (HWND)
 * @param a (const Ask*)
 * @param right (int) where they end
 * @param y (int)
 * @return (int) how much room they take
 */
static int add_buttons(HWND h, const Ask* a, int right, int y) {
    HWND made[2] = {0};
    int tall     = dip(a, 30);
    for (int i = a->kind ? 1 : 0; i >= 0; i--) {
        WCHAR* s = w32_wide(str_c(dialog_title(a->kind, !i)));
        int wide = MAX(dip(a, 96), line_width(h, a, s) + dip(a, 28));
        DWORD as = WS_TABSTOP | (i ? BS_PUSHBUTTON : BS_DEFPUSHBUTTON);
        made[i] =
            add(h, a, L"BUTTON", s, as, i ? IDCANCEL : IDOK, (RECT){right - wide, y, wide, tall});
        right -= wide + dip(a, 8);
        free(s);
    }
    if (made[1])
        SetWindowPos(made[1], made[0], 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    return tall;
}

/**
 * Fill a dialog with its texts and buttons and give it the size they need.
 * @param h (HWND)
 * @param a (Ask*)
 * @return (void)
 */
static void lay_out(HWND h, Ask* a) {
    NONCLIENTMETRICSW m = {.cbSize = sizeof m};
    a->dpi              = (int)GetDpiForWindow(h);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, (UINT)a->dpi);
    a->font                  = CreateFontIndirectW(&m.lfMessageFont);
    m.lfMessageFont.lfWeight = FW_SEMIBOLD;
    a->bold                  = CreateFontIndirectW(&m.lfMessageFont);
    int pad = dip(a, 20), width = dip(a, 400), y = pad;
    int tall = text_height(h, a->bold, a->heading, width, dip(a, 80));
    add(h, a, L"STATIC", a->heading, SS_NOPREFIX | SS_EDITCONTROL, -1, (RECT){pad, y, width, tall});
    y += tall + dip(a, 8);
    tall = text_height(h, a->font, a->msg, width, 1 << 20);
    if (*a->msg && tall > dip(a, 260)) {
        add(h, a, L"EDIT", a->msg, ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP,
            ID_QUIET + 1, (RECT){pad, y, width, dip(a, 260)});
        y += dip(a, 260) + dip(a, 12);
    } else if (*a->msg) {
        add(h, a, L"STATIC", a->msg, SS_NOPREFIX | SS_EDITCONTROL, 0, (RECT){pad, y, width, tall});
        y += tall + dip(a, 12);
    }
    if (a->kind == 2)
        y += add_field(h, a, NULL, ID_FIELD, (RECT){pad, y, width, 0});
    if (a->kind == 4) {
        y += add_field(h, a, L"User name", ID_FIELD, (RECT){pad, y, width, 0});
        y += add_field(h, a, L"Password", ID_SECRET, (RECT){pad, y, width, 0});
    }
    if (a->suppress) {
        add(h, a, L"BUTTON", L"Don\x2019t let this page open more dialogs",
            WS_TABSTOP | BS_AUTOCHECKBOX, ID_QUIET, (RECT){pad, y, width, dip(a, 22)});
        y += dip(a, 22) + dip(a, 12);
    }
    y += dip(a, 8);
    y += add_buttons(h, a, pad + width, y) + pad;
    RECT r = {0, 0, width + 2 * pad, y}, o;
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongW(h, GWL_STYLE), FALSE, 0, (UINT)a->dpi);
    if (!GetWindow(h, GW_OWNER) || !GetWindowRect(GetWindow(h, GW_OWNER), &o))
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &o, 0);
    int w = r.right - r.left, tallest = r.bottom - r.top;
    SetWindowPos(h, NULL, o.left + (o.right - o.left - w) / 2,
                 o.top + MAX(0, (o.bottom - o.top - tallest) / 3), w, tallest, SWP_NOZORDER);
}

/**
 * Keep what the user has answered.
 * @param h (HWND)
 * @param a (const Ask*)
 * @param ok (bool)
 * @return (void)
 */
static void answer(HWND h, const Ask* a, bool ok) {
    if (a->suppress)
        *a->suppress = IsDlgButtonChecked(h, ID_QUIET) == BST_CHECKED;
    HWND field = GetDlgItem(h, ID_FIELD);
    if (ok && field && a->out) {
        field_text(field, a->out);
        if (a->kind == 4) {
            buf_putc(a->out, '\n');
            field_text(GetDlgItem(h, ID_SECRET), a->out);
        }
    }
    DeleteObject(a->font);
    DeleteObject(a->bold);
    if (a->ground)
        DeleteObject(a->ground);
}

/**
 * Dialog procedure of all our dialogs.
 * @param h (HWND)
 * @param msg (UINT)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (INT_PTR)
 */
static INT_PTR on_dialog(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Ask* a = (Ask*)GetWindowLongPtrW(h, DWLP_USER);
    switch (msg) {
    case WM_INITDIALOG: {
        a = (Ask*)lp;
        SetWindowLongPtrW(h, DWLP_USER, lp);
        w32_look_window(h);
        SetWindowTextW(h, L"" APP_NAME);
        a->ground = app.dark ? CreateSolidBrush(RGB(43, 43, 43)) : NULL;
        lay_out(h, a);
        HWND field = GetDlgItem(h, ID_FIELD);
        SetFocus(field ? field : GetDlgItem(h, a->kind == 3 || a->kind > 4 ? IDCANCEL : IDOK));
        SendMessageW(field, EM_SETSEL, 0, -1);
        w32_script_dialog(h);
        return FALSE;
    }
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
        if (!a || !a->ground)
            return FALSE;
        SetTextColor((HDC)wp, RGB(240, 240, 240));
        SetBkColor((HDC)wp, RGB(43, 43, 43));
        return (INT_PTR)a->ground;
    case WM_COMMAND:
        if (LOWORD(wp) != IDOK && LOWORD(wp) != IDCANCEL)
            return FALSE;
        answer(h, a, LOWORD(wp) == IDOK);
        w32_script_dialog(NULL);
        EndDialog(h, LOWORD(wp) == IDOK);
        return TRUE;
    default:
        return FALSE;
    }
}

/**
 * Show an alert, confirm, prompt, leave or login dialog, or one about downloads (kind 0 to 6), and
 * wait, with pages standing still.
 * @param w (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int) 1 for the first button
 */
int plat_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                bool* suppress) {
    if (!w32_running)
        return 0;
    if (drive_asks())
        return drive_dialog(kind, msg.n ? msg : str_c(heading), deflt, out, suppress);

    struct {
        DLGTEMPLATE t;
        WORD menu, cls, title;
    } blank = {.t = {.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_NOIDLEMSG,
                     .dwExtendedStyle = mirrored() ? WS_EX_LAYOUTRTL : 0}};

    PWin* p = w ? w->plat : NULL;
    Ask a   = {.kind     = kind,
               .heading  = w32_wide(str_c(heading)),
               .msg      = w32_wide(str_sub(msg, 0, 20000)),
               .deflt    = w32_wide(deflt),
               .out      = out,
               .suppress = suppress};
    if (p)
        SetForegroundWindow(p->hwnd);
    KEEP_APP;
    app.in_page++;
    w32_wait_begin();
    const f64 shown = now_ms();
    INT_PTR r       = DialogBoxIndirectParamW(GetModuleHandleW(NULL), &blank.t, p ? p->hwnd : NULL,
                                              on_dialog, (LPARAM)&a);
    w32_wait_end();
    app_enter(kept_app);
    app.in_page--;
    free(a.heading);
    free(a.msg);
    free(a.deflt);
    if (kind >= DIALOG_OUTSIDE && now_ms() - shown < 500)
        return 0;
    return r == 1;
}

/**
 * Append the pattern of one entry of an accept attribute: ".png", "image/png" or "image/ *".
 * @param s (Str)
 * @param out (Buf*)
 * @return (bool) false for a type we do not know: never hide files because of it
 */
static bool add_pattern(Str s, Buf* out) {
    static const struct {
        const char *type, *files;
    } groups[] = {
        {"image/*", "*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp;*.svg;*.avif;*.ico;*.tif;*.tiff"},
        {"video/*", "*.mp4;*.m4v;*.webm;*.mov;*.mkv;*.avi;*.wmv;*.mpg;*.mpeg"},
        {"audio/*", "*.mp3;*.m4a;*.aac;*.ogg;*.opus;*.wav;*.flac;*.wma"}};

    if (out->n)
        buf_putc(out, ';');
    if (s.p[0] == '.') {
        for (size_t i = 1; i < s.n; i++)
            if (!ch_alpha(s.p[i]) && !ch_digit(s.p[i]) && s.p[i] != '-' && s.p[i] != '_' &&
                s.p[i] != '.')
                return false;
        buf_puts(out, S("*"));
        buf_puts(out, s);
        return true;
    }
    for (size_t i = 0; i < ARRAY_LEN(groups); i++)
        if (str_ieq(s, str_c(groups[i].type))) {
            buf_puts(out, str_c(groups[i].files));
            return true;
        }
    if (str_find(s, S("\\")) >= 0 || s.n > 100)
        return false;
    char key[160];
    WCHAR ending[32];
    DWORD n = sizeof ending;
    snprintf(key, sizeof key, "MIME\\Database\\Content Type\\" STR_FMT, STR_ARG(s));
    WCHAR* wkey = w32_wide(str_c(key));
    LSTATUS r =
        RegGetValueW(HKEY_CLASSES_ROOT, wkey, L"Extension", RRF_RT_REG_SZ, NULL, ending, &n);
    free(wkey);
    if (r)
        return false;
    buf_puts(out, S("*"));
    w32_utf8(ending, -1, out);
    return true;
}

/**
 * Turn an accept attribute into patterns for file names.
 * @param accept (Str)
 * @param out (Buf*) empty when any file is allowed
 * @return (void)
 */
static void accept_patterns(Str accept, Buf* out) {
    for (size_t i = 0; i < accept.n && out->n < 4000;) {
        size_t e = i;
        while (e < accept.n && accept.p[e] != ',')
            e++;
        Str s = str_trim(str_sub(accept, i, e));
        i     = e + 1;
        if (s.n && !add_pattern(s, out)) {
            out->n = 0;
            return;
        }
    }
}

/**
 * Append the path of an item of the shell, with "/" between the names.
 * @param it (IShellItem*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool item_path(IShellItem* it, Buf* out) {
    WCHAR* s = NULL;
    if (FAILED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &s)))
        return false;
    size_t from = out->n;
    w32_utf8(s, -1, out);
    CoTaskMemFree(s);
    for (size_t i = from; i < out->n; i++)
        if (out->p[i] == '\\')
            out->p[i] = '/';
    return true;
}

/**
 * Show a panel for files and wait, with pages standing still.
 * @param w (Win*)
 * @param d (IFileDialog*)
 * @return (bool) false when it was cancelled
 */
static bool panel_run(Win* w, IFileDialog* d) {
    PWin* p = w ? w->plat : NULL;
    KEEP_APP;
    app.in_page++;
    w32_wait_begin();
    HRESULT r = IFileDialog_Show(d, p ? p->hwnd : NULL);
    w32_wait_end();
    app_enter(kept_app);
    app.in_page--;
    return SUCCEEDED(r);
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
    IFileOpenDialog* d = NULL;
    IShellItemArray* v = NULL;
    DWORD n            = 0;
    Buf patterns       = {0};
    FILEOPENDIALOGOPTIONS how;
    if (w32_running && drive_asks())
        return drive_panel(false, "", each, ud);
    if (!w32_running || FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                                &IID_IFileOpenDialog, (void**)&d)))
        return 0;
    IFileOpenDialog_GetOptions(d, &how);
    IFileOpenDialog_SetOptions(d, how | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR |
                                      FOS_DONTADDTORECENT | (multiple ? FOS_ALLOWMULTISELECT : 0) |
                                      (dirs ? FOS_PICKFOLDERS : 0));
    accept_patterns(accept, &patterns);
    WCHAR* spec               = w32_wide(buf_str(&patterns));
    COMDLG_FILTERSPEC types[] = {{L"Files for this page", spec}, {L"All files", L"*.*"}};
    if (*spec && !dirs)
        IFileOpenDialog_SetFileTypes(d, 2, types);
    if (panel_run(w, (IFileDialog*)d) && SUCCEEDED(IFileOpenDialog_GetResults(d, &v)))
        IShellItemArray_GetCount(v, &n);
    for (DWORD i = 0; i < n; i++) {
        IShellItem* it;
        Buf path = {0};
        if (FAILED(IShellItemArray_GetItemAt(v, i, &it)))
            continue;
        if (item_path(it, &path))
            each(ud, buf_str(&path));
        buf_free(&path);
        IShellItem_Release(it);
    }
    if (v)
        IShellItemArray_Release(v);
    IFileOpenDialog_Release(d);
    free(spec);
    buf_free(&patterns);
    return (int)n;
}

/**
 * Append a path to a buffer.
 * @param ud (void*) a Buf
 * @param path (Str)
 * @return (void)
 */
static void one_path(void* ud, Str path) { buf_puts(ud, path); }

/**
 * Ask where to save a file and append the path.
 * @param w (Win*)
 * @param name (const char*)
 * @param path (Buf*)
 * @return (bool) false when it was cancelled
 */
bool plat_save_panel(Win* w, const char* name, Buf* path) {
    IFileSaveDialog* d = NULL;
    IShellItem* it     = NULL;
    if (w32_running && drive_asks())
        return drive_panel(true, name, one_path, path) > 0;
    if (!w32_running || FAILED(CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER,
                                                &IID_IFileSaveDialog, (void**)&d)))
        return false;
    WCHAR* file = w32_wide(str_c(name));
    for (WCHAR* c = file; *c; c++)
        if (*c < 32 || wcschr(L"\\/:*?\"<>|", *c))
            *c = L'-';
    WCHAR* dot = wcsrchr(file, L'.');
    FILEOPENDIALOGOPTIONS how;
    IFileSaveDialog_GetOptions(d, &how);
    IFileSaveDialog_SetOptions(d, how | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR |
                                      FOS_OVERWRITEPROMPT | FOS_DONTADDTORECENT);
    IFileSaveDialog_SetFileName(d, file);
    WCHAR pattern[40];
    if (dot && dot != file && wcslen(dot) < 32) {
        swprintf(pattern, ARRAY_LEN(pattern), L"*%ls", dot);
        COMDLG_FILTERSPEC types[] = {{dot + 1, pattern}, {L"All files", L"*.*"}};
        IFileSaveDialog_SetFileTypes(d, 2, types);
        IFileSaveDialog_SetDefaultExtension(d, dot + 1);
    }
    bool ok = panel_run(w, (IFileDialog*)d) && SUCCEEDED(IFileSaveDialog_GetResult(d, &it)) &&
              item_path(it, path);
    if (it)
        IShellItem_Release(it);
    IFileSaveDialog_Release(d);
    free(file);
    return ok;
}

static bool menu_open;

/**
 * Tell whether a context menu is open.
 * @return (bool)
 */
bool plat_menu_open(void) { return menu_open; }

/**
 * Fill a menu and those below it.
 * @param items (const MenuItem*)
 * @param levels (const u8*) or NULL
 * @param n (int)
 * @return (HMENU)
 */
static HMENU fill_menu(const MenuItem* items, const u8* levels, int n) {
    HMENU menus[16] = {CreatePopupMenu()};
    for (int i = 0; i < n; i++) {
        const int level = levels ? MIN((int)levels[i], (int)ARRAY_LEN(menus) - 1) : 0;
        const bool more =
            levels && i + 1 < n && levels[i + 1] > level && level + 1 < (int)ARRAY_LEN(menus);
        Buf b = {0};
        Str t = str_cut(tr_text(str_c(items[i].title)), 240);
        for (size_t k = 0; k < t.n; k++) {
            if (t.p[k] == '&')
                buf_putc(&b, '&');
            buf_putc(&b, t.p[k]);
        }
        WCHAR* s = w32_wide(buf_str(&b));
        UINT how = items[i].title ? MF_STRING | (items[i].disabled ? MF_GRAYED : 0) |
                                        (items[i].checked ? MF_CHECKED : 0)
                                  : MF_SEPARATOR;
        if (more)
            menus[level + 1] = CreatePopupMenu();
        AppendMenuW(menus[level], how | (more ? MF_POPUP : 0),
                    more ? (UINT_PTR)menus[level + 1] : (UINT_PTR)items[i].id,
                    items[i].title ? s : NULL);
        free(s);
        buf_free(&b);
    }
    return menus[0];
}

/**
 * Show a context menu at a window point and return the id chosen.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param items (const MenuItem*)
 * @param levels (const u8*) of each item, 0 for those in the menu itself; NULL: all are
 * @param n (int)
 * @return (int) 0 for none
 */
int plat_menu_tree(Win* w, f32 x, f32 y, const MenuItem* items, const u8* levels, int n) {
    PWin* p = w32_running ? w->plat : NULL;
    if (!p || n <= 0)
        return 0;
    if (drive_asks())
        return drive_menu(items, n);
    HMENU m  = fill_menu(items, levels, n);
    POINT at = {(LONG)(mirror_x(w, x) * w->dpr), (LONG)(y * w->dpr)};
    ClientToScreen(p->hwnd, &at);
    ReleaseCapture();
    KEEP_APP;
    app.in_page++;
    w32_script_menu(m);
    menu_open = true;
    if (!drive_file)
        SetForegroundWindow(p->hwnd);
    int r      = TrackPopupMenuEx(m,
                                  TPM_RETURNCMD | TPM_RIGHTBUTTON |
                                      (mirrored() ? TPM_LAYOUTRTL | TPM_RIGHTALIGN
                                       : GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN
                                                                                : 0),
                                  at.x, at.y, p->hwnd, NULL);
    int picked = w32_script_menu(NULL);
    menu_open  = false;
    app_enter(kept_app);
    app.in_page--;
    DestroyMenu(m);
    w->cursor = -1;
    plat_wake();
    return picked ? picked : r;
}

/**
 * Show a context menu.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param items (const MenuItem*)
 * @param n (int)
 * @return (int) the id of the chosen item, 0 for none
 */
int plat_menu(Win* w, f32 x, f32 y, const MenuItem* items, int n) {
    return plat_menu_tree(w, x, y, items, NULL, n);
}

/**
 * Offer to hand the address of a page on.
 * @param w (Win*)
 * @param at (Rect)
 * @param url (Str)
 * @param title (Str)
 * @return (void)
 */
void plat_share(Win* w, Rect at, Str url, Str title) { share_steps(w, at, url, title); }

/**
 * Open the clipboard; another program may have it for a moment.
 * @return (bool)
 */
static bool clip_open(void) {
    PWin* p = w32_front();
    for (int i = 0; i < 8; i++) {
        if (OpenClipboard(p ? p->hwnd : NULL))
            return true;
        os_sleep(5);
    }
    return false;
}

/**
 * Append the text of the clipboard, with the line ends of the web.
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool plat_clip_read(Buf* out) {
    if (!w32_running || drive_asks()) {
        buf_puts(out, buf_str(&script_clip));
        return script_clip.n > 0;
    }
    if (!clip_open())
        return false;
    HANDLE h       = GetClipboardData(CF_UNICODETEXT);
    const WCHAR* s = h ? GlobalLock(h) : NULL;
    if (s) {
        Buf b    = {0};
        size_t n = GlobalSize(h) / sizeof *s;
        w32_utf8(s, (int)wcsnlen(s, n), &b);
        for (size_t i = 0; i < b.n; i++)
            if (b.p[i] != '\r' || i + 1 >= b.n || b.p[i + 1] != '\n')
                buf_putc(out, b.p[i]);
        buf_free(&b);
        GlobalUnlock(h);
    }
    CloseClipboard();
    return s != NULL;
}

/**
 * Put a text on the clipboard, with the line ends of Windows.
 * @param s (Str)
 * @return (void)
 */
void plat_clip_write(Str s) {
    Buf b = {0};
    if (!w32_running || drive_asks()) {
        buf_puts(&b, s);
        buf_free(&script_clip);
        script_clip = b;
        return;
    }
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] == '\n' && (!i || s.p[i - 1] != '\r'))
            buf_putc(&b, '\r');
        buf_putc(&b, s.p[i]);
    }
    WCHAR* t  = w32_wide(buf_str(&b));
    size_t n  = (wcslen(t) + 1) * sizeof *t;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
    buf_free(&b);
    if (h && clip_open()) {
        memcpy(GlobalLock(h), t, n);
        GlobalUnlock(h);
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, h))
            h = NULL;
        if (app.prof.incognito)
            w32_clip_secret();
        CloseClipboard();
    }
    GlobalFree(h);
    free(t);
}

/**
 * Put a table on the clipboard, as text and as HTML, which Windows wants with the places of its
 * parts in front of it.
 * @param s (Str)
 * @param html (Str)
 * @return (void)
 */
void plat_clip_table(Str s, Str html) {
    static const WCHAR name[] = {'H', 'T', 'M', 'L', ' ', 'F', 'o', 'r', 'm', 'a', 't', 0};
    static const char head[]  = "Version:0.9\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\n"
                                "StartFragment:%010zu\r\nEndFragment:%010zu\r\n";
    const Str open            = S("<html><body><!--StartFragment-->"),
              end             = S("<!--EndFragment--></body></html>");
    const size_t from         = sizeof head - 1 + 4 * (10 - 6);
    const size_t a = from + open.n, b = a + html.n;
    Buf all = {0};
    plat_clip_write(s);
    if (!w32_running || drive_asks())
        return;
    buf_printf(&all, head, from, b + end.n, a, b);
    buf_puts(&all, open);
    buf_puts(&all, html);
    buf_puts(&all, end);
    buf_putc(&all, 0);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, all.n);
    void* to  = h ? GlobalLock(h) : NULL;
    if (to) {
        memcpy(to, all.p, all.n);
        GlobalUnlock(h);
        if (clip_open()) {
            if (SetClipboardData(RegisterClipboardFormatW(name), h))
                h = NULL;
            CloseClipboard();
        }
    }
    GlobalFree(h);
    buf_free(&all);
}

/**
 * Turn a decoded picture into what old programs take: rows from below, with white behind it.
 * @param s (const Surface*)
 * @return (HGLOBAL) of CF_DIB, or NULL
 */
static HGLOBAL as_dib(const Surface* s) {
    const size_t row = (size_t)s->w * 4;
    HGLOBAL h        = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + row * (size_t)s->h);
    char* to         = h ? GlobalLock(h) : NULL;
    if (!to)
        return h;
    BITMAPINFOHEADER head = {.biSize      = sizeof head,
                             .biWidth     = s->w,
                             .biHeight    = s->h,
                             .biPlanes    = 1,
                             .biBitCount  = 32,
                             .biSizeImage = (DWORD)(row * (size_t)s->h)};
    memcpy(to, &head, sizeof head);
    for (int y = 0; y < s->h; y++) {
        u32* out = (u32*)(to + sizeof head + row * (size_t)(s->h - 1 - y));
        for (int x = 0; x < s->w; x++) {
            const u32 px = s->px[(size_t)y * (size_t)s->stride + (size_t)x], gap = 255 - (px >> 24);
            out[x] = 0xFF000000u | ((px & 0xFFFFFF) + gap * 0x010101u);
        }
    }
    GlobalUnlock(h);
    return h;
}

/**
 * Put a picture on the clipboard, as PNG and as a bitmap.
 * @param png (Str)
 * @return (bool)
 */
bool plat_clip_picture(Str png) {
    if (!w32_running || drive_asks()) {
        script_clip.n = 0;
        buf_puts(&script_clip, png);
        return png.n > 0;
    }
    Image* im   = image_decode(png);
    HGLOBAL dib = im && im->nframes ? as_dib(im->frames[0].s) : NULL, h = NULL;
    if (im)
        image_free(im);
    if (!clip_open()) {
        GlobalFree(dib);
        return false;
    }
    EmptyClipboard();
    h       = GlobalAlloc(GMEM_MOVEABLE, png.n);
    void* p = h ? GlobalLock(h) : NULL;
    if (p) {
        memcpy(p, png.p, png.n);
        GlobalUnlock(h);
    }
    const bool one = p && SetClipboardData(RegisterClipboardFormatW(L"PNG"), h);
    if (!one)
        GlobalFree(h);
    const bool two = dib && SetClipboardData(CF_DIB, dib);
    if (!two)
        GlobalFree(dib);
    if (app.prof.incognito)
        w32_clip_secret();
    CloseClipboard();
    return one || two;
}

/**
 * Convert a path for the shell, with its own separator.
 * @param path (const char*)
 * @return (WCHAR*) allocated
 */
static WCHAR* shell_path(const char* path) {
    WCHAR* s = w32_wide(str_c(path));
    for (WCHAR* c = s; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    return s;
}

/**
 * Show a file in Explorer.
 * @param path (const char*)
 * @return (void)
 */
void plat_reveal(const char* path) {
    WCHAR* s              = shell_path(path);
    PIDLIST_ABSOLUTE item = w32_running ? ILCreateFromPathW(s) : NULL;
    if (item) {
        SHOpenFolderAndSelectItems(item, 0, NULL, 0);
        ILFree(item);
    }
    free(s);
}

/**
 * Tell the system who sent a file: here that is a note on the file itself, see os_came_from.
 * @param path (const char*)
 * @param origin (Str)
 * @return (bool) false: nothing was done
 */
bool plat_quarantine(const char* path, Str origin) { return false; }

/**
 * Do nothing: a file with its name is seen by all at once here.
 * @param path (const char*)
 * @return (void)
 */
void plat_downloaded(const char* path) {}

/**
 * Open a file or an address of the system with the program that is set for it.
 * @param s (const WCHAR*)
 * @return (void)
 */
static void shell_open(const WCHAR* s) {
    PWin* p = w32_front();
    if (w32_running)
        ShellExecuteW(p ? p->hwnd : NULL, L"open", s, NULL, NULL, SW_SHOWNORMAL);
}

/**
 * Open a file with its default program.
 * @param path (const char*)
 * @return (void)
 */
void plat_open_file(const char* path) {
    WCHAR* s = shell_path(path);
    shell_open(s);
    free(s);
}

/**
 * Get the name of the program that opens an address.
 * @param url (const char*)
 * @param name (Buf*)
 * @return (bool) false when there is none
 */
bool plat_program_for(const char* url, Buf* name) {
    WCHAR said[200];
    DWORD n = ARRAY_LEN(said);
    if (!w32_running)
        return false;
    if (drive_asks()) {
        buf_puts(name, tr_text(S("Another Program")));
        return !strstr(url, "nobody");
    }
    const ptrdiff_t end = str_find_ch(str_c(url), ':');
    WCHAR* scheme       = w32_wide(str_n(url, end > 0 ? (size_t)end : 0));

    const bool ok = end > 1 && SUCCEEDED(AssocQueryStringW(ASSOCF_IS_PROTOCOL | ASSOCF_NOTRUNCATE,
                                                           ASSOCSTR_FRIENDLYAPPNAME, scheme,
                                                           L"open", said, &n));
    if (ok)
        w32_utf8(said, -1, name);
    free(scheme);
    return ok;
}

/**
 * Open an address in the program that it is for.
 * @param url (const char*)
 * @return (void)
 */
void plat_open_url(const char* url) {
    if (drive_asks()) {
        printf("outside: %s\n", url);
        return;
    }
    const ptrdiff_t end = str_find_ch(str_c(url), ':');
    if (end < 2)
        return;
    WCHAR* s = w32_wide(str_c(url));
    shell_open(s);
    free(s);
}

/**
 * Open the settings for what programs may read.
 * @return (void)
 */
void plat_privacy_settings(void) { shell_open(L"ms-settings:privacy-broadfilesystemaccess"); }

/**
 * Play the alert sound.
 * @return (void)
 */
void plat_beep(void) {
    if (w32_running && !drive_file)
        MessageBeep(MB_OK);
}

/**
 * Tell what this program is.
 * @return (void)
 */
void plat_about(void) {
    Buf b = {0};
    buf_printf(&b, "Version %s\n", release_info.version);
    os_describe(&b);
    plat_dialog(app.wins.n ? app_front() : NULL, 0, APP_NAME, buf_str(&b), S(""), NULL, NULL);
    buf_free(&b);
}

/**
 * Write the time of day the way the user's settings do.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
void plat_time(char* out, size_t cap) {
    WCHAR s[80];
    Buf b = {0};
    if (GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, NULL, NULL, s, ARRAY_LEN(s)))
        w32_utf8(s, -1, &b);
    snprintf(out, cap, STR_FMT, STR_ARG(buf_str(&b)));
    buf_free(&b);
}
