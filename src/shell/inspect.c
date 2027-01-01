#include "inspect.h"
#include <stdarg.h>
#include <stdlib.h>

#define EACH_PANEL(x)                                                                              \
    for (int i_ = 0; i_ < INSPECT__N; i_++)                                                        \
        for (const InspectPanel* x = inspect_panel(i_); x; x = NULL)

static VEC(Inspect*) open_ones, closed;

/**
 * Find the tools that a window has in it: those of the tab it shows, unless they are in a window of
 * their own, or those that it was opened for.
 * @param w (const Win*)
 * @return (Inspect*) or NULL
 */
Inspect* inspect_of(const Win* w) {
    const Tab* t = open_ones.n && w->tabs.n ? win_base((Win*)w) : NULL;
    for (size_t i = 0; t && i < open_ones.n; i++)
        if ((open_ones.p[i]->host ? open_ones.p[i]->host : open_ones.p[i]->tab) == t->id)
            return open_ones.p[i];
    return NULL;
}

/**
 * Find the tools that are about the tab a window shows, wherever they are.
 * @param w (const Win*)
 * @return (Inspect*) or NULL
 */
static Inspect* about(const Win* w) {
    const Tab* t = open_ones.n && w->tabs.n ? win_base((Win*)w) : NULL;
    for (size_t i = 0; t && i < open_ones.n; i++)
        if (open_ones.p[i]->tab == t->id)
            return open_ones.p[i];
    return NULL;
}

/**
 * Return the window of the page that tools are about.
 * @param v (const Inspect*)
 * @return (Win*) or NULL
 */
Win* inspect_page_win(const Inspect* v) {
    const Tab* t = dev_tab(v->tab);
    return t ? t->win : NULL;
}

/**
 * Return the window that tools are in.
 * @param v (const Inspect*)
 * @return (Win*) or NULL
 */
static Win* win_of(const Inspect* v) {
    const Tab* t = v->host ? tab_with_id(v->host) : NULL;
    return v->host ? (t ? t->win : NULL) : inspect_page_win(v);
}

/**
 * Return an own copy of a string member, NULL when there is none.
 * @param o (const Json*)
 * @param key (const char*)
 * @return (char*)
 */
char* inspect_copy(const Json* o, const char* key) {
    Str s = json_text(o, key);
    return s.n ? str_dupz(s) : NULL;
}

/**
 * Return a number as a place in a file: a renderer may say anything.
 * @param o (const Json*)
 * @param key (const char*)
 * @param dflt (int) when there is none
 * @return (int) -1 to 2^30
 */
int inspect_int(const Json* o, const char* key, int dflt) {
    const f64 v = json_num(o, key, dflt);
    return v >= -1 ? (int)MIN(v, 1 << 30) : dflt;
}

/**
 * Send a message and wait a moment for its result; v->late names a call that has none yet.
 * @param v (Inspect*)
 * @param method (const char*)
 * @param params (const char*) as dev_put has it
 * @return (const Json*) valid until the next message; NULL when it failed or is late
 */
const Json* inspect_ask(Inspect* v, const char* method, const char* params, ...) {
    v->late = 0;
    if (app.in_page && !dev_debug_stopped())
        return NULL;
    const int outer = v->waits, id = ++v->serial;
    Buf b = {0};
    va_list ap;
    dev_put(&b, "{'id':%d,'method':%z,'params':", id, method);
    va_start(ap, params);
    dev_vput(&b, params, ap);
    va_end(ap);
    buf_putc(&b, '}');
    v->waits  = id;
    v->failed = true;
    dev_message(v->client, buf_str(&b));
    const bool failed = v->failed;
    v->failed         = true;
    v->late           = v->waits == id ? id : 0;
    v->waits          = outer;
    buf_free(&b);
    arena_free(&v->reply);
    v->reply = (Arena){0};
    return failed ? NULL : json_parse_most(&v->reply, buf_str(&v->got), 2000000);
}

/**
 * Handle a message of the protocol: an answer, waited for or late, or an event.
 * @param ud (void*) Inspect
 * @param json (Str)
 * @return (void)
 */
static void on_message(void* ud, Str json) {
    Inspect* v    = ud;
    Arena a       = {0};
    const Json* m = json_parse_most(&a, json, 2000000);
    Str method    = json_text(m, "method");
    const Json* p = json_get(m, "params");
    if (!method.n) {
        const Json* r = json_get(m, "result");
        const int id  = (int)json_num(m, "id", 0);
        if (id && id == v->waits) {
            v->waits = 0;
            if (r) {
                v->failed = false;
                v->got.n  = 0;
                buf_puts(&v->got, r->raw);
            }
        } else if (id)
            inspect_late(v, id, r);
    } else if (str_eq(method, S("Page.frameNavigated")) &&
               !json_get(json_get(p, "frame"), "parentId"))
        EACH_PANEL(x) {
            if (x->anew)
                x->anew(v);
        }
    else if (str_eq(method, S("Overlay.inspectNodeRequested")))
        v->picked = (int)json_num(p, "backendNodeId", 0);
    else
        EACH_PANEL(x)
    if (x->event)
        x->event(v, method, p);
    arena_free(&a);
    Win* w = v->stale ? win_of(v) : NULL;
    if (w)
        win_dirty(w, DIRTY(L_INSPECT));
}

/**
 * Ask for what the open pane shows and is not known yet: the document, styles, a body, a text.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_look(Inspect* v) {
    if (app.in_page && !v->frames.n)
        return;
    if (v->picked) {
        const int node = v->picked;
        v->picked      = 0;
        v->field       = IF_NONE;
        inspect_pane(v, INSPECT_ELEMENTS);
        inspect_reveal(v, node);
    }
    if (v->arrived && v->frames.n)
        inspect_arrived(v);
    if (!app.in_page && inspect_panel(v->pane)->look)
        inspect_panel(v->pane)->look(v);
}

/**
 * Show a panel.
 * @param v (Inspect*)
 * @param pane (int)
 * @return (void)
 */
void inspect_pane(Inspect* v, int pane) {
    const InspectPanel* p = inspect_panel(pane);
    if (v->pane != pane) {
        v->left.scroll = v->right.scroll = 0;
        v->left.sel = v->right.sel = -1;
        v->left.ended              = pane == INSPECT_CONSOLE;
        v->field                   = p->line ? IF_LINE : IF_NONE;
        v->side                    = 0;
        field_set(&v->filter, S(""), false);
        set_z(&v->editing, S(""));
    }
    v->pane  = pane;
    v->stale = true;
    if (p->shown)
        p->shown(v);
}

/**
 * Free the tools of a tab, which are closed.
 * @param v (Inspect*)
 * @return (void)
 */
static void tools_free(Inspect* v) {
    ipick_close(v);
    EACH_PANEL(x)
    if (x->end)
        x->end(v);
    vec_free(&v->left.rows);
    vec_free(&v->right.rows);
    field_free(&v->filter);
    field_free(&v->line);
    field_free(&v->edit);
    buf_free(&v->got);
    arena_free(&v->rows);
    arena_free(&v->reply);
    free(v->editing);
    free(v);
}

/**
 * Free the tools that have been closed.
 * @return (void)
 */
void inspect_bury(void) {
    while (closed.n)
        tools_free(vec_pop(&closed));
    vec_free(&closed);
}

/**
 * Close the tools of a tab. It may be one of their own questions that a script stands still for.
 * @param v (Inspect*)
 * @return (void)
 */
static void close_tools(Inspect* v) {
    Tab* t         = dev_tab(v->tab);
    Win* const own = v->host ? win_of(v) : NULL;
    for (size_t i = 0; i < open_ones.n; i++)
        if (open_ones.p[i] == v) {
            vec_remove(&open_ones, i);
            break;
        }
    vec_push(&closed, v);
    dev_client_free(v->client);
    if (!open_ones.n)
        vec_free(&open_ones);
    if (t && t->win) {
        if (t->win->focus == FOCUS_INSPECT)
            t->win->focus = FOCUS_PAGE;
        win_dirty(t->win, DIRTY_UI | DIRTY_PAGES);
    }
    if (own && !own->closing)
        plat_window_close(own);
}

/**
 * Put the tools into a window of their own, or back to the page.
 * @param w (Win*) that they are in
 * @param v (Inspect*)
 * @param out (bool)
 * @return (void)
 */
void inspect_move_out(Win* w, Inspect* v, bool out) {
    Win* const page = inspect_page_win(v);
    if (app.in_page || !page || out == (v->host != 0))
        return;
    v->stale = true;
    if (out) {
        const Rect small = {0, 0, 900, 620};
        Win* own         = win_make(&small, true);
        win_open(own, S("about:blank"), true, -1);
        const Tab* t = win_tab(own);
        v->host      = t ? t->id : 0;
        w            = own;
    } else {
        v->host = 0;
        plat_window_close(w);
        w = page;
        plat_window_raise(page);
    }
    win_focus(w, FOCUS_INSPECT);
    chrome_layout(page);
    win_dirty(page, DIRTY_UI | DIRTY_PAGES);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}

/**
 * A tab goes, or its page does: its tools close.
 * @param tab (int)
 * @return (void)
 */
void inspect_gone(int tab) {
    for (size_t i = open_ones.n; i-- > 0;) {
        Inspect* v = open_ones.p[i];
        if (v->tab != tab && v->host != tab)
            continue;
        if (v->host == tab)
            v->host = 0;
        close_tools(v);
    }
}

/**
 * Close the tools that a window shows.
 * @param w (Win*)
 * @return (void)
 */
void inspect_close(Win* w) {
    Inspect* v = inspect_of(w) ? inspect_of(w) : about(w);
    if (!v)
        return;
    const bool own = v->host != 0;
    close_tools(v);
    if (own)
        return;
    win_focus(w, FOCUS_CHROME);
    win_focus(w, FOCUS_PAGE);
}

/**
 * Open the tools on the tab that a window shows, or close them.
 * @param w (Win*)
 * @param pane (int) InspectPane; -1: as they are, and close them if they are open
 * @return (void)
 */
void inspect_open(Win* w, int pane) {
    Inspect* v = inspect_of(w) ? inspect_of(w) : about(w);
    if (v && v->host && pane >= 0 && win_of(v))
        plat_window_raise(win_of(v));
    if (v && (pane < 0 || (pane == v->pane && w->focus == FOCUS_INSPECT))) {
        inspect_close(w);
        return;
    }
    if (!v) {
        Tab* t = win_base(w);
        if (app.in_page || !t || !t->page || w->peek || !dev_can(t))
            return;
        v  = xcalloc(1, sizeof *v);
        *v = (Inspect){.tab = t->id, .share = .42f, .share_w = .44f, .pane = -1, .wants = true};
        v->client   = dev_client(on_message, v, DEV_TARGET, t->id, true);
        v->left.sel = v->right.sel = -1;
        vec_push(&open_ones, v);
        static const char* const on[] = {"Page.enable", "Runtime.enable", "Log.enable",
                                         "Network.enable", "DOM.enable"};
        for (size_t i = 0; i < ARRAY_LEN(on); i++)
            inspect_ask(v, on[i], "{}");
        inspect_pane(v, MAX(pane, 0));
    } else
        inspect_pane(v, pane);
    if (inspect_of(w) == v)
        win_focus(w, FOCUS_INSPECT);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}
