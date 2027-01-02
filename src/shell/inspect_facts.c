#include "inspect_style.h"
#include "kit.h"
#include "words.h"
#include <stdio.h>
#include <stdlib.h>

enum { LISTENERS_MAX = 1000, BOX_ROWS = 10, IFACT_STOP = 300, IFACT_LISTENER = 301 };

/**
 * Keep the answer to a question about the chosen node.
 * @param v (Inspect*)
 * @param method (const char*)
 * @param to (Buf*)
 * @param node (int)
 * @return (void)
 */
static void keep(Inspect* v, const char* method, Buf* to, int node) {
    to->n = 0;
    if (inspect_want(v, method, "{'nodeId':%d}", node))
        buf_puts(to, buf_str(&v->got));
}

/**
 * Ask for what the view shows of the chosen node.
 * @param v (Inspect*)
 * @return (void)
 */
void ifacts_look(Inspect* v) {
    const INode* n = v->chosen && v->chosen->type == NODE_ELEMENT ? v->chosen : NULL;
    const int view = v->sub[INSPECT_ELEMENTS], id = n ? n->id : 0;
    v->restyle = false;
    v->stale   = true;
    v->facts.n = v->colors.n = v->computed.n = 0;
    if (view == IVIEW_ACCESS && v->stops && inspect_want(v, "Accessibility.getTabOrder", "{}"))
        buf_puts(&v->facts, buf_str(&v->got));
    if (!n)
        return;
    if (view == IVIEW_BOX) {
        keep(v, "DOM.getBoxModel", &v->facts, id);
        keep(v, "CSS.getComputedStyleForNode", &v->computed, id);
    } else if (view == IVIEW_ACCESS) {
        if (!v->stops)
            keep(v, "Accessibility.getPartialAXTree", &v->facts, id);
        keep(v, "CSS.getBackgroundColors", &v->colors, id);
    } else {
        const Json* r =
            inspect_want(v, "DOM.resolveNode", "{'nodeId':%d,'objectGroup':'facts'}", id);
        char* const of = inspect_copy(json_get(r, "object"), "objectId");
        if (of && inspect_want(v, "DOMDebugger.getEventListeners",
                               "{'objectId':%z,'objectGroup':'facts'}", of))
            buf_puts(&v->facts, buf_str(&v->got));
        if (!v->late)
            inspect_ask(v, "Runtime.releaseObjectGroup", "{'objectGroup':'facts'}");
        free(of);
    }
}

/**
 * Show the stops of the Tab key in the page, or no more.
 * @param v (Inspect*)
 * @param on (bool)
 * @return (void)
 */
void ifacts_stops(Inspect* v, bool on) {
    v->stops   = on;
    v->restyle = v->stale = true;
    inspect_ask(v, "Overlay.setShowTabOrder", "{'show':%b}", on);
}

/**
 * Append the lines about the box: room for its picture, and the values that make it.
 * @param v (Inspect*)
 * @return (void)
 */
static void box_rows(Inspect* v) {
    static const char* const names[] = {"display",
                                        "position",
                                        "box-sizing",
                                        "width",
                                        "height",
                                        "min-width",
                                        "max-width",
                                        "min-height",
                                        "max-height",
                                        "top",
                                        "right",
                                        "bottom",
                                        "left",
                                        "z-index",
                                        "float",
                                        "overflow-x",
                                        "overflow-y",
                                        "grid-template-columns",
                                        "grid-template-rows",
                                        "flex-direction",
                                        "flex-wrap",
                                        "align-items",
                                        "justify-content",
                                        "column-gap",
                                        "row-gap",
                                        "flex-grow",
                                        "flex-shrink",
                                        "flex-basis"};
    static const char* const usual[] = {"auto", "none", "normal", "visible", "0px", "static"};
    Arena a                          = {0};
    const Json* j = json_get(json_parse_most(&a, buf_str(&v->computed), 2000000), "computedStyle");
    if (!v->facts.n)
        irow_note(&v->right, v->chosen ? "It has no box in the page" : "Choose an element",
                  INK_DIM);
    for (int i = 0; v->facts.n && i < BOX_ROWS; i++)
        irow_add(&v->right, IR_NOTE, NULL, 0);
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        for (const Json* e = j ? j->child : NULL; e; e = e->next) {
            if (!str_eq(json_text(e, "name"), str_c(names[i])))
                continue;
            const Str value = json_text(e, "value");
            bool plain      = false;
            for (size_t k = 0; k < ARRAY_LEN(usual); k++)
                plain |= str_eq(value, str_c(usual[k]));
            if (plain)
                break;
            IRow* r = irow_add(&v->right, IR_NOTE, NULL, 0);
            irow_text(r, str_c(names[i]), INK_NAME);
            irow_text(r, S(": "), INK_DIM);
            irow_text(r, arena_str(&v->rows, value), INK_TEXT);
            break;
        }
    arena_free(&a);
}

/**
 * Read a rectangle from a Quad.
 * @param model (const Json*)
 * @param name (const char*)
 * @return (Rect)
 */
static Rect quad(const Json* model, const char* name) {
    f32 p[8]      = {0};
    const Json* q = json_get(model, name);
    int n         = 0;
    for (const Json* e = q ? q->child : NULL; e && n < 8; e = e->next)
        p[n++] = (f32)e->number;
    return (Rect){p[0], p[1], p[4] - p[0], p[5] - p[1]};
}

/**
 * Write the width of an edge into the picture; nothing for none.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param mid (Point)
 * @param px (f32)
 * @return (void)
 */
static void number_at(Canvas* c, const Theme* t, Point mid, f32 px) {
    char z[24];
    px = roundf(px * 100) / 100;
    snprintf(z, sizeof z, "%.6g", (f64)px);
    ui_text(c, (Rect){mid.x - 30, mid.y - 8, 60, 16}, px == 0 ? S("\xE2\x80\x93") : str_c(z),
            (TextStyle){11, 400, true}, px == 0 ? t->faint : t->text, TX_CENTER);
}

/**
 * Draw the box of the chosen element, with the width of each edge.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (const Inspect*)
 * @return (void)
 */
void ifacts_paint(Win* w, Canvas* c, const Theme* t, const Inspect* v) {
    static const char* const names[] = {"margin", "border", "padding", "content"};
    Arena a                          = {0};
    const Json* m                    = json_get(json_parse(&a, buf_str(&v->facts)), "model");
    const Rect list                  = v->right.r;
    const f32 wide = MIN(list.w - 24, 340), high = BOX_ROWS * LIST_ROW - 14;
    const Color of[] = {col_a(col_hex(0xe08a2e), .22f), col_a(t->accent, .30f), col_a(t->ok, .22f),
                        col_a(t->accent, .14f)};
    if (!m || wide < 200) {
        arena_free(&a);
        return;
    }
    Rect r = {list.x + (list.w - wide) / 2, list.y + 8 - v->right.scroll, wide, high};
    canvas_save(c);
    canvas_clip_rect(c, list);
    for (int i = 0; i < 4; i++) {
        const Rect now = quad(m, names[i]);
        ui_rrect(c, r, 3, color_over(t->card, of[i]));
        ui_border(c, r, 3, 1 / w->dpr, t->faint);
        if (i == 3) {
            char z[64];
            snprintf(z, sizeof z, "%.6g \xC3\x97 %.6g", (f64)roundf(now.w * 10) / 10,
                     (f64)roundf(now.h * 10) / 10);
            ui_text(c, r, str_c(z), (TextStyle){11, 500, true}, t->text, TX_CENTER);
            break;
        }
        const Rect in_ = quad(m, names[i + 1]);
        ui_text(c, (Rect){r.x + 6, r.y + 2, 60, 14}, str_c(names[i]), (TextStyle){10, 400, false},
                t->dim, TX_CLIP);
        const Point mid = {r.x + r.w / 2, r.y + r.h / 2};
        number_at(c, t, (Point){mid.x, r.y + 11}, in_.y - now.y);
        number_at(c, t, (Point){mid.x, r.y + r.h - 11}, now.y + now.h - in_.y - in_.h);
        number_at(c, t, (Point){r.x + 17, mid.y}, in_.x - now.x);
        number_at(c, t, (Point){r.x + r.w - 17, mid.y}, now.x + now.w - in_.x - in_.w);
        r = (Rect){r.x + 34, r.y + 22, r.w - 68, r.h - 44};
    }
    canvas_restore(c);
    arena_free(&a);
}

/**
 * Append the lines about what listens to the element.
 * @param v (Inspect*)
 * @return (void)
 */
static void listener_rows(Inspect* v) {
    Arena a       = {0};
    const Json* l = json_get(json_parse_most(&a, buf_str(&v->facts), 2000000), "listeners");
    for (const Json* e = l ? l->child : NULL; e && v->right.rows.n < LISTENERS_MAX; e = e->next) {
        const Json* fn = json_get(e, "handler");
        const Str id   = arena_str(&v->rows, json_text(e, "scriptId"));
        IScript* s     = inspect_script(v, id);
        IRow* r        = irow_add(&v->right, s ? IR_OWN : IR_NOTE, s, 0);
        r->id          = IFACT_LISTENER + inspect_int(e, "lineNumber", 0);
        irow_text(r, arena_str(&v->rows, json_text(e, "type")), INK_NAME);
        irow_text(r,
                  arena_printf(&v->rows, "%s%s%s  ", json_true(e, "useCapture") ? " capture" : "",
                               json_true(e, "once") ? " once" : "",
                               json_true(e, "passive") ? " passive" : ""),
                  INK_DIM);
        irow_text(r, itext_line(&v->rows, json_text(fn, "description")), INK_TEXT);
        if (s) {
            r->link = true;
            r->end  = arena_printf(&v->rows, STR_FMT ":%d", STR_ARG(itext_name(str_c(s->url))),
                                   inspect_int(e, "lineNumber", 0) + 1);
        }
    }
    if (!v->right.rows.n)
        irow_note(&v->right, v->chosen ? "Nothing listens to this element" : "Choose an element",
                  INK_DIM);
    arena_free(&a);
}

/**
 * Append a line with a name and a value.
 * @param v (Inspect*)
 * @param name (const char*) translated
 * @param value (Str)
 * @param tone (Ink)
 * @return (IRow*)
 */
static IRow* fact(Inspect* v, const char* name, Str value, Ink tone) {
    IRow* r  = irow_add(&v->right, IR_NOTE, NULL, 0);
    r->plain = true;
    irow_text(r, arena_printf(&v->rows, STR_FMT ": ", STR_ARG(tr_text(str_c(name)))), INK_DIM);
    irow_text(r, itext_line(&v->rows, value), tone);
    return r;
}

/**
 * Read the number that a text begins with.
 * @param s (Str)
 * @return (f64)
 */
static f64 number_of(Str s) {
    char z[24];
    snprintf(z, sizeof z, STR_FMT, STR_ARG(str_cut(s, 20)));
    return strtod(z, NULL);
}

/**
 * Append the lines about the contrast of the text with its ground.
 * @param v (Inspect*)
 * @return (void)
 */
static void contrast_rows(Inspect* v) {
    Arena a          = {0};
    const Json* j    = json_parse(&a, buf_str(&v->colors));
    const Json* l    = json_get(j, "backgroundColors");
    const f64 ratio  = json_num(j, "contrast", 0),
              size   = number_of(json_text(j, "computedFontSize")),
              weight = number_of(json_text(j, "computedFontWeight"));
    const bool large = size >= 24 || (size >= 18.66 && weight >= 700);
    const f64 least = large ? 3 : 4.5, good = large ? 4.5 : 7;
    if (!j || !l || !l->child) {
        arena_free(&a);
        return;
    }
    irow_text(irow_add(&v->right, IR_HEAD, NULL, 0), S("Contrast"), INK_TEXT);
    fact(v, "Text on its ground", arena_printf(&v->rows, "%.2f : 1", ratio),
         ratio >= least ? INK_VALUE : INK_BAD);
    const Str verdict = ratio >= good    ? S("AAA")
                        : ratio >= least ? S("AA")
                                         : tr_text(S("too little to be read well"));
    fact(v, "By WCAG", verdict, ratio >= least ? INK_VALUE : INK_BAD);
    fact(v, "It takes",
         arena_printf(&v->rows,
                      large ? tr("%.1f for large text, %.1f for AAA")
                            : tr("%.1f for text of this size, %.1f for AAA"),
                      least, good),
         INK_DIM);
    IRow* r    = fact(v, "Text", json_text(j, "color"), INK_TEXT);
    r->colored = css_parse_color(json_text(j, "color"), (Color){0}, &r->color);
    r          = fact(v, "Ground", l->child->text, INK_TEXT);
    r->colored = css_parse_color(l->child->text, (Color){0}, &r->color);
    if (json_true(j, "unsure"))
        irow_note(&v->right, "A picture or a clear part lies behind: look for yourself", INK_WARN);
    arena_free(&a);
}

/**
 * Append the stops of the Tab key.
 * @param v (Inspect*)
 * @param stops (const Json*)
 * @return (void)
 */
static void stop_rows(Inspect* v, const Json* stops) {
    int n = 0;
    for (const Json* e = stops->child; e; e = e->next) {
        const Str name = json_text(e, "name");
        IRow* r        = irow_add(&v->right, IR_OWN, NULL, 0);
        r->id          = -inspect_int(e, "nodeId", 0);
        irow_text(r, arena_printf(&v->rows, "%d  ", ++n), INK_NAME);
        irow_text(r, arena_printf(&v->rows, STR_FMT "  ", STR_ARG(json_text(e, "role"))), INK_DIM);
        irow_text(r, name.n ? itext_line(&v->rows, name) : S("without a name"),
                  name.n ? INK_TEXT : INK_BAD);
        r->end = itext_line(&v->rows, json_text(e, "label"));
    }
    if (!n)
        irow_note(&v->right, "The Tab key finds nothing in this page", INK_DIM);
}

/**
 * Append the lines about what assistive technology hears.
 * @param v (Inspect*)
 * @return (void)
 */
static void access_rows(Inspect* v) {
    Arena a           = {0};
    const Json* j     = json_parse_most(&a, buf_str(&v->facts), 2000000);
    const Json* stops = json_get(j, "stops");
    if (stops) {
        stop_rows(v, stops);
        arena_free(&a);
        return;
    }
    const Json* l = json_get(j, "nodes");
    const Json* n = l ? l->child : NULL;
    if (!n)
        irow_note(&v->right, "Choose an element", INK_DIM);
    else if (json_true(n, "ignored"))
        irow_note(&v->right, "Assistive technology passes over this element", INK_WARN);
    else {
        const Str name  = json_text(json_get(n, "name"), "value"),
                  more  = json_text(json_get(n, "description"), "value"),
                  value = json_text(json_get(n, "value"), "value");
        fact(v, "Role", json_text(json_get(n, "role"), "value"), INK_TEXT);
        fact(v, "Name", name.n ? name : tr_text(S("none")), name.n ? INK_TEXT : INK_WARN);
        if (more.n)
            fact(v, "Description", more, INK_TEXT);
        if (value.n)
            fact(v, "Value", value, INK_TEXT);
        const Json* props = json_get(n, "properties");
        for (const Json* e = props ? props->child : NULL; e; e = e->next) {
            const Json* x = json_get(json_get(e, "value"), "value");
            IRow* r       = irow_add(&v->right, IR_NOTE, NULL, 1);
            irow_text(r, arena_str(&v->rows, json_text(e, "name")), INK_NAME);
            irow_text(r, S(": "), INK_DIM);
            irow_text(r, arena_str(&v->rows, x ? x->raw : S("")), INK_TEXT);
        }
    }
    if (n)
        contrast_rows(v);
    arena_free(&a);
}

/**
 * Make the lines of the view.
 * @param v (Inspect*)
 * @return (void)
 */
void ifacts_rows(Inspect* v) {
    if (v->sub[INSPECT_ELEMENTS] == IVIEW_BOX)
        box_rows(v);
    else if (v->sub[INSPECT_ELEMENTS] == IVIEW_LISTENERS)
        listener_rows(v);
    else
        access_rows(v);
}

/**
 * Do what a press on a line does: a stop of the Tab key is chosen, a listener shown.
 * @param v (Inspect*)
 * @param r (const IRow*)
 * @return (void)
 */
void ifacts_press(Inspect* v, const IRow* r) {
    if (r->kind == IR_OWN && r->id < 0)
        inspect_reveal(v, -r->id);
    else if (r->kind == IR_OWN && r->at)
        inspect_show_place(v, str_c(((const IScript*)r->at)->id), r->id - IFACT_LISTENER);
}
