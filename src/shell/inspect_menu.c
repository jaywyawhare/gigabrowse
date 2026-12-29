#include "inspect_style.h"
#include "words.h"
#include <stdio.h>
#include <stdlib.h>

typedef enum {
    IM_EDIT = 1,
    IM_HTML,
    IM_COPY_SELECTOR,
    IM_COPY_HTML,
    IM_COPY_STYLES,
    IM_SHOW,
    IM_HIDE,
    IM_REMOVE,
    IM_UNDO,
    IM_REDO
} IMenuItem;

enum { PATH_MOST = 512, HTML_MOST = 64000 };

/**
 * Tell whether a character is no text but an order to whatever shows it: a terminal that the copied
 * text is pasted into could be made to run a part of it.
 * @param c (u32)
 * @return (bool)
 */
static bool is_order(u32 c) {
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || (c >= 0x202A && c <= 0x202E) ||
           (c >= 0x2066 && c <= 0x2069) || c == 0x2028 || c == 0x2029;
}

/**
 * Append a text of the page without what is_order names; lines and tabs stay.
 * @param s (Str)
 * @param out (Buf*)
 * @return (void)
 */
void imenu_clean(Str s, Buf* out) {
    const char *p = s.p, *end = s.p + s.n;
    while (p < end) {
        const char* from = p;
        const u32 c      = utf8_next(&p, end);
        if (c == '\n' || c == '\t' || !is_order(c))
            buf_put(out, from, (size_t)(p - from));
    }
}

/**
 * Append a name as it is written in a selector, on one line whatever is in it.
 * @param name (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void put_name(Str name, Buf* out) {
    for (size_t i = 0; i < name.n; i++) {
        const u8 c       = (u8)name.p[i];
        const char* from = name.p + i;
        const char* p    = from;
        const u32 whole  = utf8_next(&p, name.p + name.n);
        if (is_order(whole)) {
            buf_printf(out, "\\%x ", whole);
            i += (size_t)(p - from) - 1;
        } else if (ch_digit((char)c) && (i == 0 || (i == 1 && name.p[0] == '-')))
            buf_printf(out, "\\%x ", c);
        else if (ch_alpha((char)c) || ch_digit((char)c) || c == '-' || c == '_' || c >= 0x80)
            buf_putc(out, (char)c);
        else
            buf_printf(out, "\\%c", c);
    }
}

/**
 * Return an attribute of a node.
 * @param n (const INode*)
 * @param name (const char*)
 * @return (Str)
 */
static Str attr(const INode* n, const char* name) {
    for (size_t i = 0; i + 1 < n->attrs.n; i += 2)
        if (!strcmp(n->attrs.p[i], name))
            return str_trim(str_c(n->attrs.p[i + 1]));
    return S("");
}

/**
 * Append a selector that finds a node in its document: from the next id above it, by its place.
 * @param n (const INode*)
 * @param depth (int) how far below the chosen one it is above
 * @param out (Buf*)
 * @return (void)
 */
static void put_path(const INode* n, int depth, Buf* out) {
    const Str id = attr(n, "id");
    if (id.n && str_find_ch(id, ' ') < 0) {
        buf_putc(out, '#');
        put_name(id, out);
        return;
    }
    const INode* up = n->up;
    if (up && up->type == NODE_ELEMENT && depth < PATH_MOST) {
        put_path(up, depth + 1, out);
        buf_puts(out, S(" > "));
    }
    put_name(str_c(n->name), out);
    int place = 0, same = 0, all = 0;
    for (const INode* k = up ? up->first : NULL; k; k = k->next) {
        if (k->type != NODE_ELEMENT)
            continue;
        all++;
        same += !strcmp(k->name, n->name);
        place = k == n ? all : place;
    }
    if (same > 1)
        buf_printf(out, ":nth-child(%d)", place);
}

/**
 * Append a selector that finds a node in its document.
 * @param n (const INode*)
 * @param out (Buf*)
 * @return (void)
 */
void imenu_selector(const INode* n, Buf* out) { put_path(n, 0, out); }

/**
 * Append the declarations that count for the chosen node, as the styles on show have them.
 * @param v (const Inspect*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_styles(const Inspect* v, Buf* out) {
    for (size_t i = 0; i < v->right.rows.n; i++) {
        const IRow* r = &v->right.rows.p[i];
        if (r->kind != IR_STYLE || !r->indent || r->run[0].struck)
            continue;
        const Str one = ((const IStyle*)r->at)->one;
        buf_printf(out, STR_FMT "%s\n", STR_ARG(one), str_ends(one, S(";")) ? "" : ";");
    }
}

/**
 * Copy something about the chosen node.
 * @param v (Inspect*)
 * @param what (int) IMenuItem
 * @return (void)
 */
static void copy(Inspect* v, int what) {
    Buf b = {0};
    if (what == IM_COPY_SELECTOR)
        imenu_selector(v->chosen, &b);
    else if (what == IM_COPY_STYLES)
        put_styles(v, &b);
    else {
        const Json* r = inspect_ask(v, "DOM.getOuterHTML", "{'nodeId':%d}", v->chosen->id);
        buf_puts(&b, json_text(r, "outerHTML"));
    }
    Buf clean = {0};
    imenu_clean(buf_str(&b), &clean);
    if (clean.n)
        plat_clip_write(buf_str(&clean));
    buf_free(&clean);
    buf_free(&b);
}

/**
 * Hide the chosen node, or show it again, by its style attribute.
 * @param v (Inspect*)
 * @return (void)
 */
static void hide(Inspect* v) {
    static const char mark[] = "visibility: hidden !important;";
    Str style                = attr(v->chosen, "style");
    const ptrdiff_t at       = str_find(style, S("visibility: hidden !important;"));
    Buf b                    = {0};
    if (at >= 0) {
        buf_puts(&b, str_sub(style, 0, (size_t)at));
        buf_puts(&b, str_sub(style, (size_t)at + sizeof mark - 1, style.n));
    } else
        buf_printf(&b, STR_FMT "%s %s", STR_ARG(style),
                   style.n && !str_ends(style, S(";")) ? ";" : "", mark);
    inspect_ask(v, "DOM.setAttributeValue", "{'nodeId':%d,'name':'style','value':%s}",
                v->chosen->id, str_trim(buf_str(&b)));
    buf_free(&b);
}

/**
 * Open the field with a node as text.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void edit_html(Win* w, Inspect* v) {
    const Json* r    = inspect_ask(v, "DOM.getOuterHTML", "{'nodeId':%d}", v->chosen->id);
    char* const html = inspect_copy(r, "outerHTML");
    if (html && strlen(html) > HTML_MOST)
        win_toast(w, "This is too long to be edited here", 0);
    else if (html)
        inspect_edit_text(w, v, "html", str_c(html), true);
    free(html);
}

/**
 * InspectPanel.menu: offer what can be done with the chosen node.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void imenu_node(Win* w, Inspect* v, f32 x, f32 y) {
    const INode* n  = v->chosen;
    const bool el   = n && n->type == NODE_ELEMENT;
    const int id    = n ? n->id : 0;
    MenuItem list[] = {{.title = "Edit", .id = IM_EDIT, .disabled = !n},
                       {.title = "Edit as HTML", .id = IM_HTML, .disabled = !el},
                       {0},
                       {.title = "Copy Selector", .id = IM_COPY_SELECTOR, .disabled = !el},
                       {.title = "Copy HTML", .id = IM_COPY_HTML, .disabled = !el},
                       {.title    = "Copy Styles",
                        .id       = IM_COPY_STYLES,
                        .disabled = !el || v->sub[INSPECT_ELEMENTS] != IVIEW_STYLES},
                       {0},
                       {.title = "Scroll to It", .id = IM_SHOW, .disabled = !el},
                       {.title = "Hide or Show It", .id = IM_HIDE, .disabled = !el},
                       {.title = "Remove It", .id = IM_REMOVE, .disabled = !n},
                       {0},
                       {.title = "Undo Change", .id = IM_UNDO},
                       {.title = "Redo Change", .id = IM_REDO}};
    const int what  = plat_menu(w, inspect_x(w, x), y, list, ARRAY_LEN(list));
    if (inspect_of(w) != v || !what || (what < IM_UNDO && (!v->chosen || v->chosen->id != id)))
        return;
    v->stale = true;
    if (what == IM_EDIT)
        inspect_edit(w, S("insertNewline"));
    else if (what == IM_HTML)
        edit_html(w, v);
    else if (what >= IM_COPY_SELECTOR && what <= IM_COPY_STYLES)
        copy(v, what);
    else if (what == IM_SHOW)
        inspect_ask(v, "DOM.scrollIntoViewIfNeeded", "{'nodeId':%d}", id);
    else if (what == IM_HIDE)
        hide(v);
    else if (what == IM_REMOVE)
        inspect_ask(v, "DOM.removeNode", "{'nodeId':%d}", id);
    else
        inspect_edit(w, what == IM_UNDO ? S("undo") : S("redo"));
}
