#ifndef SHELL_LINUX_WAYLAND_H
#define SHELL_LINUX_WAYLAND_H
#include "linux_app.h"
#include "linux_wire.h"

typedef enum {
    WL_NONE,
    WL_DISPLAY,
    WL_REGISTRY,
    WL_SYNC,
    WL_OTHER,
    WL_SEAT,
    WL_POINTER,
    WL_KEYBOARD,
    WL_TOUCH,
    WL_OUTPUT,
    WL_SURFACE,
    WL_FRAME,
    WL_BUFFER,
    WL_CURSOR_BUFFER,
    WL_WM_BASE,
    WL_XDG_SURFACE,
    WL_TOPLEVEL,
    WL_DECORATION,
    WL_SCALE,
    WL_PINCH,
    WL_SWIPE,
    WL_ACTIVATION_TOKEN,
    WL_EXPORTED,
    WL_LOCKED,
    WL_RELATIVE,
    WL_DATA_DEVICE,
    WL_DATA_OFFER,
    WL_DATA_SOURCE,
    WL_PRIMARY_DEVICE,
    WL_PRIMARY_OFFER,
    WL_PRIMARY_SOURCE,
    WL_TEXT_INPUT
} WlKind;

typedef struct WlGlobals {
    u32 compositor, subcompositor, shm, seat, wm_base, decoration, scale, viewporter, data, primary,
        text_input, cursor_shape, gestures, bell, activation, exporter, layer_shell, constraints,
        relative;
    int compositor_v, seat_v, data_v, out_w, out_h;
} WlGlobals;

typedef struct Shared {
    u32 buffer;
    void* p;
    size_t n;
} Shared;

typedef struct WlWin {
    u32 surface, xdg, toplevel, decoration, scale, viewport, exported;
    int w, h;
    bool full, maximized, active, tiled, configured;
    int buffer_scale;
    int acked;
    f32 dpr;
    char handle[80];

    struct {
        u32 surface, sub;
        Shared mem, old;
    } shade[4];

    int shade_w, shade_h;
    bool shade_lit;
} WlWin;

#define WL_FORMAT_ARGB 0u
#define WL_FORMAT_XRGB 1u

extern WlGlobals g_wl;
extern u32 g_wl_serial;

bool wl_get_shared(int w, int h, u32 format, WlKind kind, void* on, Shared* out);
void wl_give_back(Shared* s);

void shadow_fit(PWin* p);
void shadow_drop(WlWin* q);

void wldata_start(void);
void wldata_event(WireMsg* m, WlKind kind);
void wldata_own(bool primary, Str text, bool secret);
bool wldata_own_picture(Str png, bool secret);
void wldata_disown(void);
bool wldata_read(bool primary, Buf* out);
bool wldata_lend(PWin* p, Str text, bool uris);
void wldata_caret(PWin* p, Rect r, bool reset);
void wldata_free(void);
PWin* wl_window(u32 surface);

bool pip_wl_owns(u32 object);
void pip_wl_event(WireMsg* m);
bool pip_wl_over(u32 surface);
void pip_wl_pointer(PipMouse what, f32 x, f32 y, bool down);
void pip_wl_touch(int phase, f32 x, f32 y);
#endif
