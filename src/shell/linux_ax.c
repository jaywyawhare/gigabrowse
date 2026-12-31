#include "access.h"
#include "linux_app.h"
#include "linux_bus.h"
#include "mirror.h"
#include <math.h>
#include <stdio.h>

#define ROOT "/org/a11y/atspi/accessible/root"
#define PREFIX "/org/a11y/atspi/accessible/"
#define IFACE "org.a11y.atspi."

enum {
    R_CHECK       = 7,
    R_COMBO       = 11,
    R_DIALOG      = 16,
    R_FRAME       = 23,
    R_IMAGE       = 27,
    R_LIST        = 31,
    R_LIST_ITEM   = 32,
    R_MENU        = 33,
    R_MENU_ITEM   = 35,
    R_TAB         = 37,
    R_TABS        = 38,
    R_PANEL       = 39,
    R_PROGRESS    = 42,
    R_BUTTON      = 43,
    R_RADIO       = 44,
    R_SEPARATOR   = 50,
    R_SLIDER      = 51,
    R_SPIN        = 52,
    R_TABLE       = 55,
    R_CELL        = 56,
    R_TOGGLE      = 62,
    R_TOOLBAR     = 63,
    R_UNKNOWN     = 67,
    R_APPLICATION = 75,
    R_ENTRY       = 79,
    R_HEADING     = 83,
    R_LINK        = 88,
    R_ROW         = 90,
    R_WEB         = 95,
    R_LANDMARK    = 110,
    R_STATIC      = 116
};

enum {
    S_ACTIVE      = 1,
    S_CHECKED     = 4,
    S_EDITABLE    = 7,
    S_ENABLED     = 8,
    S_FOCUSABLE   = 11,
    S_FOCUSED     = 12,
    S_MULTI_LINE  = 17,
    S_SELECTABLE  = 22,
    S_SELECTED    = 23,
    S_SENSITIVE   = 24,
    S_SHOWING     = 25,
    S_SINGLE_LINE = 26,
    S_VISIBLE     = 30,
    S_CHECKABLE   = 41
};

typedef struct Ref {
    PWin* p;
    HitId h;
    const WebAxItem* item;
    int ask;
} Ref;

typedef struct Refs {
    VEC(Ref) v;
} Refs;

static struct {
    DBusConnection* session;
    DBusConnection* c;
    int fd;
    u32 enabled, address, embedded;
    char parent[2][256];
    int id;
    WebAx web;
    const PWin* of;
    const Document* doc;
    f64 t;
    char focus[128];
} ax = {.fd = -1};

/**
 * Return the items of the page of a window, read again when it has changed.
 * @param p (PWin*)
 * @return (const WebAx*)
 */
static const WebAx* web_items(PWin* p) {
    static const WebAx none;
    Page* page        = win_tab(p->w) ? win_tab(p->w)->page : NULL;
    const Document* d = page ? page_document(page) : NULL;
    bool same         = d && ax.of == p && ax.doc == d;
    f64 age           = now_ms() - ax.t;
    if (!d || app.in_page)
        return same ? &ax.web : &none;
    if (same && ((ax.web.stamp == webax_stamp(page) && age < 5000) || age < 250))
        return &ax.web;
    webax_free(&ax.web);
    app.in_page++;
    webax_collect(page, &ax.web);
    app.in_page--;
    ax.of  = p;
    ax.doc = d;
    ax.t   = now_ms();
    return &ax.web;
}

/**
 * Write the path of an object.
 * @param r (Ref)
 * @param out (char[128])
 * @return (const char*) out
 */
static const char* path_of(Ref r, char out[128]) {
    if (!r.p)
        snprintf(out, 128, "%s", ROOT);
    else if (r.item)
        snprintf(out, 128, PREFIX "w%ld/p%llx_%d", r.p->id,
                 (unsigned long long)(uintptr_t)r.item->node, r.item->role);
    else if (r.ask > 1)
        snprintf(out, 128, PREFIX "w%ld/a%d", r.p->id, r.ask - 2);
    else if (r.ask)
        snprintf(out, 128, PREFIX "w%ld/a", r.p->id);
    else if (r.h.kind)
        snprintf(out, 128, PREFIX "w%ld/c%d_%u", r.p->id, r.h.kind, (u32)r.h.i);
    else
        snprintf(out, 128, PREFIX "w%ld", r.p->id);
    return out;
}

/**
 * Find the object of a path.
 * @param path (const char*)
 * @param out (Ref*)
 * @return (bool) false when it is gone
 */
static bool find_ref(const char* path, Ref* out) {
    long id;
    int n = 0, kind, role;
    u32 i;
    unsigned long long node;
    *out = (Ref){0};
    if (!strcmp(path, ROOT))
        return true;
    if (strncmp(path, PREFIX, sizeof PREFIX - 1) != 0)
        return false;
    path += sizeof PREFIX - 1;
    if (sscanf(path, "w%ld%n", &id, &n) != 1 || !(out->p = pwin_find(id)))
        return false;
    path += n;
    if (!*path)
        return true;
    if (!strcmp(path, "/a") && ask_on(out->p->w) && ask_ax_root()) {
        out->ask = 1;
        return true;
    }
    if (sscanf(path, "/a%d%n", &kind, &n) == 1 && !path[n] && ask_on(out->p->w) && kind >= 0 &&
        kind < ask_ax_count()) {
        out->ask = kind + 2;
        return true;
    }
    if (sscanf(path, "/c%d_%u", &kind, &i) == 2) {
        out->h = (HitId){(u8)kind, (int)i};
        return kind == H_PAGE || !rect_empty(ax_rect(out->p->w, out->h));
    }
    if (sscanf(path, "/p%llx_%d", &node, &role) != 2)
        return false;
    const WebAx* web = web_items(out->p);
    for (size_t k = 0; k < web->n && !out->item; k++)
        if ((uintptr_t)web->p[k].node == (uintptr_t)node && web->p[k].role == role)
            out->item = &web->p[k];
    out->h = (HitId){H_PAGE, 0};
    return out->item != NULL;
}

/**
 * List the objects below another.
 * @param r (Ref)
 * @param out (Refs*)
 * @return (void)
 */
static void list_children(Ref r, Refs* out) {
    if (!r.p) {
        EACH_APP(a) {
            for (size_t i = 0; i < a->wins.n; i++)
                if (a->wins.p[i]->plat)
                    vec_push(&out->v, ((Ref){.p = a->wins.p[i]->plat}));
        }
    } else if (r.ask == 1) {
        for (int i = 0; i < ask_ax_count(); i++)
            vec_push(&out->v, ((Ref){.p = r.p, .ask = i + 2}));
    } else if (r.ask) {
        return;
    } else if (r.h.kind == H_PAGE) {
        const WebAx* web = r.item ? &ax.web : web_items(r.p);
        int up = r.item ? (int)(r.item - web->p) : -1, end = r.item ? r.item->end : (int)web->n;
        for (int i = up + 1; i < end; i = web->p[i].end)
            vec_push(&out->v, ((Ref){.p = r.p, .h = r.h, .item = &web->p[i]}));
    } else {
        HitIds kids = {0};
        ax_kids(r.p->w, r.h, &kids);
        for (size_t i = 0; i < kids.n; i++)
            vec_push(&out->v, ((Ref){.p = r.p, .h = kids.p[i]}));
        vec_free(&kids);
        if (!r.h.kind && ask_on(r.p->w) && ask_ax_root())
            vec_push(&out->v, ((Ref){.p = r.p, .ask = 1}));
    }
}

/**
 * Return the object above another.
 * @param r (Ref) not the program
 * @return (Ref)
 */
static Ref parent_of(Ref r) {
    if (r.ask > 1)
        return (Ref){.p = r.p, .ask = 1};
    if (r.ask)
        return (Ref){.p = r.p};
    if (r.item)
        return (Ref){.p = r.p, .h = r.h, .item = r.item->up >= 0 ? &ax.web.p[r.item->up] : NULL};
    if (r.h.kind)
        return (Ref){.p = r.p, .h = ax_parent_of(r.p->w, r.h)};
    return (Ref){0};
}

#ifndef __ANDROID__
/**
 * Return the object with the keyboard in a window.
 * @param p (PWin*)
 * @return (Ref)
 */
static Ref focus_of(PWin* p) {
    const HitId h    = ax_focus(p->w);
    const WebAx* web = h.kind == H_PAGE ? web_items(p) : NULL;
    int at;
    if (ask_on(p->w) && ask_ax_root()) {
        at = ask_ax_focused();
        return at >= 0 ? (Ref){.p = p, .ask = at + 2} : (Ref){.p = p, .ask = 1};
    }
    for (size_t i = 0; web && i < web->n; i++)
        if (web->p[i].focused)
            return (Ref){.p = p, .h = h, .item = &web->p[i]};
    return (Ref){.p = p, .h = h};
}
#endif

/**
 * Return the role of an object.
 * @param r (Ref)
 * @return (u32)
 */
static u32 role_of(Ref r) {
    static const struct {
        const char* name;
        u8 role;
    } ours[] = {{"AXToolbar", R_TOOLBAR},
                {"AXTabGroup", R_TABS},
                {"AXList", R_LIST},
                {"AXRadioButton", R_RADIO},
                {"AXTextField", R_ENTRY},
                {"AXDisclosureTriangle", R_TOGGLE},
                {"AXWebArea", R_WEB},
                {"AXMenuItem", R_MENU_ITEM},
                {"AXStaticText", R_STATIC},
                {"AXCheckBox", R_CHECK},
                {"AXSplitter", R_SEPARATOR},
                {"AXGroup", R_PANEL},
                {"AXRadioGroup", R_PANEL},
                {"AXHeading", R_HEADING},
                {"AXLink", R_LINK},
                {"AXImage", R_IMAGE},
                {"AXPopUpButton", R_COMBO},
                {"AXComboBox", R_COMBO},
                {"AXSlider", R_SLIDER},
                {"AXIncrementor", R_SPIN},
                {"AXTextArea", R_ENTRY},
                {"AXTable", R_TABLE},
                {"AXRow", R_ROW},
                {"AXCell", R_CELL},
                {"AXOutline", R_LIST},
                {"AXMenu", R_LIST},
                {"AXMenuBar", R_LIST},
                {"AXProgressIndicator", R_PROGRESS},
                {"AXLevelIndicator", R_PROGRESS}};

    if (!r.p)
        return R_APPLICATION;
    if (r.ask) {
        int kind = 0, role = ask_ax_root() == 2 ? R_DIALOG : R_MENU;
        Buf name = {0};
        Rect box;
        bool on, focus, enabled;
        if (r.ask == 1)
            return role;
        if (ask_ax_get(r.ask - 2, &kind, &name, &box, &on, &focus, &enabled))
            role = kind == AX_SEP      ? R_SEPARATOR
                   : kind == AX_BUTTON ? R_BUTTON
                   : kind == AX_ENTRY  ? R_ENTRY
                   : kind == AX_CHECK  ? R_CHECK
                   : kind == AX_STATIC ? R_STATIC
                                       : R_MENU_ITEM;
        buf_free(&name);
        return role;
    }
    if (r.item && aria_is_landmark((AriaRole)r.item->aria))
        return R_LANDMARK;
    if (r.item && r.item->aria == ARIA_listitem)
        return R_LIST_ITEM;
    if (!r.h.kind)
        return R_FRAME;
    if (r.h.kind == H_TAB || (r.item && r.item->aria == ARIA_tab))
        return R_TAB;
    const char* name = r.item ? webax_role(r.item) : ax_role_of(r.p->w, r.h);
    for (size_t i = 0; i < ARRAY_LEN(ours); i++)
        if (!strcmp(name, ours[i].name))
            return ours[i].role;
    return R_BUTTON;
}

/**
 * Return the word for a role.
 * @param role (u32)
 * @return (const char*)
 */
static const char* role_word(u32 role) {
    static const char* const words[] = {[R_CHECK]       = "check box",
                                        [R_COMBO]       = "combo box",
                                        [R_DIALOG]      = "dialog",
                                        [R_FRAME]       = "frame",
                                        [R_IMAGE]       = "image",
                                        [R_LIST]        = "list",
                                        [R_MENU]        = "menu",
                                        [R_MENU_ITEM]   = "menu item",
                                        [R_TAB]         = "page tab",
                                        [R_TABS]        = "page tab list",
                                        [R_PANEL]       = "panel",
                                        [R_BUTTON]      = "push button",
                                        [R_RADIO]       = "radio button",
                                        [R_SEPARATOR]   = "separator",
                                        [R_SLIDER]      = "slider",
                                        [R_TOGGLE]      = "toggle button",
                                        [R_TOOLBAR]     = "tool bar",
                                        [R_APPLICATION] = "application",
                                        [R_ENTRY]       = "entry",
                                        [R_HEADING]     = "heading",
                                        [R_LINK]        = "link",
                                        [R_WEB]         = "document web",
                                        [R_STATIC]      = "static",
                                        [R_LIST_ITEM]   = "list item",
                                        [R_PROGRESS]    = "progress bar",
                                        [R_SPIN]        = "spin button",
                                        [R_TABLE]       = "table",
                                        [R_CELL]        = "table cell",
                                        [R_ROW]         = "table row",
                                        [R_LANDMARK]    = "landmark"};
    return role < ARRAY_LEN(words) && words[role] ? words[role] : "unknown";
}

/**
 * Write the name of an object.
 * @param r (Ref)
 * @param out (Buf*)
 * @return (void)
 */
static void name_of(Ref r, Buf* out) {
    const Tab* t = r.p ? win_tab(r.p->w) : NULL;
    if (!r.p)
        buf_puts(out, S(APP_NAME));
    else if (r.ask) {
        int kind;
        Rect box;
        bool on, focus, enabled;
        if (r.ask == 1)
            ask_ax_title(out);
        else
            ask_ax_get(r.ask - 2, &kind, out, &box, &on, &focus, &enabled);
    } else if (r.item)
        buf_puts(out, str_c(r.item->role == WAX_TEXT ? r.item->value : r.item->label));
    else if (!r.h.kind || r.h.kind == H_PAGE)
        buf_puts(out, str_c(t && t->title ? t->title : ""));
    else
        ax_name(r.p->w, r.h, out);
}

/**
 * Write the text that an object holds.
 * @param r (Ref)
 * @param out (Buf*)
 * @return (bool) false when it is none that has text
 */
static bool text_of(Ref r, Buf* out) {
    if (!r.p || (!r.h.kind && !r.ask))
        return false;
    if (r.ask)
        return r.ask > 1 && ask_ax_text(r.ask - 2, out);
    if (!r.item)
        return role_of(r) == R_ENTRY && ax_text(r.p->w, r.h, out);
    if (webax_has_value(r.item))
        buf_puts(out, str_c(r.item->value));
    else if (r.item->role <= WAX_LINK)
        name_of(r, out);
    else
        return false;
    return true;
}

/**
 * Add the states of an object of an open menu or dialog.
 * @param r (Ref)
 * @param s (u64)
 * @param role (u32)
 * @return (u64)
 */
static u64 ask_states(Ref r, u64 s, u32 role) {
    int kind = 0;
    Buf name = {0};
    Rect box;
    bool on = false, focus = false, enabled = true;
    if (r.ask > 1)
        ask_ax_get(r.ask - 2, &kind, &name, &box, &on, &focus, &enabled);
    else
        focus = ask_ax_focused() < 0;
    buf_free(&name);
    if (r.ask == 1 || kind == AX_ITEM || kind == AX_BUTTON || kind == AX_ENTRY || kind == AX_CHECK)
        s |= 1ull << S_FOCUSABLE;
    if (focus)
        s |= 1ull << S_FOCUSED;
    if (kind == AX_ITEM)
        s |= 1ull << S_SELECTABLE;
    if (kind == AX_ITEM && focus)
        s |= 1ull << S_SELECTED;
    if (!enabled)
        s &= ~(1ull << S_ENABLED | 1ull << S_SENSITIVE);
    if (role == R_ENTRY)
        s |= 1ull << S_EDITABLE | 1ull << S_SINGLE_LINE;
    if (role == R_CHECK || (kind == AX_ITEM && on))
        s |= 1ull << S_CHECKABLE;
    if (on)
        s |= 1ull << S_CHECKED;
    return s;
}

/**
 * Return what applies to an object now, a bit for each state.
 * @param r (Ref)
 * @return (u64)
 */
static u64 states_of(Ref r) {
    const u64 seen =
        1ull << S_SHOWING | 1ull << S_VISIBLE | 1ull << S_ENABLED | 1ull << S_SENSITIVE;
    if (!r.p)
        return seen;
    Win* w   = r.p->w;
    u64 s    = seen;
    u32 role = role_of(r);
    bool can = r.item ? webax_can_focus(r.item) : ax_can_focus(r.h);
    if (!r.h.kind && !r.ask)
        return seen | (w->key ? 1ull << S_ACTIVE : 0);
    if (r.ask)
        return ask_states(r, s, role);
    if (can || r.h.kind == H_PAGE)
        s |= 1ull << S_FOCUSABLE;
    if (r.item ? r.item->focused && w->focus == FOCUS_PAGE : ax_has_focus(w, r.h))
        s |= 1ull << S_FOCUSED;
    if (r.item ? r.item->disabled : !ax_enabled_at(w, r.h))
        s &= ~(1ull << S_ENABLED | 1ull << S_SENSITIVE);
    if (role == R_ENTRY)
        s |= 1ull << S_EDITABLE |
             1ull << (r.item && r.item->role == WAX_AREA ? S_MULTI_LINE : S_SINGLE_LINE);
    if (role == R_CHECK || role == R_RADIO)
        s |= 1ull << S_CHECKABLE;
    if (r.item ? r.item->on : ax_on(w, r.h) > 0)
        s |= 1ull << S_CHECKED;
    if (!r.item && role == R_TAB)
        s |= 1ull << S_SELECTABLE;
    if (!r.item && ax_selected(w, r.h))
        s |= 1ull << S_SELECTED;
    return s;
}

/**
 * Return where an object is.
 * @param r (Ref)
 * @param screen (bool) on the screen, else in the window
 * @return (Rect) in the units of the display server
 */
static Rect place_of(Ref r, bool screen) {
    if (!r.p)
        return (Rect){0};
    Win* w = r.p->w;
    f32 k  = g_screen == &screen_x11 ? w->dpr : 1;
    Rect q = r.item     ? webax_rect(w, r.item)
             : r.ask    ? (Rect){0}
             : r.h.kind ? mirror_rect(w, ax_rect(w, r.h))
                        : (Rect){0, 0, w->w, w->h};
    if (r.ask) {
        int kind = 0;
        Buf name = {0};
        bool on, focus, enabled;
        if (r.ask > 1)
            ask_ax_get(r.ask - 2, &kind, &name, &q, &on, &focus, &enabled);
        else
            ask_ax_box(&q);
        buf_free(&name);
        q = mirror_rect(w, q);
    }
    if (screen) {
        q.x += r.p->frame.x;
        q.y += r.p->frame.y;
    }
    return (Rect){q.x * k, q.y * k, q.w * k, q.h * k};
}

/**
 * Append a text, with what libdbus does not take replaced.
 * @param it (DBusIter*)
 * @param s (Str)
 * @return (void)
 */
static void put_str(DBusIter* it, Str s) {
    Buf b         = {0};
    const char *p = s.p, *end = s.p + s.n;
    while (p < end) {
        char u[4];
        u32 cp  = utf8_next(&p, end);
        bool ok = cp && cp < 0x110000 && !(cp >= 0xD800 && cp < 0xE000);
        buf_put(&b, u, (size_t)utf8_put(u, ok ? cp : 0xFFFD));
    }
    buf_putc(&b, 0);
    bus_put_text(it, b.p);
    buf_free(&b);
}

/**
 * Append a number.
 * @param it (DBusIter*)
 * @param type (int) 'i', 'u' or 'b'
 * @param v (int)
 * @return (void)
 */
static void put_int(DBusIter* it, int type, int v) {
    g_dbus.message_iter_append_basic(it, type, &v);
}

/**
 * Append an object as (so): who has it, and its path.
 * @param it (DBusIter*)
 * @param name (const char*) NULL for us
 * @param path (const char*)
 * @return (void)
 */
static void put_object(DBusIter* it, const char* name, const char* path) {
    DBusIter in;
    g_dbus.message_iter_open_container(it, T_STRUCT, NULL, &in);
    bus_put_text(&in, name ? name : g_dbus.bus_get_unique_name(ax.c));
    g_dbus.message_iter_append_basic(&in, 'o', &path);
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Append one of our objects.
 * @param it (DBusIter*)
 * @param r (Ref)
 * @return (void)
 */
static void put_ref(DBusIter* it, Ref r) {
    char path[128];
    put_object(it, NULL, path_of(r, path));
}

/**
 * Append the object above another; that of the program is the desktop.
 * @param it (DBusIter*)
 * @param r (Ref)
 * @return (void)
 */
static void put_parent(DBusIter* it, Ref r) {
    if (r.p)
        put_ref(it, parent_of(r));
    else if (ax.parent[1][0])
        put_object(it, ax.parent[0], ax.parent[1]);
    else
        put_object(it, "", "/org/a11y/atspi/null");
}

/**
 * Count the characters of a text.
 * @param s (Str)
 * @return (int)
 */
static int chars(Str s) {
    int n = 0;
    for (size_t i = 0; i < s.n; i++)
        n += ((u8)s.p[i] & 0xC0) != 0x80;
    return n;
}

/**
 * Return a part of a text by its characters.
 * @param s (Str)
 * @param from (int)
 * @param to (int) -1 for its end
 * @return (Str)
 */
static Str char_range(Str s, int from, int to) {
    size_t a = s.n, b = s.n;
    int n = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (((u8)s.p[i] & 0xC0) == 0x80)
            continue;
        if (n == from)
            a = i;
        if (n == to)
            b = i;
        n++;
    }
    return a < b ? str_sub(s, a, b) : S("");
}

/**
 * Return where the caret is in a text of ours.
 * @param r (Ref)
 * @param s (Str) its text
 * @return (int) characters
 */
static int caret_in(Ref r, Str s) {
    const TextField* f = !r.item && r.p ? win_field(r.p->w) : NULL;
    if (!f || !ax_has_focus(r.p->w, r.h))
        return r.item && r.item->focused ? chars(s) : 0;
    return chars(str_sub(s, 0, MIN((size_t)f->caret, s.n)));
}

/**
 * Return the actions of an object: the press, and what else a control can do.
 * @param r (Ref)
 * @param n (int)
 * @return (const char*) NULL after the last
 */
static const char* action_at(Ref r, int n) {
    if (!r.p || (!r.h.kind && !r.ask) ||
        (r.item ? !webax_can_focus(r.item) : !r.ask && (r.h.kind == H_PAGE || r.h.kind == H_GROUP)))
        return NULL;
    if (r.ask == 1)
        return NULL;
    if (r.ask > 1) {
        int kind = 0;
        Buf name = {0};
        Rect box;
        bool on, focus, enabled = true;
        ask_ax_get(r.ask - 2, &kind, &name, &box, &on, &focus, &enabled);
        buf_free(&name);
        if (!enabled || kind == AX_SEP || kind == AX_STATIC)
            return NULL;
    }
    if (n == 0)
        return r.item && r.item->role == WAX_LINK ? "jump" : "press";
    for (int k = 0; k < AX__N && !r.item; k++)
        if (ax_action(r.p->w, r.h, k) && !--n)
            return ax_action(r.p->w, r.h, k);
    return NULL;
}

/**
 * Do one of the actions of action_at.
 * @param r (Ref)
 * @param n (int)
 * @return (bool)
 */
static bool act(Ref r, int n) {
    if ((app.in_page && !r.ask) || !action_at(r, n))
        return false;
    if (r.item) {
        ax.t = 0;
        win_web_press(r.p->w, r.item->node, false);
        return true;
    }
    if (r.ask > 1) {
        ask_ax_do(r.ask - 2);
        return true;
    }
    if (n == 0) {
        win_press(r.p->w, r.h);
        return true;
    }
    for (int k = 0; k < AX__N; k++)
        if (ax_action(r.p->w, r.h, k) && !--n)
            return ax_act(r.p->w, r.h, k);
    return false;
}

/**
 * Give an object the keyboard.
 * @param r (Ref)
 * @return (bool)
 */
static bool grab(Ref r) {
    if ((app.in_page && !r.ask) || !r.p || !(states_of(r) >> S_FOCUSABLE & 1))
        return false;
    if (r.item) {
        ax.t = 0;
        win_web_press(r.p->w, r.item->node, true);
    } else if (r.ask > 1)
        ask_ax_focus(r.ask - 2);
    else if (ax_can_focus(r.h))
        access_enter(r.p->w, r.h);
    else
        return false;
    return true;
}

/**
 * Append the names of the interfaces of an object.
 * @param it (DBusIter*)
 * @param r (Ref)
 * @return (void)
 */
static void put_interfaces(DBusIter* it, Ref r) {
    DBusIter in;
    Buf text = {0};
    g_dbus.message_iter_open_container(it, T_ARRAY, "s", &in);
    bus_put_text(&in, IFACE "Accessible");
    bus_put_text(&in, r.p ? IFACE "Component" : IFACE "Application");
    if (action_at(r, 0))
        bus_put_text(&in, IFACE "Action");
    if (text_of(r, &text))
        bus_put_text(&in, IFACE "Text");
    if (role_of(r) == R_WEB)
        bus_put_text(&in, IFACE "Document");
    g_dbus.message_iter_close_container(it, &in);
    buf_free(&text);
}

/**
 * Append the attributes of an object, a table of texts.
 * @param it (DBusIter*)
 * @param r (Ref)
 * @return (void)
 */
static void put_attributes(DBusIter* it, Ref r) {
    DBusIter in, pair;
    const Tab* t = r.p ? win_tab(r.p->w) : NULL;
    bool web = role_of(r) == R_WEB, heading = r.item && r.item->role == WAX_HEADING;
    char level[12] = "";
    if (heading)
        snprintf(level, sizeof level, "%d", r.item->level);

    const struct {
        const char *name, *value;
    } pairs[] = {{"level", heading ? level : NULL},
                 {"DocURL", web && t && t->url ? t->url : NULL},
                 {"xml-roles", r.item && r.item->role != WAX_TEXT
                                   ? aria_role_name((AriaRole)r.item->aria)
                                   : NULL}};

    g_dbus.message_iter_open_container(it, T_ARRAY, "{ss}", &in);
    for (size_t i = 0; i < ARRAY_LEN(pairs); i++) {
        if (!pairs[i].value)
            continue;
        g_dbus.message_iter_open_container(&in, T_PAIR, NULL, &pair);
        bus_put_text(&pair, pairs[i].name);
        put_str(&pair, str_c(pairs[i].value));
        g_dbus.message_iter_close_container(&in, &pair);
    }
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Answer a call of the interface Accessible.
 * @param r (Ref)
 * @param call (const char*)
 * @param in (DBusIter*) its arguments
 * @param out (DBusIter*)
 * @return (bool) false when it is not known
 */
static bool accessible(Ref r, const char* call, DBusIter* in, DBusIter* out) {
    Refs kids = {0};
    DBusIter list;
    if (!strcmp(call, "GetRole"))
        put_int(out, 'u', (int)role_of(r));
    else if (!strcmp(call, "GetRoleName") || !strcmp(call, "GetLocalizedRoleName"))
        bus_put_text(out, role_word(role_of(r)));
    else if (!strcmp(call, "GetState")) {
        u64 s = states_of(r);
        g_dbus.message_iter_open_container(out, T_ARRAY, "u", &list);
        put_int(&list, 'u', (int)(u32)s);
        put_int(&list, 'u', (int)(u32)(s >> 32));
        g_dbus.message_iter_close_container(out, &list);
    } else if (!strcmp(call, "GetAttributes"))
        put_attributes(out, r);
    else if (!strcmp(call, "GetApplication"))
        put_ref(out, (Ref){0});
    else if (!strcmp(call, "GetInterfaces"))
        put_interfaces(out, r);
    else if (!strcmp(call, "GetRelationSet")) {
        g_dbus.message_iter_open_container(out, T_ARRAY, "(ua(so))", &list);
        g_dbus.message_iter_close_container(out, &list);
    } else if (!strcmp(call, "GetChildren")) {
        list_children(r, &kids);
        g_dbus.message_iter_open_container(out, T_ARRAY, "(so)", &list);
        for (size_t i = 0; i < kids.v.n; i++)
            put_ref(&list, kids.v.p[i]);
        g_dbus.message_iter_close_container(out, &list);
    } else if (!strcmp(call, "GetChildAtIndex")) {
        int i = -1;
        if (g_dbus.message_iter_get_arg_type(in) == 'i')
            g_dbus.message_iter_get_basic(in, &i);
        list_children(r, &kids);
        if (i >= 0 && (size_t)i < kids.v.n)
            put_ref(out, kids.v.p[i]);
        else
            put_object(out, "", "/org/a11y/atspi/null");
    } else if (!strcmp(call, "GetIndexInParent")) {
        char mine[128], other[128];
        int at = -1;
        path_of(r, mine);
        if (r.p)
            list_children(parent_of(r), &kids);
        for (size_t i = 0; i < kids.v.n && at < 0; i++)
            at = strcmp(path_of(kids.v.p[i], other), mine) ? -1 : (int)i;
        put_int(out, 'i', at);
    } else
        return false;
    vec_free(&kids.v);
    return true;
}

/**
 * Find the smallest object at a point.
 * @param r (Ref) where to look
 * @param x (f32) of the screen or the window, as place_of has it
 * @param y (f32)
 * @param screen (bool)
 * @param depth (int)
 * @return (Ref)
 */
static Ref deepest(Ref r, f32 x, f32 y, bool screen, int depth) {
    Refs kids = {0};
    Ref best  = r;
    f32 area  = INFINITY;
    list_children(r, &kids);
    for (size_t i = 0; i < kids.v.n; i++) {
        Rect q = place_of(kids.v.p[i], screen);
        if (x >= q.x && y >= q.y && x < q.x + q.w && y < q.y + q.h && q.w * q.h < area) {
            best = kids.v.p[i];
            area = q.w * q.h;
        }
    }
    vec_free(&kids.v);
    return area < INFINITY && depth < 8 ? deepest(best, x, y, screen, depth + 1) : best;
}

/**
 * Answer a call of the interface Component.
 * @param r (Ref)
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool component(Ref r, const char* call, DBusIter* in, DBusIter* out) {
    int v[3] = {0};
    int n    = 0;
    for (int type; n < 3 && ((type = g_dbus.message_iter_get_arg_type(in)) == 'i' || type == 'u');
         g_dbus.message_iter_next(in))
        g_dbus.message_iter_get_basic(in, &v[n++]);
    bool screen = v[n > 0 ? n - 1 : 0] == 0;
    Rect q      = place_of(r, screen);
    DBusIter box;
    if (!strcmp(call, "GetExtents")) {
        g_dbus.message_iter_open_container(out, T_STRUCT, NULL, &box);
        put_int(&box, 'i', (int)q.x);
        put_int(&box, 'i', (int)q.y);
        put_int(&box, 'i', (int)q.w);
        put_int(&box, 'i', (int)q.h);
        g_dbus.message_iter_close_container(out, &box);
    } else if (!strcmp(call, "GetPosition") || !strcmp(call, "GetSize")) {
        bool size = call[3] == 'S';
        put_int(out, 'i', (int)(size ? q.w : q.x));
        put_int(out, 'i', (int)(size ? q.h : q.y));
    } else if (!strcmp(call, "Contains"))
        put_int(out, 'b',
                (f32)v[0] >= q.x && (f32)v[1] >= q.y && (f32)v[0] < q.x + q.w &&
                    (f32)v[1] < q.y + q.h);
    else if (!strcmp(call, "GetAccessibleAtPoint"))
        put_ref(out, deepest(r, (f32)v[0], (f32)v[1], screen, 0));
    else if (!strcmp(call, "GetLayer"))
        put_int(out, 'u', r.h.kind ? 3 : 7);
    else if (!strcmp(call, "GrabFocus"))
        put_int(out, 'b', grab(r));
    else
        return false;
    return true;
}

/**
 * Answer a call of the interface Action.
 * @param r (Ref)
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool action(Ref r, const char* call, DBusIter* in, DBusIter* out) {
    int n = 0;
    if (g_dbus.message_iter_get_arg_type(in) == 'i')
        g_dbus.message_iter_get_basic(in, &n);
    const char* name = action_at(r, n);
    if (!strcmp(call, "DoAction"))
        put_int(out, 'b', act(r, n));
    else if (!strcmp(call, "GetName") || !strcmp(call, "GetLocalizedName"))
        bus_put_text(out, name ? name : "");
    else if (!strcmp(call, "GetDescription") || !strcmp(call, "GetKeyBinding"))
        bus_put_text(out, "");
    else if (!strcmp(call, "GetActions")) {
        DBusIter list, one;
        g_dbus.message_iter_open_container(out, T_ARRAY, "(sss)", &list);
        for (int i = 0; (name = action_at(r, i)); i++) {
            g_dbus.message_iter_open_container(&list, T_STRUCT, NULL, &one);
            bus_put_text(&one, name);
            bus_put_text(&one, "");
            bus_put_text(&one, "");
            g_dbus.message_iter_close_container(&list, &one);
        }
        g_dbus.message_iter_close_container(out, &list);
    } else
        return false;
    return true;
}

/**
 * Find the word around a character, with the space after it.
 * @param s (Str)
 * @param at (int) characters
 * @param from (int*)
 * @param to (int*)
 * @return (void)
 */
static void word_at(Str s, int at, int* from, int* to) {
    int n = chars(s);
    *from = MIN(MAX(at, 0), n);
    while (*from > 0 && !str_eq(char_range(s, *from - 1, *from), S(" ")))
        --*from;
    *to = MIN(MAX(at, 0), n);
    while (*to < n && !str_eq(char_range(s, *to, *to + 1), S(" ")))
        ++*to;
    *to = MIN(n, *to + 1);
}

/**
 * Answer a call of the interface Text.
 * @param r (Ref)
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool text(Ref r, const char* call, DBusIter* in, DBusIter* out) {
    Buf b    = {0};
    int v[2] = {0, 0};
    for (int n = 0; n < 2 && g_dbus.message_iter_get_arg_type(in) != 0; n++) {
        int type = g_dbus.message_iter_get_arg_type(in);
        if (type == 'i' || type == 'u')
            g_dbus.message_iter_get_basic(in, &v[n]);
        g_dbus.message_iter_next(in);
    }
    bool known = true;
    text_of(r, &b);
    Str s = buf_str(&b);
    if (!strcmp(call, "GetText"))
        put_str(out, char_range(s, MAX(0, v[0]), v[1]));
    else if (!strcmp(call, "GetStringAtOffset") || !strcmp(call, "GetTextAtOffset")) {
        int from = 0, to = chars(s);
        if (v[1] == 0) {
            from = MIN(MAX(v[0], 0), to);
            to   = MIN(from + 1, to);
        } else if (v[1] == 1)
            word_at(s, v[0], &from, &to);
        put_str(out, char_range(s, from, to));
        put_int(out, 'i', from);
        put_int(out, 'i', to);
    } else if (!strcmp(call, "GetCharacterAtOffset")) {
        Str one       = char_range(s, v[0], v[0] + 1);
        const char* p = one.p;
        put_int(out, 'i', one.n ? (int)utf8_next(&p, one.p + one.n) : 0);
    } else if (!strcmp(call, "GetNSelections"))
        put_int(out, 'i', 0);
    else if (!strcmp(call, "SetCaretOffset"))
        put_int(out, 'b', false);
    else
        known = false;
    buf_free(&b);
    return known;
}

/**
 * Write a property into a variant.
 * @param r (Ref)
 * @param name (const char*)
 * @param out (DBusIter*)
 * @return (bool) false when there is none of that name
 */
static bool property(Ref r, const char* name, DBusIter* out) {
    static const char texts[][2][20] = {
        {"ToolkitName", APP_NAME}, {"Version", APP_VERSION}, {"ToolkitVersion", APP_VERSION},
        {"AtspiVersion", "2.1"},   {"Description", ""},      {"Locale", "en_US"},
        {"AccessibleId", ""},      {"HelpText", ""}};
    static const char* const ints[] = {"ChildCount", "Id", "NActions", "CharacterCount",
                                       "CaretOffset"};
    DBusIter v;
    Buf b     = {0};
    Refs kids = {0};
    for (size_t i = 0; i < ARRAY_LEN(texts); i++)
        if (!strcmp(name, texts[i][0])) {
            g_dbus.message_iter_open_container(out, T_VARIANT, "s", &v);
            bus_put_text(&v, texts[i][1]);
            g_dbus.message_iter_close_container(out, &v);
            return true;
        }
    for (int i = 0; i < (int)ARRAY_LEN(ints); i++)
        if (!strcmp(name, ints[i])) {
            int n = i == 1 ? ax.id : 0;
            if (i == 0)
                list_children(r, &kids);
            while (i == 2 && action_at(r, n))
                n++;
            if (i > 2)
                text_of(r, &b);
            n = i == 0   ? (int)kids.v.n
                : i < 3  ? n
                : i == 3 ? chars(buf_str(&b))
                         : caret_in(r, buf_str(&b));
            g_dbus.message_iter_open_container(out, T_VARIANT, "i", &v);
            put_int(&v, 'i', n);
            g_dbus.message_iter_close_container(out, &v);
            vec_free(&kids.v);
            buf_free(&b);
            return true;
        }
    bool is_name = !strcmp(name, "Name");
    if (!is_name && strcmp(name, "Parent") != 0)
        return false;
    g_dbus.message_iter_open_container(out, T_VARIANT, is_name ? "s" : "(so)", &v);
    if (is_name) {
        name_of(r, &b);
        put_str(&v, buf_str(&b));
        buf_free(&b);
    } else
        put_parent(&v, r);
    g_dbus.message_iter_close_container(out, &v);
    return true;
}

/**
 * Answer a call for properties.
 * @param r (Ref)
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool properties(Ref r, const char* call, DBusIter* in, DBusIter* out) {
    static const char* const all[] = {"Name",   "Description",  "Parent",  "ChildCount",
                                      "Locale", "AccessibleId", "HelpText"};
    bus_get_text(in);
    if (!strcmp(call, "GetAll")) {
        DBusIter list, pair;
        g_dbus.message_iter_open_container(out, T_ARRAY, "{sv}", &list);
        for (size_t i = 0; i < ARRAY_LEN(all); i++) {
            g_dbus.message_iter_open_container(&list, T_PAIR, NULL, &pair);
            bus_put_text(&pair, all[i]);
            property(r, all[i], &pair);
            g_dbus.message_iter_close_container(&list, &pair);
        }
        g_dbus.message_iter_close_container(out, &list);
        return true;
    }
    const char* name = bus_get_text(in);
    if (!strcmp(call, "Get"))
        return property(r, name, out);
    if (strcmp(call, "Set") != 0 || strcmp(name, "Id") != 0 || bus_unwrap(in) != 'i')
        return false;
    g_dbus.message_iter_get_basic(in, &ax.id);
    return true;
}

/**
 * Answer a call of the interface Document or Application.
 * @param r (Ref)
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool document(Ref r, const char* call, DBusIter* in, DBusIter* out) {
    const Tab* t = r.p ? win_tab(r.p->w) : NULL;
    if (!strcmp(call, "GetLocale"))
        bus_put_text(out, "en_US");
    else if (!strcmp(call, "GetAttributes"))
        put_attributes(out, r);
    else if (!strcmp(call, "GetAttributeValue"))
        put_str(out, str_c(!strcmp(bus_get_text(in), "DocURL") && t && t->url ? t->url : ""));
    else
        return false;
    return true;
}

/**
 * Answer a call of assistive technology.
 * @param m (DBusMessage*)
 * @return (void)
 */
static void answer(DBusMessage* m) {
    static const struct {
        const char* name;
        bool (*call)(Ref, const char*, DBusIter*, DBusIter*);
    } faces[] = {{IFACE "Accessible", accessible},
                 {IFACE "Component", component},
                 {IFACE "Action", action},
                 {IFACE "Text", text},
                 {IFACE "Document", document},
                 {IFACE "Application", document},
                 {"org.freedesktop.DBus.Properties", properties}};

    const char *path = g_dbus.message_get_path(m), *face = g_dbus.message_get_interface(m),
               *call = g_dbus.message_get_member(m);
    Ref r;
    DBusIter in, out;
    DBusMessage* reply = NULL;
    KEEP_APP;
    bool there = path && find_ref(path, &r);
    if (there && r.p)
        app_enter(r.p->w->owner);
    g_dbus.message_iter_init(m, &in);
    for (size_t i = 0; there && face && call && i < ARRAY_LEN(faces) && !reply; i++)
        if (!strcmp(face, faces[i].name)) {
            reply = g_dbus.message_new_method_return(m);
            g_dbus.message_iter_init_append(reply, &out);
            if (!faces[i].call(r, call, &in, &out)) {
                g_dbus.message_unref(reply);
                reply = NULL;
                break;
            }
        }
    if (!reply)
        reply = g_dbus.message_new_error(m,
                                         there ? "org.freedesktop.DBus.Error.UnknownMethod"
                                               : "org.freedesktop.DBus.Error.UnknownObject",
                                         there ? "This object does not do that" : "It is gone");
    if (ax.c && !g_dbus.message_get_no_reply(m))
        g_dbus.connection_send(ax.c, reply, NULL);
    g_dbus.message_unref(reply);
}

#ifndef __ANDROID__
/**
 * Tell those who listen that something has happened to an object.
 * @param path (const char*)
 * @param kind (const char*) "Object:StateChanged"
 * @param what (const char*)
 * @param n (int)
 * @param words (const char*) a text to go with it, or NULL
 * @return (void)
 */
static void tell(const char* path, const char* kind, const char* what, int n, const char* words) {
    char face[64];
    const char* name = strchr(kind, ':') + 1;
    DBusIter it, v;
    snprintf(face, sizeof face, IFACE "Event.%.*s", (int)(name - 1 - kind), kind);
    DBusMessage* m = g_dbus.message_new_signal(path, face, name);
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, what);
    put_int(&it, 'i', n);
    put_int(&it, 'i', 0);
    g_dbus.message_iter_open_container(&it, T_VARIANT, words ? "s" : "i", &v);
    if (words)
        put_str(&v, str_c(words));
    else
        put_int(&v, 'i', 0);
    g_dbus.message_iter_close_container(&it, &v);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &v);
    g_dbus.message_iter_close_container(&it, &v);
    g_dbus.connection_send(ax.c, m, NULL);
    g_dbus.message_unref(m);
    plat_wake();
}
#endif

#ifndef __ANDROID__
/**
 * Tell assistive technology that the active tab has finished loading.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_loaded(Win* w) {
    char path[128];
    if (!ax.c || !w || !w->plat)
        return;
    ax.t = 0;
    tell(path_of((Ref){.p = w->plat, .h = {H_PAGE, 0}}, path), "Document:LoadComplete", "", 0,
         NULL);
}

/**
 * Tell assistive technology that the keyboard, the active tab or the active window has moved.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_changed(Win* w) {
    char path[128], window[128];
    if (w && w->plat && g_screen)
        g_screen->caret(w->plat, typing_place(w), false);
    if (!ax.c || !w || !w->plat)
        return;
    path_of(focus_of(w->plat), path);
    path_of((Ref){.p = w->plat}, window);
    if (!w->key || !strcmp(path, ax.focus))
        return;
    if (strncmp(ax.focus, window, strlen(window)) != 0) {
        tell(window, "Window:Activate", "", 0, NULL);
        tell(window, "Object:StateChanged", "active", 1, NULL);
    }
    if (ax.focus[0])
        tell(ax.focus, "Object:StateChanged", "focused", 0, NULL);
    tell(path, "Object:StateChanged", "focused", 1, NULL);
    snprintf(ax.focus, sizeof ax.focus, "%s", path);
}
#endif

/**
 * Notice when the keyboard has moved inside the page, which nobody tells us.
 * @param w (Win*)
 * @return (void)
 */
void ax_follow(Win* w) {
    static const Node* last;
#ifdef __ANDROID__
    const Tab* t = w->key && w->focus == FOCUS_PAGE ? win_tab(w) : NULL;
#else
    const Tab* t = ax.c && w->key && w->focus == FOCUS_PAGE ? win_tab(w) : NULL;
#endif
    WebAxWatch now = {0};
    if (t && t->page && !app.in_page)
        webax_watch(t->page, &now, false);
    const Node* at = now.focus;
    if (!t || at == last)
        return;
    last = at;
    ax.t = 0;
    plat_ax_changed(w);
}

#ifndef __ANDROID__
/**
 * Have a screen reader speak a text, after what it is saying.
 * @param w (Win*)
 * @param text (const char*)
 * @return (void)
 */
void plat_ax_say(Win* w, const char* text) {
    char path[128];
    if (ax.c && w && w->plat)
        tell(path_of((Ref){.p = w->plat}, path), "Object:Announcement", "", 1, text);
}
#endif

/**
 * Ask a question on the bus of the session, without starting anything for it.
 * @param face (const char*)
 * @param call (const char*)
 * @param a (const char*) an argument, or NULL
 * @param b (const char*)
 * @return (u32) its serial
 */
static u32 question(const char* face, const char* call, const char* a, const char* b) {
    u32 serial = 0;
    DBusIter it;
    DBusMessage* m = g_dbus.message_new_method_call("org.a11y.Bus", "/org/a11y/bus", face, call);
    g_dbus.message_set_auto_start(m, 0);
    g_dbus.message_iter_init_append(m, &it);
    if (a)
        bus_put_text(&it, a);
    if (b)
        bus_put_text(&it, b);
    g_dbus.connection_send(ax.session, m, &serial);
    g_dbus.connection_flush(ax.session);
    g_dbus.message_unref(m);
    return serial;
}

/**
 * Go to the bus of AT-SPI and introduce the program there.
 * @param address (const char*)
 * @return (void)
 */
static void join_in(const char* address) {
    DBusError e;
    DBusIter it;
    if (ax.c || !*address)
        return;
    g_dbus.error_init(&e);
    ax.c = g_dbus.connection_open_private(address, &e);
    g_dbus.error_free(&e);
    if (!ax.c)
        return;
    g_dbus.error_init(&e);
    g_dbus.connection_set_exit_on_disconnect(ax.c, 0);
    bool ok = g_dbus.bus_register(ax.c, &e) && g_dbus.connection_get_unix_fd(ax.c, &ax.fd);
    g_dbus.error_free(&e);
    if (!ok) {
        ax_stop();
        return;
    }
    DBusMessage* m =
        g_dbus.message_new_method_call(IFACE "Registry", ROOT, IFACE "Socket", "Embed");
    g_dbus.message_iter_init_append(m, &it);
    put_ref(&it, (Ref){0});
    g_dbus.connection_send(ax.c, m, &ax.embedded);
    g_dbus.message_unref(m);
    ax.focus[0] = 0;
    if (app_ahead()->front)
        plat_ax_changed(app_ahead()->front);
    g_dbus.connection_flush(ax.c);
}

/**
 * Begin to follow whether assistive technology is on.
 * @param session (void*) a DBusConnection: the bus of the session; NULL when it is gone
 * @return (void)
 */
void ax_start(void* session) {
#ifdef __ANDROID__
    UNUSED(session);
    return;
#endif
    ax.session = session;
    if (!session)
        return;
    g_dbus.bus_add_match(session,
                         "type='signal',path='/org/a11y/bus',"
                         "interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
                         NULL);
    g_dbus.bus_add_match(session,
                         "type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',"
                         "arg0='org.a11y.Bus'",
                         NULL);
    ax.enabled = question("org.freedesktop.DBus.Properties", "Get", "org.a11y.Status", "IsEnabled");
}

/**
 * Look at a message of the session's bus.
 * @param message (void*) a DBusMessage
 * @return (void)
 */
void ax_news(void* message) {
    DBusMessage* m = message;
    DBusIter it;
    int type      = g_dbus.message_get_type(m);
    u32 to        = type == T_REPLY ? g_dbus.message_get_reply_serial(m) : 0;
    const char* p = g_dbus.message_get_path(m);
    if (!ax.session)
        return;
    bool news = (p && !strcmp(p, "/org/a11y/bus")) ||
                g_dbus.message_is_signal(m, "org.freedesktop.DBus", "NameOwnerChanged");
    if (!to && news && !ax.c)
        ax.enabled =
            question("org.freedesktop.DBus.Properties", "Get", "org.a11y.Status", "IsEnabled");
    if (!to || !g_dbus.message_iter_init(m, &it))
        return;
    if (to == ax.enabled) {
        u32 on     = 0;
        ax.enabled = 0;
        if (bus_unwrap(&it) == T_BOOL)
            g_dbus.message_iter_get_basic(&it, &on);
        if (on)
            ax.address = question("org.a11y.Bus", "GetAddress", NULL, NULL);
    } else if (to == ax.address) {
        ax.address = 0;
        join_in(bus_get_text(&it));
    }
}

/**
 * Leave the bus of AT-SPI.
 * @return (void)
 */
void ax_stop(void) {
    if (ax.c) {
        g_dbus.connection_flush(ax.c);
        g_dbus.connection_close(ax.c);
        g_dbus.connection_unref(ax.c);
    }
    webax_free(&ax.web);
    ax.c  = NULL;
    ax.of = NULL;
    ax.fd = -1;
}

/**
 * Forget a window that closes.
 * @param p (const PWin*)
 * @return (void)
 */
void ax_forget(const PWin* p) {
    if (ax.of == p)
        ax.of = NULL;
}

/**
 * Return the descriptor to wait on.
 * @return (int) -1: none
 */
int ax_fd(void) { return ax.fd; }

/**
 * Answer what assistive technology has asked.
 * @return (void)
 */
void ax_pump(void) {
    DBusMessage* m;
    if (!ax.c)
        return;
    if (!g_dbus.connection_read_write(ax.c, 0)) {
        ax_stop();
        return;
    }
    while (ax.c && (m = g_dbus.connection_pop_message(ax.c))) {
        DBusIter it, in;
        int type = g_dbus.message_get_type(m);
        if (type == T_CALL)
            answer(m);
        else if (type == T_REPLY && g_dbus.message_get_reply_serial(m) == ax.embedded &&
                 g_dbus.message_iter_init(m, &it) &&
                 g_dbus.message_iter_get_arg_type(&it) == T_STRUCT) {
            g_dbus.message_iter_recurse(&it, &in);
            snprintf(ax.parent[0], sizeof ax.parent[0], "%s", bus_get_text(&in));
            snprintf(ax.parent[1], sizeof ax.parent[1], "%s", bus_get_text(&in));
        }
        g_dbus.message_unref(m);
    }
    if (ax.c)
        g_dbus.connection_flush(ax.c);
}
