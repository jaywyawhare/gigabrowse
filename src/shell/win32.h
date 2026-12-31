#ifndef SHELL_WIN32_H
#define SHELL_WIN32_H
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define Point WinPoint
#define Rect WinRect
#define Folder WinFolder
#define NODE_ELEMENT WIN_NODE_ELEMENT
#define NODE_TEXT WIN_NODE_TEXT
#define NODE_COMMENT WIN_NODE_COMMENT
#define NODE_DOCUMENT WIN_NODE_DOCUMENT
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <imm.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#undef Point
#undef Rect
#undef Folder
#undef NODE_ELEMENT
#undef NODE_TEXT
#undef NODE_COMMENT
#undef NODE_DOCUMENT
#undef BS_SOLID
#undef TA_LEFT
#undef TA_RIGHT
#undef TA_CENTER
#undef min
#undef max
#undef near
#undef far
#include "layers.h"

typedef struct Gpu {
    IDXGISwapChain2* chain;
    HANDLE ready;
    bool free;
    RECT last;
    int w, h;
} Gpu;

typedef struct PWin {
    Win* w;
    HWND hwnd;
    Layers layers;
    Surface view;
    HDC dc;
    HBITMAP bitmap;
    Gpu gpu;
    f64 ticked, shown_at;

    struct {
        int button, n;
        DWORD at;
        POINT pt;
    } click;

    bool inside, outside;
    bool plain;
    bool marked;
    bool asked;
    bool alt;
    WCHAR lead;
    Point glide, glide_at;
    Point touch, touch_at;
    f32 apart;

    struct {
        bool on, moved;
        Point at;
    } pan;

    HCURSOR cursor;
    WINDOWPLACEMENT before;
    IDropTarget* drop;
} PWin;

extern struct W32Script {
    void (*step)(void);
    volatile bool resting;
    bool now;
    Mods m;
    const char* text;
} w32_script;

extern bool w32_running;
PWin* w32_front(void);
void w32_wait_begin(void);
void w32_wait_end(void);
void w32_round(void);
void w32_ring(void);
HWND w32_owner(void);
FARPROC w32_load(const WCHAR* dll, const char* name);
WCHAR* w32_wide(Str s);
void w32_utf8(const WCHAR* s, int n, Buf* out);
void w32_view_size(PWin* p, int w, int h);
void w32_show(PWin* p, const RECT* part);
void w32_show_free(PWin* p);
f64 w32_period(HWND hwnd);
Mods w32_mods(void);
bool w32_input(PWin* p, UINT msg, WPARAM wp, LPARAM lp, LRESULT* out);
void w32_ime_when(PWin* p);
bool w32_glide(PWin* p, f64 dt);
void w32_look(void);
void w32_look_window(HWND h);
bool w32_dark_controls(HWND h);
void w32_drop_on(PWin* p);
void w32_drop_off(PWin* p);
void w32_clip_secret(void);
void w32_quick_begin(void);
void w32_taskbar_begin(void);
bool w32_taskbar_message(UINT msg);
void w32_taskbar_round(void);
void w32_taskbar_end(void);
#define W32_UIA_ACT (WM_APP + 7)
LRESULT w32_uia(PWin* p, WPARAM wp, LPARAM lp);
void w32_uia_act(PWin* p, bool focus, LPARAM job);
void w32_uia_off(PWin* p);
void w32_script_run(void);

int w32_script_menu(HMENU menu);
void w32_script_dialog(HWND h);
#endif
