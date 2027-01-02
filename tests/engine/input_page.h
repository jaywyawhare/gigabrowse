#include "engine.h"
#pragma clang diagnostic ignored "-Wunused-function"
#include "../test.h"
#include <math.h>

typedef struct Host {
    Buf clip, opened, status, tip, saved, outside;
    int cursor, menus;
    u32 pads;
    PadState pad[PADS];
    int rumbles;
    f32 strong, weak;
    u32 rumble_ms;
    int locks;
    bool locked;
    ContextInfo menu;
    Element* chooser;
    Page* self;
} Host;

/**
 * Do nothing; stands in when src/web is not linked.
 * @param w (Web*)
 * @return (void)
 */
__attribute__((weak)) void web_run_observers(Web* w) { UNUSED(w); }

#ifndef HOST_SPELL
#define HOST_SPELL NULL
#endif

static Browser* B;
static Page* P;
static Host H;
static MouseInfo M;

/**
 * Read or write the test clipboard (PageHost.clipboard).
 * @param ud (void*)
 * @param write (bool)
 * @param t (Buf*)
 * @return (bool)
 */
static bool h_clip(void* ud, bool write, Buf* t) {
    UNUSED(ud);
    if (write) {
        H.clip.n = 0;
        buf_puts(&H.clip, buf_str(t));
    } else
        buf_puts(t, buf_str(&H.clip));
    return true;
}

/**
 * Log a request for a new window and refuse it (PageHost.open).
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param fg (bool)
 * @return (Page*)
 */
static Page* h_open(void* ud, Str url, Str target, bool fg) {
    UNUSED(ud);
    buf_printf(&H.opened, "%.*s %.*s %d;", STR_ARG(url), STR_ARG(target), fg);
    return NULL;
}

/**
 * Keep the status text (PageHost.status).
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_status(void* ud, Str s) {
    UNUSED(ud);
    H.status.n = 0;
    buf_puts(&H.status, s);
}

/**
 * Keep the title of what the mouse is on (PageHost.tip).
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_tip(void* ud, Str s) {
    UNUSED(ud);
    H.tip.n = 0;
    buf_puts(&H.tip, s);
}

/**
 * Log an address for another program (PageHost.outside).
 * @param ud (void*)
 * @param by (Str)
 * @param url (Str)
 * @return (void)
 */
static void h_outside(void* ud, Str by, Str url) {
    UNUSED(ud);
    buf_printf(&H.outside, "%.*s %.*s;", STR_ARG(by), STR_ARG(url));
}

/**
 * Keep the cursor shape (PageHost.cursor).
 * @param ud (void*)
 * @param c (int)
 * @return (void)
 */
static void h_cursor(void* ud, int c) {
    UNUSED(ud);
    H.cursor = c;
}

/**
 * Keep the input that asks for files (PageHost.choose_file).
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void h_file(void* ud, Element* e) {
    UNUSED(ud);
    H.chooser = e;
}

/**
 * Log a download (PageHost.download).
 * @param ud (void*)
 * @param url (Str)
 * @param name (Str)
 * @return (void)
 */
static void h_save(void* ud, Str url, Str name) {
    UNUSED(ud);
    buf_printf(&H.saved, "%.*s %.*s;", STR_ARG(url), STR_ARG(name));
}

/**
 * Count a context menu and keep what it is about (PageHost.context_menu).
 * @param ud (void*)
 * @param ci (const ContextInfo*)
 * @return (void)
 */
static void h_menu(void* ud, const ContextInfo* ci) {
    UNUSED(ud);
    H.menus++;
    H.menu = *ci;
}

/**
 * Tell what the game controllers do (PageHost.pads).
 * @param ud (void*)
 * @param out (PadState*)
 * @return (u32)
 */
static u32 h_pads(void* ud, PadState* out) {
    UNUSED(ud);
    memcpy(out, H.pad, sizeof H.pad);
    return H.pads;
}

/**
 * Note what a controller is told to do (PageHost.rumble).
 * @param ud (void*)
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
static void h_rumble(void* ud, int pad, f32 strong, f32 weak, u32 ms) {
    UNUSED(ud);
    UNUSED(pad);
    H.rumbles++;
    H.strong    = strong;
    H.weak      = weak;
    H.rumble_ms = ms;
}

/**
 * Give the pointer to the page or take it back (PageHost.pointer_lock).
 * @param ud (void*)
 * @param on (bool)
 * @return (bool)
 */
static bool h_lock(void* ud, bool on) {
    UNUSED(ud);
    if (on && H.locks < 0)
        return false;
    H.locks += on;
    H.locked = on;
    return true;
}

/**
 * Print console warnings and errors (PageHost.console).
 * @param ud (void*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
static void h_console(void* ud, int level, Str text, Str file, int line) {
    UNUSED(ud);
    if (level >= 2)
        fprintf(stderr, "console %d: %.*s (%.*s:%d)\n", level, STR_ARG(text), STR_ARG(file), line);
}

/**
 * Evaluate a script in the page and return its result as text; valid until the next call.
 * @param src (const char*)
 * @return (Str)
 */
static Str js(const char* src) {
    static Buf b;
    b.n = 0;
    page_eval(P, str_c(src), &b);
    return buf_str(&b);
}

/**
 * Run the page for up to 300 ms.
 * @return (void)
 */
static void settle(void) { page_run(P, 300); }

/**
 * Replace the page by html at an address, with the script helpers $, on and log, focused, with an
 * empty log.
 * @param html (const char*)
 * @param url (Str)
 * @return (void)
 */
static void load_at(const char* html, Str url) {
    if (P)
        page_free(P);
    buf_free(&H.clip);
    buf_free(&H.opened);
    buf_free(&H.status);
    buf_free(&H.tip);
    buf_free(&H.outside);
    buf_free(&H.saved);
    memset(&H, 0, sizeof H);
    memset(&M, 0, sizeof M);
    M.x = M.y = -1;
    P         = page_new(B,
                         &(PageHost){.ud           = &H,
                                     .clipboard    = h_clip,
                                     .open         = h_open,
                                     .status       = h_status,
                                     .tip          = h_tip,
                                     .outside      = h_outside,
                                     .cursor       = h_cursor,
                                     .choose_file  = h_file,
                                     .download     = h_save,
                                     .context_menu = h_menu,
                                     .pointer_lock = h_lock,
                                     .pads         = h_pads,
                                     .rumble       = h_rumble,
                                     .spell        = HOST_SPELL,
                                     .console      = h_console},
                         800, 600, 1);
    Buf b     = {0};
    buf_puts(
        &b,
        S("<!DOCTYPE html><style>body { margin: 0; font: 16px/20px Helvetica }</style><script>var "
          "L = []; function log(...a) { L.push(a.join(' ')); }"
          "function $(i) { return document.getElementById(i); }"
          "function on(el, types, fn) { for (const t of types.split(' ')) el.addEventListener(t, "
          "fn || (e => log(t + '@' + (e.target.id || e.target.nodeName)))); }</script>"));
    buf_puts(&b, str_c(html));
    page_load_html(P, buf_str(&b), url);
    buf_free(&b);
    page_focus(P, true);
    page_run(P, 2000);
    js("L.length = 0");
}

/**
 * Replace the page as load_at does, at an address without a fragment.
 * @param html (const char*)
 * @return (void)
 */
static void load(const char* html) { load_at(html, S("http://example.test/dir/")); }

/**
 * Return the element with an id; aborts when it is missing.
 * @param id (const char*)
 * @return (Element*)
 */
static Element* el(const char* id) {
    Element* e = doc_by_id(page_document(P), atom(str_c(id)));
    if (!e) {
        fprintf(stderr, "no #%s\n", id);
        abort();
    }
    return e;
}

/**
 * Return the border box of an element in view coordinates after layout, empty without a box.
 * @param id (const char*)
 * @return (Rect)
 */
static Rect rect(const char* id) {
    page_update_rendering(P);
    Box* b = box_of(&el(id)->n);
    if (!b) {
        fprintf(stderr, "#%s has no box\n", id);
        return (Rect){0};
    }
    f32 sx, sy;
    page_scroll_pos(P, &sx, &sy);
    Rect r = box_page_rect(b, true);
    r.x -= sx;
    r.y -= sy;
    return r;
}

/**
 * scrollTop, without the getter; NULL: the page's.
 * @param id (const char*)
 * @return (int)
 */
static int top_of_scroll(const char* id) {
    f32 x, y;
    if (id) {
        Box* b = box_of(&el(id)->n);
        return b ? (int)b->scroll_y : -1;
    }
    page_scroll_pos(P, &x, &y);
    return (int)y;
}

/**
 * Return the computed text color of an element as 0xRRGGBB, 0 without a box.
 * @param id (const char*)
 * @return (u32)
 */
static u32 color(const char* id) {
    page_update_rendering(P);
    Box* b = box_of(&el(id)->n);
    if (!b)
        return 0;
    Color c = b->cs->color;
    return (u32)lroundf(c.r * 255) << 16 | (u32)lroundf(c.g * 255) << 8 | (u32)lroundf(c.b * 255);
}

/**
 * Move the mouse to a point of the view.
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void at(f32 x, f32 y) {
    M.x = M.screen_x = M.page_x = x;
    M.y = M.screen_y = M.page_y = y;
    page_mouse_move(P, &M);
}

/**
 * Move the mouse to the middle of an element.
 * @param id (const char*)
 * @return (void)
 */
static void over(const char* id) {
    Rect r = rect(id);
    at(r.x + r.w / 2, r.y + r.h / 2);
}

/**
 * Press a mouse button (0 left, 1 middle, 2 right) with a click count.
 * @param button (int)
 * @param count (int)
 * @return (void)
 */
static void press(int button, int count) {
    M.button = button;
    M.buttons |= button == 1 ? 4 : button == 2 ? 2 : 1;
    M.detail = count;
    page_mouse_button(P, &M, true);
}

/**
 * Release a mouse button with a click count.
 * @param button (int)
 * @param count (int)
 * @return (void)
 */
static void lift(int button, int count) {
    M.button = button;
    M.buttons &= ~(button == 1 ? 4 : button == 2 ? 2 : 1);
    M.detail = count;
    page_mouse_button(P, &M, false);
}

/**
 * Click n times in place, as one double or triple click.
 * @param n (int)
 * @return (void)
 */
static void click_n(int n) {
    for (int i = 1; i <= n; i++) {
        press(0, i);
        lift(0, i);
    }
}

/**
 * Click once in the middle of an element.
 * @param id (const char*)
 * @return (void)
 */
static void click(const char* id) {
    over(id);
    click_n(1);
}

/**
 * Turn the wheel at the mouse position by CSS pixels.
 * @param dx (f32)
 * @param dy (f32)
 * @return (void)
 */
static void wheel(f32 dx, f32 dy) {
    M.wheel_x = dx;
    M.wheel_y = dy;
    page_wheel(P, &M);
    M.wheel_x = M.wheel_y = 0;
}

/**
 * Run an editing command by its AppKit selector name.
 * @param c (const char*)
 * @return (void)
 */
static void cmd(const char* c) { page_edit_command(P, c); }

static KeyInfo K;

/**
 * A key as the shell sends it: down, what it types or commands, up.
 * @param name (const char*)
 * @param code (const char*)
 * @param keycode (int)
 * @param text (const char*)
 * @param command (const char*)
 * @return (void)
 */
static void key(const char* name, const char* code, int keycode, const char* text,
                const char* command) {
    KeyInfo k = K;
    k.key     = str_c(name);
    k.code    = str_c(code);
    k.keycode = keycode;
    page_key(P, &k, true);
    if (text)
        page_insert_text(P, str_c(text), false);
    if (command)
        page_edit_command(P, command);
    page_key(P, &k, false);
}

/**
 * Press and release a key for each character of an ASCII string.
 * @param s (const char*)
 * @return (void)
 */
static void type(const char* s) {
    for (; *s; s++) {
        char t[2] = {*s, 0}, c[8];
        int u     = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
        snprintf(c, sizeof c, "Key%c", u);
        key(t, c, u, t, NULL);
    }
}

/**
 * Press Tab, or Shift+Tab.
 * @param back (bool)
 * @return (void)
 */
static void tab(bool back) {
    K.shift = back;
    key("Tab", "Tab", 9, NULL, back ? "insertBacktab" : "insertTab");
    K.shift = false;
}

/**
 * Press Return.
 * @return (void)
 */
static void enter(void) { key("Enter", "Enter", 13, NULL, "insertNewline"); }

/**
 * Press the space bar.
 * @return (void)
 */
static void space(void) { key(" ", "Space", 32, " ", NULL); }

/**
 * Return the value of a form control.
 * @param id (const char*)
 * @return (Str)
 */
static Str val(const char* id) { return control_value(el(id)); }

/**
 * Return the id of the focused element, else its tag, or "-" when nothing has the focus.
 * @return (Str)
 */
static Str focused(void) {
    Element* e = page_focused(P);
    return e ? e->id ? atom_str(e->id) : atom_str(e->tag) : S("-");
}

/**
 * Return a control's selection as "start-end", with "<" when backward; valid until next call.
 * @param id (const char*)
 * @return (Str)
 */
static Str sel(const char* id) {
    static char b[64];
    u32 s, e;
    int d;
    control_range(el(id), &s, &e, &d);
    snprintf(b, sizeof b, "%u-%u%s", s, e, d == 2 ? "<" : "");
    return str_c(b);
}

#define LOGGED(want)                                                                               \
    do {                                                                                           \
        Str got_ = js("var r = L.join(' '); L.length = 0; r");                                     \
        CHECK_STR(got_, S(want));                                                                  \
    } while (0)
#define VAL(id, want) CHECK_STR(val(id), S(want))
#define JS(src, want) CHECK_STR(js(src), S(want))

/**
 * Create the browser that the pages of this test share.
 * @return (void)
 */
static void setup(void) { B = browser_new(&(BrowserConfig){.insecure_test_mode = true}); }

/**
 * Free the page, the browser and what the host callbacks kept.
 * @return (void)
 */
static void teardown(void) {
    if (P)
        page_free(P);
    P = NULL;
    browser_free(B);
    buf_free(&H.clip);
    buf_free(&H.opened);
    buf_free(&H.status);
    buf_free(&H.tip);
    buf_free(&H.outside);
    buf_free(&H.saved);
}
