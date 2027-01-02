#ifndef SHELL_LINUX_APP_H
#define SHELL_LINUX_APP_H
#include "drive.h"
#include "keydown.h"
#include "layers.h"

#define FRAMES 3

typedef struct Frame {
    Surface s;
    Rect stale;
    bool busy;
    void* on;
} Frame;

typedef struct PWin {
    Win* w;
    Layers layers;
    Rect frame;
    f64 ticked;
    long id;
    Frame frames[FRAMES];
    bool held;
    Rect loose;
    Rect damage;
    int serial;
    bool ready;
    bool waits;
    bool paced;
    bool marked;
    f64 opened;
    void* on;
} PWin;

typedef enum { WS_MINIMIZE, WS_MAXIMIZE, WS_FULLSCREEN, WS_RAISE } WinState;

enum { BORDER_TOP = 1, BORDER_BOTTOM = 2, BORDER_LEFT = 4, BORDER_RIGHT = 8 };

typedef struct Screen {
    const char* name;
    bool (*start)(void);
    void (*stop)(void);
    int (*fd)(void);
    bool (*pump)(void);
    f64 (*due)(void);
    void (*open)(PWin* p, const Rect* frame);
    void (*close)(PWin* p);
    void (*title)(PWin* p, const char* title);
    void (*cursor)(PWin* p, int css);
    void (*drag)(PWin* p);
    void (*resize)(PWin* p, int edges);
    void (*state)(PWin* p, WinState s, bool on);
    Frame* (*frame)(PWin* p, int w, int h);
    void (*show)(PWin* p, Frame* f, Rect damage);
    void (*own)(bool primary, Str text, bool secret);
    bool (*own_picture)(Str png, bool secret);
    void (*disown)(void);
    bool (*read)(bool primary, Buf* out);
    void (*caret)(PWin* p, Rect r, bool reset);
    void (*beep)(void);
    void (*size)(PWin* p, f32 w, f32 h);
    int (*dark)(void);
    const char* (*parent)(PWin* p);
    bool (*grab)(const struct QuickKey* k);
    void (*share)(Str url, Str title);
    void (*visit)(const char* url);
    bool (*visitor)(const char* url, Buf* name);
    void (*downloads)(void);
    void (*landed)(const char* path);
    bool (*lend)(PWin* p, Str text, bool uris);
    bool (*hold)(PWin* p, bool on);
    u32 (*pads)(struct PadState* out);
    void (*rumble)(int pad, f32 strong, f32 weak, u32 ms);
} Screen;

int linux_pads_fd(void);
void linux_pads_pump(void);
struct AInputEvent;
bool android_pad_event(const struct AInputEvent* e);
u32 android_pads(PadState* out);
void android_rumble(int pad, f32 strong, f32 weak, u32 ms);

#define SECRET_MARK "x-kde-passwordManagerHint"

extern const Screen screen_wayland, screen_x11, screen_android;

typedef enum {
    IN_SCRIPT,
    IN_MOVE,
    IN_LEAVE,
    IN_BUTTON,
    IN_WHEEL,
    IN_PAN,
    IN_PAN_END,
    IN_PINCH,
    IN_PINCH_END,
    IN_HOLD,
    IN_HOLD_MOVE,
    IN_HOLD_END,
    IN_HOLD_OFF,
    IN_BACK,
    IN_KEY,
    IN_MODS,
    IN_COMMAND,
    IN_MARK,
    IN_COMMIT,
    IN_DRAG,
    IN_DRAG_END,
    IN_DROP,
    IN_CLOSE,
    IN_FOCUS,
    IN_SIZE,
    IN_OPEN,
    IN_QUICK
} InKind;

typedef enum { OPEN_LINK, OPEN_WINDOW, OPEN_PRIVATE } OpenHow;

enum { KEY_LEVEL3 = 0xfe03 };

typedef struct InEvent {
    InKind kind;
    long win;
    int code, clicks;
    bool down, repeat, script;
    bool level3;
    f32 x, y, dx, dy;
    Mods m;
    f64 t;
    char* text;
    char plain[16];
} InEvent;

void in_push(InEvent e);
Mods in_mods(void);
bool in_waiting(void);
int in_presses(void);
int in_stuck(void);
bool in_run(void);
bool in_gliding(const PWin* p);
void in_glide(PWin* p, f64 now);
void in_free(void);

extern const Screen* g_screen;
PWin* pwin_find(long id);
bool pwin_state(PWin* p, bool maximized, bool full, bool tiled);
size_t pwin_count(void);
void pwin_size(const PWin* p, int* w, int* h);
void app_round(void);
bool app_ending(void);
Rect typing_place(Win* w);
void app_damage(Win* w, Rect r);
void window_menu(Win* w, f32 x, f32 y);
void app_picture(Win* w, Surface* out, Rect of);
void app_script(void (*step)(void));
void app_rest(bool rest);
bool app_scripted(void);

int deco_edge(const PWin* p, f32 x, f32 y);
int deco_cursor(int edges);
void deco_paint(const PWin* p, Canvas* c);

typedef struct AskFile {
    bool save, multiple, dirs;
} AskFile;

void quick_listen(void);
bool ask_open(void);
bool ask_on(const Win* w);
void ask_wait(Win* w, bool (*done)(void));
int ask_menu(Win* w, f32 x, f32 y, const MenuItem* items, int n);
int ask_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out, bool* suppress);
void ask_paint(Win* w, Canvas* c);
void ask_mouse(Win* w, const InEvent* e);
void ask_wheel(f32 dy);
void ask_key(const KeyIn* k);
void ask_text(Str s);
void ask_cancel(void);
bool ask_types(bool* secret);
bool ask_script_button(const char* what, const char* text);
bool ask_script_menu(const char* title);

enum { AX_ITEM, AX_SEP, AX_BUTTON, AX_ENTRY, AX_CHECK, AX_STATIC, AX_MSG = 10 };

int ask_ax_root(void);
int ask_ax_count(void);
bool ask_ax_get(int i, int* kind, Buf* name, Rect* r, bool* on, bool* focus, bool* enabled);
void ask_ax_do(int i);
void ask_ax_focus(int i);
int ask_ax_focused(void);
void ask_ax_title(Buf* out);
bool ask_ax_text(int i, Buf* out);
void ask_ax_box(Rect* out);

bool desktop_program(Str scheme, Buf* name);

f64 pip_due(void);
void pip_tick(void);

void open_start(const char* dir);
void open_stop(void);
int open_fd(void);
void open_pump(void);

void ax_start(void* session);
void ax_news(void* message);
void ax_stop(void);
void ax_forget(const PWin* p);
void ax_follow(Win* w);
int ax_fd(void);
void ax_pump(void);
int playing_fd(void);
void playing_pump(void);

void secret_news(void* message);
void secret_replaced(void);
f64 secret_pump(void);

void desktop_proxy_start(void);
void portal_start(void);
void portal_stop(void);
void services_news(void* message);
void services_pump(void);
int services_fd(void);
void services_stop(void);
void* portal_bus(void);
u32 portal_send(void* message);
bool portal_wait(int ms);
int portal_fd(void);
void portal_pump(void);
int portal_dark(void);
bool portal_accent(Color* out);
int portal_choose(PWin* p, const AskFile* f, const char* name, Str accept, void (*each)(void*, Str),
                  void* ud);
bool portal_show_file(const char* path);
bool portal_quick_grab(const struct QuickKey* k);

void spell_linux_start(void);
bool xkb_start(void);
bool xkb_keymap(const char* text, size_t n);
void xkb_mods(u32 depressed, u32 latched, u32 locked, u32 group);
Mods xkb_held(void);
void xkb_type(int evdev, bool compose, Buf* text, char plain[16]);
bool xkb_repeats(int evdev);
bool xkb_level3(int evdev);
#endif
