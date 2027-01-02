#ifndef SHELL_LINUX_XLIB_H
#define SHELL_LINUX_XLIB_H
#include "base.h"
#include <stddef.h>

typedef struct XDisplay XDisplay;
typedef struct XVisual Visual;
typedef unsigned long XID, Atom_, Time;
typedef XID Window;

// clang-format off
enum {
    KeyDown = 2, KeyRelease, ButtonPress, ButtonRelease, MotionNotify, EnterNotify, LeaveNotify,
    FocusIn, FocusOut, Expose = 12, DestroyNotify = 17, ConfigureNotify = 22, PropertyNotify = 28,
    SelectionClear, SelectionRequest, SelectionNotify, ClientMessage = 33, MappingNotify, GenericEvent
};
enum {
    KeyPressMask = 1 << 0, KeyReleaseMask = 1 << 1, ButtonPressMask = 1 << 2,
    ButtonReleaseMask = 1 << 3, EnterWindowMask = 1 << 4, LeaveWindowMask = 1 << 5,
    PointerMotionMask = 1 << 6, ExposureMask = 1 << 15, StructureNotifyMask = 1 << 17,
    SubstructureNotifyMask = 1 << 19, SubstructureRedirectMask = 1 << 20, FocusChangeMask = 1 << 21,
    PropertyChangeMask = 1 << 22
};
enum { ShiftMask = 1, LockMask = 2, ControlMask = 4, Mod1Mask = 8, Mod4Mask = 64 };
enum { Button1Mask = 1 << 8 };
enum { GrabModeAsync = 1, GrabSuccess = 0 };
enum { CWBackPixel = 2, CWBorderPixel = 8, CWBitGravity = 16, CWEventMask = 2048, CWColormap = 8192 };
enum { XA_ATOM = 4, XA_CARDINAL = 6, XA_STRING = 31, XA_WM_CLASS = 67, XA_PRIMARY = 1 };
enum {
    XI_DeviceChanged = 1, XI_ButtonPress = 4, XI_ButtonRelease, XI_Motion, XI_Enter, XI_Leave,
    XI_TouchBegin = 18, XI_TouchUpdate, XI_TouchEnd, XIAllMasterDevices = 1,
    XIPointerEmulated = 1 << 16, XIValuatorClass = 2, XIScrollClass = 3
};
enum { XIMPreeditCallbacks = 2, XIMPreeditNothing = 8, XIMStatusNothing = 0x400 };

// clang-format on

#define X_HEAD                                                                                     \
    int type;                                                                                      \
    unsigned long serial;                                                                          \
    int send_event;                                                                                \
    XDisplay* display

typedef struct XPlaceEvent {
    X_HEAD;
    Window window, root, child;
    Time time;
    int x, y, x_root, y_root;
    unsigned state, code;
} XPlaceEvent;

typedef struct XFocusEvent {
    X_HEAD;
    Window window;
    int mode, detail;
} XFocusEvent;

typedef struct XExposeEvent {
    X_HEAD;
    Window window;
    int x, y, width, height, count;
} XExposeEvent;

typedef struct XConfigureEvent {
    X_HEAD;
    Window event, window;
    int x, y, width, height;
} XConfigureEvent;

typedef struct XPropertyEvent {
    X_HEAD;
    Window window;
    Atom_ atom;
    Time time;
    int state;
} XPropertyEvent;

typedef struct XSelectionClearEvent {
    X_HEAD;
    Window window;
    Atom_ selection;
    Time time;
} XSelectionClearEvent;

typedef struct XSelectionRequestEvent {
    X_HEAD;
    Window owner, requestor;
    Atom_ selection, target, property;
    Time time;
} XSelectionRequestEvent;

typedef struct XSelectionEvent {
    X_HEAD;
    Window requestor;
    Atom_ selection, target, property;
    Time time;
} XSelectionEvent;

typedef struct XClientMessageEvent {
    X_HEAD;
    Window window;
    Atom_ message_type;
    int format;

    union {
        char b[20];
        long l[5];
    } data;
} XClientMessageEvent;

typedef struct XGenericEventCookie {
    X_HEAD;
    int extension, evtype;
    unsigned cookie;
    void* data;
} XGenericEventCookie;

typedef union XEvent {
    int type;
    XPlaceEvent place;
    XFocusEvent focus;
    XExposeEvent expose;
    XConfigureEvent configure;
    XPropertyEvent property;
    XSelectionClearEvent clear;
    XSelectionRequestEvent request;
    XSelectionEvent selection;
    XClientMessageEvent client;
    XGenericEventCookie cookie;

    struct {
        X_HEAD;
        Window window;
    } any;

    long room[24];
} XEvent;

typedef struct XErrorEvent {
    int type;
    XDisplay* display;
    XID resource;
    unsigned long serial;
    unsigned char error, request, minor;
} XErrorEvent;

typedef struct XImage {
    int width, height, xoffset, format;
    char* data;
    int byte_order, bitmap_unit, bitmap_bit_order, bitmap_pad, depth, bytes_per_line,
        bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
    void* obdata;
    void* fn[6];
} XImage;

typedef struct XSetWindowAttributes {
    XID background_pixmap;
    unsigned long background_pixel;
    XID border_pixmap;
    unsigned long border_pixel;
    int bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    long event_mask, do_not_propagate_mask;
    int override_redirect;
    XID colormap, cursor;
} XSetWindowAttributes;

typedef struct XSizeHints {
    long flags;
    int x, y, width, height, min_width, min_height, max_width, max_height, width_inc, height_inc;

    struct {
        int x, y;
    } min_aspect, max_aspect;

    int base_width, base_height, win_gravity;
} XSizeHints;

typedef struct XVisualInfo {
    Visual* visual;
    unsigned long visualid;
    int screen, depth, class_;
    unsigned long red_mask, green_mask, blue_mask;
    int colormap_size, bits_per_rgb;
} XVisualInfo;

typedef struct XShmSegmentInfo {
    XID seg;
    int shmid;
    char* shmaddr;
    int read_only;
} XShmSegmentInfo;

typedef struct XIEventMask {
    int deviceid, mask_len;
    unsigned char* mask;
} XIEventMask;

typedef struct XIAnyClassInfo {
    int type, sourceid, number;
} XIAnyClassInfo;

typedef struct XIValuatorClassInfo {
    int type, sourceid, number;
    Atom_ label;
    f64 min, max, value;
    int resolution, mode;
} XIValuatorClassInfo;

typedef struct XIScrollClassInfo {
    int type, sourceid, number, scroll_type;
    f64 increment;
    int flags;
} XIScrollClassInfo;

typedef struct XIDeviceInfo {
    int deviceid;
    char* name;
    int use, attachment, enabled, num_classes;
    XIAnyClassInfo** classes;
} XIDeviceInfo;

typedef struct XIMods {
    int base, latched, locked, effective;
} XIMods;

typedef struct XIBits {
    int len;
    unsigned char* mask;
} XIBits;

typedef struct XIDeviceEvent {
    X_HEAD;
    int extension, evtype;
    Time time;
    int deviceid, sourceid, detail;
    Window root, event, child;
    f64 root_x, root_y, event_x, event_y;
    int flags;
    XIBits buttons;

    struct {
        XIBits which;
        f64* values;
    } valuators;

    XIMods mods, group;
} XIDeviceEvent;

typedef struct XIEnterEvent {
    X_HEAD;
    int extension, evtype;
    Time time;
    int deviceid, sourceid, detail;
    Window root, event, child;
    f64 root_x, root_y, event_x, event_y;
    int mode, focus, same_screen;
    XIBits buttons;
    XIMods mods, group;
} XIEnterEvent;

typedef struct XPoint {
    short x, y;
} XPoint;

typedef struct XIMStyles {
    unsigned short count;
    unsigned long* styles;
} XIMStyles;

typedef struct XIMCallback {
    void* client;
    void (*call)(void* ic, void* client, void* data);
} XIMCallback;

typedef struct XIMText {
    unsigned short length;
    unsigned long* feedback;
    int is_wide;

    union {
        char* bytes;
        wchar_t* wide;
    } s;
} XIMText;

typedef struct XIMDraw {
    int caret, first, length;
    XIMText* text;
} XIMDraw;

#define X11_FUNCTIONS(F)                                                                           \
    F(XDisplay*, XOpenDisplay, (const char*))                                                      \
    F(int, XCloseDisplay, (XDisplay*))                                                             \
    F(int, XConnectionNumber, (XDisplay*))                                                         \
    F(int, XPending, (XDisplay*))                                                                  \
    F(int, XNextEvent, (XDisplay*, XEvent*))                                                       \
    F(int, XCheckTypedWindowEvent, (XDisplay*, Window, int, XEvent*))                              \
    F(int, XFlush, (XDisplay*))                                                                    \
    F(int, XSync, (XDisplay*, int))                                                                \
    F(Atom_, XInternAtom, (XDisplay*, const char*, int))                                           \
    F(Window, XCreateWindow,                                                                       \
      (XDisplay*, Window, int, int, unsigned, unsigned, unsigned, int, unsigned, Visual*,          \
       unsigned long, XSetWindowAttributes*))                                                      \
    F(int, XDestroyWindow, (XDisplay*, Window))                                                    \
    F(int, XMapWindow, (XDisplay*, Window))                                                        \
    F(int, XRaiseWindow, (XDisplay*, Window))                                                      \
    F(int, XMoveResizeWindow, (XDisplay*, Window, int, int, unsigned, unsigned))                   \
    F(int, XResizeWindow, (XDisplay*, Window, unsigned, unsigned))                                 \
    F(int, XIconifyWindow, (XDisplay*, Window, int))                                               \
    F(int, XSetInputFocus, (XDisplay*, Window, int, Time))                                         \
    F(int, XSelectInput, (XDisplay*, Window, long))                                                \
    F(int, XChangeProperty,                                                                        \
      (XDisplay*, Window, Atom_, Atom_, int, int, const unsigned char*, int))                      \
    F(int, XDeleteProperty, (XDisplay*, Window, Atom_))                                            \
    F(int, XGetWindowProperty,                                                                     \
      (XDisplay*, Window, Atom_, long, long, int, Atom_, Atom_*, int*, unsigned long*,             \
       unsigned long*, unsigned char**))                                                           \
    F(int, XFree, (void*))                                                                         \
    F(int, XSendEvent, (XDisplay*, Window, int, long, XEvent*))                                    \
    F(int, XSetWMProtocols, (XDisplay*, Window, Atom_*, int))                                      \
    F(void, XSetWMNormalHints, (XDisplay*, Window, XSizeHints*))                                   \
    F(Window, XDefaultRootWindow, (XDisplay*))                                                     \
    F(int, XDefaultScreen, (XDisplay*))                                                            \
    F(int, XDisplayWidth, (XDisplay*, int))                                                        \
    F(int, XDisplayHeight, (XDisplay*, int))                                                       \
    F(int, XMatchVisualInfo, (XDisplay*, int, int, int, XVisualInfo*))                             \
    F(XID, XCreateColormap, (XDisplay*, Window, Visual*, int))                                     \
    F(void*, XCreateGC, (XDisplay*, XID, unsigned long, void*))                                    \
    F(int, XFreeGC, (XDisplay*, void*))                                                            \
    F(int, XPutImage, (XDisplay*, XID, void*, XImage*, int, int, int, int, unsigned, unsigned))    \
    F(int, XInitImage, (XImage*))                                                                  \
    F(XID, XCreateFontCursor, (XDisplay*, unsigned))                                               \
    F(XID, XCreateBitmapFromData, (XDisplay*, XID, const char*, unsigned, unsigned))               \
    F(XID, XCreatePixmapCursor, (XDisplay*, XID, XID, void*, void*, unsigned, unsigned))           \
    F(int, XDefineCursor, (XDisplay*, Window, XID))                                                \
    F(int, XBell, (XDisplay*, int))                                                                \
    F(int, XTranslateCoordinates, (XDisplay*, Window, Window, int, int, int*, int*, Window*))      \
    F(int, XQueryPointer,                                                                          \
      (XDisplay*, Window, Window*, Window*, int*, int*, int*, int*, unsigned*))                    \
    F(int, XGrabPointer,                                                                           \
      (XDisplay*, Window, int, unsigned, int, int, Window, unsigned long, Time))                   \
    F(int, XUngrabPointer, (XDisplay*, Time))                                                      \
    F(int, XWarpPointer, (XDisplay*, Window, Window, int, int, unsigned, unsigned, int, int))      \
    F(int, XQueryTree, (XDisplay*, Window, Window*, Window*, Window**, unsigned*))                 \
    F(int, XQueryExtension, (XDisplay*, const char*, int*, int*, int*))                            \
    F(int, XGetEventData, (XDisplay*, XGenericEventCookie*))                                       \
    F(void, XFreeEventData, (XDisplay*, XGenericEventCookie*))                                     \
    F(void*, XSetErrorHandler, (int (*)(XDisplay*, XErrorEvent*)))                                 \
    F(void*, XSetIOErrorHandler, (int (*)(XDisplay*)))                                             \
    F(int, XConvertSelection, (XDisplay*, Atom_, Atom_, Atom_, Window, Time))                      \
    F(int, XSetSelectionOwner, (XDisplay*, Atom_, Window, Time))                                   \
    F(Window, XGetSelectionOwner, (XDisplay*, Atom_))                                              \
    F(char*, XResourceManagerString, (XDisplay*))                                                  \
    F(int, XRefreshKeyboardMapping, (XEvent*))                                                     \
    F(unsigned char, XKeysymToKeycode, (XDisplay*, unsigned long))                                 \
    F(int, XGrabKey, (XDisplay*, int, unsigned, Window, int, int, int))                            \
    F(int, XUngrabKey, (XDisplay*, int, unsigned, Window))                                         \
    F(int, XkbSetDetectableAutoRepeat, (XDisplay*, int, int*))                                     \
    F(int, XLookupString, (XPlaceEvent*, char*, int, unsigned long*, void*))                       \
    F(int, Xutf8LookupString, (void*, XPlaceEvent*, char*, int, unsigned long*, int*))             \
    F(int, XFilterEvent, (XEvent*, Window))                                                        \
    F(char*, XSetLocaleModifiers, (const char*))                                                   \
    F(void*, XOpenIM, (XDisplay*, void*, char*, char*))                                            \
    F(int, XCloseIM, (void*))                                                                      \
    F(char*, XGetIMValues, (void*, ...))                                                           \
    F(void*, XCreateIC, (void*, ...))                                                              \
    F(char*, XSetICValues, (void*, ...))                                                           \
    F(void, XDestroyIC, (void*))                                                                   \
    F(void, XSetICFocus, (void*))                                                                  \
    F(void, XUnsetICFocus, (void*))                                                                \
    F(char*, Xutf8ResetIC, (void*))                                                                \
    F(void*, XVaCreateNestedList, (int, ...))

#define XEXT_FUNCTIONS(F)                                                                          \
    F(int, XShmQueryExtension, (XDisplay*))                                                        \
    F(int, XShmGetEventBase, (XDisplay*))                                                          \
    F(int, XShmAttach, (XDisplay*, XShmSegmentInfo*))                                              \
    F(int, XShmDetach, (XDisplay*, XShmSegmentInfo*))                                              \
    F(int, XShmPutImage,                                                                           \
      (XDisplay*, XID, void*, XImage*, int, int, int, int, unsigned, unsigned, int))

#define XI_FUNCTIONS(F)                                                                            \
    F(int, XIQueryVersion, (XDisplay*, int*, int*))                                                \
    F(int, XISelectEvents, (XDisplay*, Window, XIEventMask*, int))                                 \
    F(XIDeviceInfo*, XIQueryDevice, (XDisplay*, int, int*))                                        \
    F(void, XIFreeDeviceInfo, (XIDeviceInfo*))

#define XCURSOR_FUNCTIONS(F) F(XID, XcursorLibraryLoadCursor, (XDisplay*, const char*))

#define XFIXES_FUNCTIONS(F)                                                                        \
    F(void, XFixesHideCursor, (XDisplay*, Window))                                                 \
    F(void, XFixesShowCursor, (XDisplay*, Window))

#define X_MEMBER(result, name, parameters) result(*name) parameters;

typedef struct Xlib {
    X11_FUNCTIONS(X_MEMBER)
    XEXT_FUNCTIONS(X_MEMBER)
    XI_FUNCTIONS(X_MEMBER)
    XCURSOR_FUNCTIONS(X_MEMBER)
    XFIXES_FUNCTIONS(X_MEMBER)
    XDisplay* d;
    Window root;
    int screen;
    Window self;
    Time now;
    f32 dpr;
    bool has_dark;
    bool dark;
} Xlib;

extern Xlib g_x;

Atom_ x_atom(const char* name);
bool x_failed(void);
bool xquick_grab(const struct QuickKey* k);

bool xclip_event(const XEvent* e);
void xclip_own(bool primary, Str text, bool secret);
bool xclip_own_picture(Str png, bool secret);
void xclip_disown(void);
bool xclip_read(bool primary, Buf* out);
void xclip_accept_drags(Window w);
bool xclip_lend(PWin* p, Str text, bool uris);
bool x_property(Window w, Atom_ name, Atom_* type, Buf* out, bool remove);
void xclip_settings(void);
void xclip_free(void);

void xim_start(void);
void* xim_open(Window w, long id);
void xim_close(void* ic);
void xim_focus(void* ic, bool on);
void xim_caret(void* ic, Rect r, bool reset);
void xim_looked(const char* s, int n, Buf* out);
unsigned long xim_type(void* ic, XPlaceEvent* e, Buf* text, char plain[16]);
void xim_stop(void);

bool pip_x11_ours(Window id);
bool pip_x11_event(const XEvent* e);
void pip_x11_xi(Window id, int evtype, f64 x, f64 y, int detail);
#endif
