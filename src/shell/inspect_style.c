#include "inspect_style.h"
#include "css.h"
#include "words.h"
#include <stdlib.h>

enum { TAKEN_MAX = 2000, MEANT_MAX = 200, MEANT_LONG = 24 };

typedef enum { ISTYLE_STATE = 100, ISTYLE_CLASS = 200, ISTYLE_NEW_CLASS = 201 } IStyleLine;

static const char* const states[ISTATES] = {"hover",         "active",       "focus",
                                            "focus-visible", "focus-within", "visited"};

static const char* const passed_on[] = {"color",        "cursor",        "direction",
                                        "font",         "hyphens",       "letter-spacing",
                                        "line-height",  "list-style",    "orphans",
                                        "quotes",       "tab-size",      "text-align",
                                        "text-indent",  "text-shadow",   "text-transform",
                                        "text-wrap",    "visibility",    "white-space",
                                        "widows",       "word-",         "writing-mode",
                                        "--",           "overflow-wrap", "caret-color",
                                        "accent-color", "color-scheme",  "pointer-events",
                                        "user-select",  "-webkit-font"};

/**
 * Tell whether a property is passed on to what is in an element.
 * @param name (Str)
 * @return (bool)
 */
static bool passes(Str name) {
    for (size_t i = 0; i < ARRAY_LEN(passed_on); i++)
        if (str_starts(name, str_c(passed_on[i])))
            return true;
    return false;
}

typedef struct Taken {
    VEC(Str) names, vital;
} Taken;

/**
 * Tell whether a property is set by one of a list: itself, or a short form of it.
 * @param l (const Str*)
 * @param n (size_t)
 * @param name (Str)
 * @return (bool)
 */
static bool is_taken(const Str* l, size_t n, Str name) {
    for (size_t i = 0; i < n; i++)
        if (str_eq(l[i], name) || (name.n > l[i].n && str_starts(name, l[i]) &&
                                   name.p[l[i].n] == '-' && !str_starts(name, S("--"))))
            return true;
    return false;
}

/**
 * Return a style as what a row is about.
 * @param v (Inspect*)
 * @param style (const Json*) a CSSStyle
 * @return (IStyle)
 */
static IStyle style_at(Inspect* v, const Json* style) {
    const Json* r = json_get(style, "range");
    return (IStyle){.selector = S(""),
                    .sheet    = arena_str(&v->rows, json_text(style, "styleSheetId")),
                    .line     = inspect_int(r, "startLine", 0),
                    .col      = inspect_int(r, "startColumn", 0),
                    .text     = arena_str(&v->rows, json_text(style, "cssText"))};
}

/**
 * Find the first color in a value.
 * @param value (Str)
 * @param out (Color*)
 * @return (Str) in value; empty: there is none
 */
static Str color_in(Str value, Color* out) {
    size_t from = 0;
    int depth   = 0;
    for (size_t i = 0; i <= value.n; i++) {
        const char c = i < value.n ? value.p[i] : ' ';
        depth += c == '(' ? 1 : c == ')' ? -1 : 0;
        if (depth > 0 || (c != ' ' && c != ',' && c != ';'))
            continue;
        const Str one = str_trim(str_sub(value, from, i));
        from          = i + 1;
        if (one.n > 2 && css_parse_color(one, (Color){0, 0, 0, 1}, out))
            return one;
    }
    return S("");
}

/**
 * Say what a value means: its variables filled in, and its color.
 * @param v (Inspect*)
 * @param r (IRow*) a line with a declaration
 * @param one (IStyle*)
 * @param value (Str) in the text of the style
 * @return (void)
 */
static void explain(Inspect* v, IRow* r, IStyle* one, Str value) {
    const char* meant = map_get(&v->meant, value);
    one->color        = color_in(value, &r->color);
    r->colored        = one->color.n > 0;
    if (!meant)
        return;
    r->end = itext_line(&v->rows, str_c(meant));
    if (!r->colored)
        r->colored = color_in(r->end, &r->color).n > 0;
    if (r->colored && r->end.n > MEANT_LONG)
        r->end = S("");
}

/**
 * Append the lines of a style.
 * @param v (Inspect*)
 * @param of (const IStyle*)
 * @param props (const Json*) its cssProperties, which begin with those of the text
 * @param t (Taken*)
 * @param from_above (bool) only what is passed on
 * @return (void)
 */
static void style_rows(Inspect* v, const IStyle* of, const Json* props, Taken* t, bool from_above) {
    Str text = of->text;
    DevDecl d;
    const Json* e = props ? props->child : NULL;
    for (; dev_decl(&text, &d); e = e ? e->next : NULL)
        if (!from_above || passes(d.name)) {
            const Str name = d.name, value = d.value;
            const bool vital = str_ends(value, S("!important"));
            const bool gone  = d.off || (e && !json_true(e, "parsedOk")) ||
                               is_taken(t->vital.p, t->vital.n, name) ||
                               (!vital && is_taken(t->names.p, t->names.n, name));
            IStyle* one      = arena_alloc(&v->rows, sizeof *one);
            *one             = *of;
            one->one         = d.all;
            one->off         = d.off;
            IRow* r          = irow_add(&v->right, of->sheet.n ? IR_STYLE : IR_NOTE, one, 1);
            if (of->sheet.n)
                r->box = !d.off;
            irow_text(r, name, gone ? INK_DIM : INK_NAME);
            irow_text(r, S(": "), INK_DIM);
            irow_text(r, value, gone ? INK_DIM : INK_TEXT);
            for (int i = 0; i < r->nruns; i++)
                r->run[i].struck = gone;
            if (!gone)
                explain(v, r, one, value);
            if (!gone && t->names.n < TAKEN_MAX)
                vec_push(&t->names, name);
            if (!gone && vital)
                vec_push(&t->vital, name);
        }
}

/**
 * Tell whether a style has something that is passed on.
 * @param style (const Json*)
 * @return (bool)
 */
static bool any_passes(const Json* style) {
    Str text = json_text(style, "cssText");
    DevDecl d;
    while (dev_decl(&text, &d))
        if (!d.off && passes(d.name))
            return true;
    return false;
}

/**
 * Say at the right of a rule in which file and line it is.
 * @param v (Inspect*)
 * @param r (IRow*)
 * @param of (const IStyle*)
 * @return (void)
 */
static void name_place(Inspect* v, IRow* r, const IStyle* of) {
    const IScript* s =
        of->sheet.n && of->sel_line >= 0
            ? inspect_script(v, arena_printf(&v->rows, "css" STR_FMT, STR_ARG(of->sheet)))
            : NULL;
    if (!s)
        return;
    r->link = true;
    r->end =
        arena_printf(&v->rows, STR_FMT ":%d",
                     STR_ARG(s->inside ? S("<style>") : str_cut(itext_name(str_c(s->url)), 40)),
                     of->sel_line + 1);
}

/**
 * Append the rules of a list, the strongest first.
 * @param v (Inspect*)
 * @param list (const Json*) RuleMatches, the weakest first
 * @param t (Taken*)
 * @param above (Str) the element they are passed on from, or empty
 * @return (void)
 */
static void rule_rows(Inspect* v, const Json* list, Taken* t, Str above) {
    VEC(const Json*) all = {0};
    for (const Json* e = list ? list->child : NULL; e; e = e->next)
        vec_push(&all, json_get(e, "rule"));
    while (all.n) {
        const Json* rule  = vec_pop(&all);
        const Json* st    = json_get(rule, "style");
        const Json* m     = json_get(rule, "media");
        const Json* sheet = json_get(st, "styleSheetId");
        if ((!json_text(st, "cssText").n && !sheet) || (above.n && !any_passes(st)))
            continue;
        const bool own = str_eq(json_text(rule, "origin"), S("user-agent"));
        IStyle* of     = arena_alloc(&v->rows, sizeof *of);
        *of            = style_at(v, st);
        IRow* r        = irow_add(&v->right, of->sheet.n ? IR_STYLE : IR_HEAD, of, 0);
        Str sel        = json_text(json_get(rule, "selectorList"), "text");
        irow_text(r, own ? S("Browser default") : arena_str(&v->rows, sel),
                  own ? INK_DIM : INK_TEXT);
        const Json* list_ = json_get(json_get(rule, "selectorList"), "selectors");
        const Json* at    = json_get(list_ ? list_->child : NULL, "range");
        of->selector      = arena_str(&v->rows, sel);
        of->sel_line      = inspect_int(at, "startLine", -1);
        of->sel_col       = inspect_int(at, "startColumn", 0);
        if (above.n)
            irow_text(r, arena_printf(&v->rows, tr("  from " STR_FMT), STR_ARG(above)), INK_DIM);
        else if (m && m->child)
            irow_text(
                r,
                arena_printf(&v->rows, "  @media " STR_FMT, STR_ARG(json_text(m->child, "text"))),
                INK_DIM);
        r->top = true;
        name_place(v, r, of);
        style_rows(v, of, json_get(st, "cssProperties"), t, above.n > 0);
    }
    vec_free(&all);
}

/**
 * Append the switches for states and classes of the chosen element.
 * @param v (Inspect*)
 * @return (void)
 */
static void switch_rows(Inspect* v) {
    IList* l = &v->right;
    for (int i = 0; v->states && i < (int)ARRAY_LEN(states); i++) {
        IRow* r  = irow_add(l, IR_OWN, NULL, 0);
        r->id    = ISTYLE_STATE + i;
        r->boxed = true;
        r->box   = v->chosen && v->chosen->forced >> i & 1;
        irow_text(r, arena_printf(&v->rows, ":%s", states[i]), INK_TEXT);
    }
    const INode* n = v->chosen;
    for (size_t k = 0; v->classes && n && k + 1 < n->attrs.n; k += 2) {
        Str all = strcmp(n->attrs.p[k], "class") ? S("") : str_trim(str_c(n->attrs.p[k + 1]));
        while (all.n) {
            size_t end = 0;
            while (end < all.n && all.p[end] != ' ' && all.p[end] != '\n' && all.p[end] != '\t')
                end++;
            IRow* r  = irow_add(l, IR_OWN, NULL, 0);
            r->id    = ISTYLE_CLASS;
            r->boxed = true;
            r->box   = 1;
            irow_text(r, str_sub(all, 0, end), INK_TEXT);
            all = str_trim(str_sub(all, end, all.n));
        }
    }
    for (size_t i = 0; v->classes && i < v->dropped.n; i++) {
        IRow* r  = irow_add(l, IR_OWN, NULL, 0);
        r->id    = ISTYLE_CLASS;
        r->boxed = true;
        r->box   = 0;
        irow_text(r, str_c(v->dropped.p[i]), INK_DIM);
    }
    if (v->classes) {
        IRow* r = irow_note(l, "New class", INK_NAME);
        r->kind = IR_OWN;
        r->id   = ISTYLE_NEW_CLASS;
    }
}

/**
 * Make the lines about the styles of the chosen node.
 * @param v (Inspect*)
 * @return (void)
 */
static void styles_rows(Inspect* v) {
    Arena a       = {0};
    Taken t       = {0};
    const Json* j = json_parse_most(&a, buf_str(&v->styles), 2000000);
    if (!j) {
        irow_note(&v->right, "Choose an element to see its styles", INK_DIM);
        arena_free(&a);
        return;
    }
    switch_rows(v);
    IStyle* own = arena_alloc(&v->rows, sizeof *own);
    *own        = style_at(v, json_get(j, "inlineStyle"));
    IRow* head  = irow_add(&v->right, IR_STYLE, own, 0);
    head->top   = true;
    irow_text(head, S("element.style"), INK_TEXT);
    style_rows(v, own, json_get(json_get(j, "inlineStyle"), "cssProperties"), &t, false);
    IRow* more  = irow_add(&v->right, IR_RULE, NULL, 0);
    more->plain = more->top = true;
    irow_text(more, S("New rule"), INK_NAME);
    rule_rows(v, json_get(j, "matchedCSSRules"), &t, S(""));
    const Json* ps = json_get(j, "pseudoElements");
    for (const Json* e = ps ? ps->child : NULL; e; e = e->next) {
        Taken its = {0};
        rule_rows(v, json_get(e, "matches"), &its, S(""));
        vec_free(&its.names);
        vec_free(&its.vital);
    }
    const Json* up  = json_get(j, "inherited");
    const INode* at = v->chosen ? v->chosen->up : NULL;
    for (const Json* e = up ? up->child : NULL; e; e = e->next, at = at ? at->up : NULL) {
        while (at && at->type != NODE_ELEMENT)
            at = at->up;
        rule_rows(v, json_get(e, "matchedCSSRules"), &t,
                  at ? str_c(at->name) : tr_text(S("parent")));
    }
    vec_free(&t.names);
    vec_free(&t.vital);
    arena_free(&a);
}

/**
 * Make the lines about the computed values of the chosen node, those that the filter fits.
 * @param v (Inspect*)
 * @return (void)
 */
static void computed_rows(Inspect* v) {
    Arena a       = {0};
    const Json* j = json_get(json_parse_most(&a, buf_str(&v->computed), 2000000), "computedStyle");
    for (const Json* e = j ? j->child : NULL; e; e = e->next)
        if (itext_has(json_text(e, "name"), buf_str(&v->filter.text))) {
            IRow* r = irow_add(&v->right, IR_NOTE, NULL, 0);
            irow_text(r, arena_str(&v->rows, json_text(e, "name")), INK_NAME);
            irow_text(r, S(": "), INK_DIM);
            irow_text(r, arena_str(&v->rows, json_text(e, "value")), INK_TEXT);
        }
    if (!v->right.rows.n)
        irow_note(&v->right, j ? "No property has this in its name" : "Choose an element", INK_DIM);
    arena_free(&a);
}

/**
 * Note which style is changed, and what stays around the part that is.
 * @param v (Inspect*)
 * @param s (const IStyle*)
 * @param from (size_t) in its text
 * @param to (size_t)
 * @return (void)
 */
static void take_part(Inspect* v, const IStyle* s, size_t from, size_t to) {
    set_z(&v->sheet, s->sheet);
    v->sheet_line = s->line;
    v->sheet_col  = s->col;
    set_z(&v->before, str_sub(s->text, 0, from));
    set_z(&v->after, str_sub(s->text, to, s->text.n));
}

/**
 * Open the field with a declaration, or an empty one that adds one to a rule.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param s (const IStyle*)
 * @return (void)
 */
static void edit_style(Win* w, Inspect* v, const IStyle* s) {
    if (s->one.n) {
        const size_t at = (size_t)(s->one.p - s->text.p);
        Str one         = s->off ? str_trim(str_sub(s->one, 2, s->one.n - 2)) : s->one;
        one             = str_ends(one, S(";")) ? str_sub(one, 0, one.n - 1) : one;
        take_part(v, s, at, at + s->one.n);
        inspect_edit_text(w, v, "style", one, false);
        return;
    }
    size_t end = s->text.n;
    while (end && strchr(" \n\t\r", s->text.p[end - 1]))
        end--;
    take_part(v, s, end, end);
    Buf b       = {0};
    size_t last = end;
    while (last && s->text.p[last - 1] != '\n')
        last--;
    size_t in_ = last;
    while (in_ < end && (s->text.p[in_] == ' ' || s->text.p[in_] == '\t'))
        in_++;
    buf_puts(&b, str_c(v->before));
    if (end && s->text.p[end - 1] != ';' && s->text.p[end - 1] != '/')
        buf_putc(&b, ';');
    if (last)
        buf_putc(&b, '\n');
    buf_puts(&b, last ? str_sub(s->text, last, in_) : end ? S(" ") : S(""));
    set_z(&v->before, buf_str(&b));
    buf_free(&b);
    inspect_edit_text(w, v, "style", S(""), false);
}

/**
 * Open the field with the selector of a rule.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param s (const IStyle*)
 * @return (void)
 */
static void edit_selector(Win* w, Inspect* v, const IStyle* s) {
    set_z(&v->sheet, s->sheet);
    v->sheet_line = s->sel_line;
    v->sheet_col  = s->sel_col;
    inspect_edit_text(w, v, "selector", s->selector, false);
}

/**
 * Tell whether a text is one name that needs no escapes in a selector.
 * @param s (Str)
 * @return (bool)
 */
static bool is_plain_name(Str s) {
    bool letters = false;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        letters |= ch_alpha(c);
        if (!ch_alpha(c) && c != '_' && (!letters || (!ch_digit(c) && c != '-')))
            return false;
    }
    return letters;
}

/**
 * Open the field with the beginning of a rule for the chosen element.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void edit_rule(Win* w, Inspect* v) {
    const INode* n = v->chosen;
    Buf b          = {0};
    if (!n || n->type != NODE_ELEMENT)
        return;
    for (size_t i = 0; i + 1 < n->attrs.n && !b.n; i += 2) {
        const Str value = str_trim(str_c(n->attrs.p[i + 1]));
        const bool id = !strcmp(n->attrs.p[i], "id"), class = !strcmp(n->attrs.p[i], "class");
        if ((!id && !class) || !value.n || !is_plain_name(value))
            continue;
        buf_printf(&b, "%c" STR_FMT, id ? '#' : '.', STR_ARG(value));
    }
    if (!b.n)
        buf_puts(&b, str_c(n->name));
    buf_puts(&b, S(" { "));
    inspect_edit_text(w, v, "rule", buf_str(&b), false);
    buf_free(&b);
}

/**
 * Give a style another text.
 * @param v (Inspect*)
 * @param sheet (const char*)
 * @param line (int)
 * @param col (int)
 * @param text (Str)
 * @param again (bool) it belongs to the change before: both are taken back at once
 * @return (void)
 */
static void restyle(Inspect* v, const char* sheet, int line, int col, Str text, bool again) {
    inspect_ask(v, "CSS.setStyleTexts",
                "{'again':%b,'edits':[{'styleSheetId':%z,'range':{'startLine':%d,'startColumn':%d,"
                "'endLine':%d,'endColumn':%d},'text':%s}]}",
                again, sheet, line, col, line, col, text);
    v->restyle = v->stale = true;
}

/**
 * Switch a declaration off, by putting it into a comment, or on again.
 * @param v (Inspect*)
 * @param s (const IStyle*)
 * @return (void)
 */
static void switch_style(Inspect* v, const IStyle* s) {
    const size_t at = (size_t)(s->one.p - s->text.p);
    Buf b           = {0};
    buf_puts(&b, str_sub(s->text, 0, at));
    if (s->off) {
        const Str in_ = str_trim(str_sub(s->one, 2, s->one.n - 2));
        buf_printf(&b, STR_FMT "%s", STR_ARG(in_), str_ends(in_, S(";")) ? "" : ";");
    } else
        buf_printf(&b, "/* " STR_FMT " */", STR_ARG(s->one));
    buf_puts(&b, str_sub(s->text, at + s->one.n, s->text.n));
    char* const sheet = str_dupz(s->sheet);
    restyle(v, sheet, s->line, s->col, buf_str(&b), false);
    free(sheet);
    buf_free(&b);
}

/**
 * Add the rule that was typed.
 * @param v (Inspect*)
 * @param text (Str)
 * @return (bool) false: it is none
 */
static bool add_rule(Inspect* v, Str text) {
    const Json* r = inspect_ask(v, "CSS.createStyleSheet", "{'nodeId':%d}", v->chosen->id);
    if (!r)
        return false;
    char* const sheet = str_dupz(json_text(r, "styleSheetId"));
    r = inspect_ask(v, "CSS.addRule", "{'styleSheetId':%z,'ruleText':%s}", sheet, text);
    free(sheet);
    return r != NULL;
}

/**
 * Put a text into the style that take_part has noted.
 * @param v (Inspect*)
 * @param text (Str) empty: the declaration goes
 * @return (void)
 */
static void put_part(Inspect* v, Str text) {
    Buf b           = {0};
    const Str after = str_c(v->after);
    if (!text.n && !str_trim(str_c(v->before)).n && !after.n)
        return;
    buf_puts(&b, str_c(v->before));
    buf_puts(&b, text);
    if (text.n && !str_ends(text, S(";")) && !str_starts(str_trim(after), S(";")))
        buf_putc(&b, ';');
    buf_puts(&b, after);
    restyle(v, v->sheet, v->sheet_line, v->sheet_col, buf_str(&b), false);
    buf_free(&b);
}

/**
 * Take a color from the chooser.
 * @param v (Inspect*)
 * @param color (Str)
 * @param again (bool)
 * @return (void)
 */
static void color_chosen(Inspect* v, Str color, bool again) {
    Buf b = {0};
    buf_printf(&b, "%s" STR_FMT "%s", v->before, STR_ARG(color), v->after);
    restyle(v, v->sheet, v->sheet_line, v->sheet_col, buf_str(&b), again);
    buf_free(&b);
}

/**
 * Open the chooser for the color of a declaration.
 * @param v (Inspect*)
 * @param s (const IStyle*)
 * @return (void)
 */
static void choose_color(Inspect* v, const IStyle* s) {
    const size_t at = (size_t)(s->color.p - s->text.p);
    take_part(v, s, at, at + s->color.n);
    ipick_open(v, (Rect){v->pressed.x, v->pressed.y - 8, 12, 16}, s->color, color_chosen);
}

/**
 * Give the chosen element a class, or take one from it.
 * @param v (Inspect*)
 * @param name (Str)
 * @param on (bool)
 * @return (void)
 */
static void switch_class(Inspect* v, Str name, bool on) {
    const INode* n = v->chosen;
    Buf b          = {0};
    char* const z  = str_dupz(str_trim(name));
    name           = str_c(z);
    for (size_t k = 0; n && k + 1 < n->attrs.n; k += 2) {
        Str all = strcmp(n->attrs.p[k], "class") ? S("") : str_trim(str_c(n->attrs.p[k + 1]));
        while (all.n) {
            size_t end = 0;
            while (end < all.n && !strchr(" \n\t", all.p[end]))
                end++;
            if (!str_eq(str_sub(all, 0, end), name))
                buf_printf(&b, "%s" STR_FMT, b.n ? " " : "", (int)end, all.p);
            all = str_trim(str_sub(all, end, all.n));
        }
    }
    for (size_t i = v->dropped.n; i-- > 0;)
        if (str_eq(str_c(v->dropped.p[i]), name)) {
            free(v->dropped.p[i]);
            vec_remove(&v->dropped, i);
        }
    if (on && name.n)
        buf_printf(&b, "%s" STR_FMT, b.n ? " " : "", STR_ARG(name));
    else if (name.n)
        vec_push(&v->dropped, str_dupz(name));
    if (n && name.n)
        inspect_ask(v, "DOM.setAttributeValue", "{'nodeId':%d,'name':'class','value':%s}", n->id,
                    buf_str(&b));
    v->restyle = v->stale = true;
    free(z);
    buf_free(&b);
}

/**
 * Force a state on the chosen element, or let it be as it is.
 * @param v (Inspect*)
 * @param i (int) in states
 * @return (void)
 */
static void switch_state(Inspect* v, int i) {
    Buf b = {0};
    if (!v->chosen)
        return;
    v->chosen->forced ^= 1u << i;
    for (int k = 0; k < (int)ARRAY_LEN(states); k++)
        if (v->chosen->forced >> k & 1)
            dev_put(&b, "%r%z", b.n ? S(",") : S(""), states[k]);
    inspect_ask(v, "CSS.forcePseudoState", "{'nodeId':%d,'forcedPseudoClasses':[%r]}",
                v->chosen->id, buf_str(&b));
    v->restyle = v->stale = true;
    buf_free(&b);
}

/**
 * Make the change of a style or a rule that was typed.
 * @param v (Inspect*)
 * @param text (Str)
 * @return (bool) false: something is wrong with it
 */
bool istyle_done(Inspect* v, Str text) {
    text = str_trim(text);
    if (!strcmp(v->editing, "style"))
        put_part(v, text);
    else if (!strcmp(v->editing, "class"))
        switch_class(v, text, true);
    else if (!strcmp(v->editing, "selector")) {
        if (!inspect_ask(v, "CSS.setRuleSelector",
                         "{'styleSheetId':%z,'range':{'startLine':%d,'startColumn':%d},"
                         "'selector':%s}",
                         v->sheet, v->sheet_line, v->sheet_col, text))
            return false;
    } else if (!add_rule(v, text))
        return false;
    v->restyle = v->stale = true;
    return true;
}

/**
 * Note the values with variables in them that are in a style.
 * @param style (const Json*)
 * @param out (Buf*) a list of them as JSON
 * @param l (Map*) those that are in it
 * @return (void)
 */
static void gather_values(const Json* style, Buf* out, Map* l) {
    Str text = json_text(style, "cssText");
    DevDecl d;
    while (dev_decl(&text, &d))
        if (!d.off && str_find(d.value, S("var(")) >= 0 && l->n < MEANT_MAX &&
            !map_has(l, d.value)) {
            dev_put(out, "%r%s", l->n ? S(",") : S(""), d.value);
            map_set(l, d.value, NULL);
        }
}

/**
 * Ask what the values with variables stand for that the styles have.
 * @param v (Inspect*)
 * @param node (int)
 * @return (void)
 */
static void look_up_values(Inspect* v, int node) {
    Arena a = {0}, given = {0};
    Buf b         = {0};
    Map l         = {0};
    const Json* j = json_parse_most(&a, buf_str(&v->styles), 2000000);
    istyle_forget_values(v);
    buf_putc(&b, '[');
    gather_values(json_get(j, "inlineStyle"), &b, &l);
    const Json* own = json_get(j, "matchedCSSRules");
    for (const Json* e = own ? own->child : NULL; e; e = e->next)
        gather_values(json_get(json_get(e, "rule"), "style"), &b, &l);
    buf_putc(&b, ']');
    const Json* r =
        l.n ? inspect_ask(v, "CSS.resolveValues", "{'nodeId':%d,'values':%r}", node, buf_str(&b))
            : NULL;
    const Json *to = json_get(r, "results"), *from = json_parse(&given, buf_str(&b));
    from = from ? from->child : NULL;
    for (const Json* e = to ? to->child : NULL; e && from; e = e->next, from = from->next)
        map_set(&v->meant, from->text, str_dupz(e->text));
    map_free(&l);
    buf_free(&b);
    arena_free(&a);
    arena_free(&given);
}

/**
 * Forget what values stand for.
 * @param v (Inspect*)
 * @return (void)
 */
void istyle_forget_values(Inspect* v) {
    for (size_t i = 0; i < v->meant.cap; i++)
        if (v->meant.ents[i].used)
            free(v->meant.ents[i].val);
    map_free(&v->meant);
}

/**
 * Ask for the styles of the chosen node, those that the view shows.
 * @param v (Inspect*)
 * @return (void)
 */
void istyle_look(Inspect* v) {
    const bool all = v->sub[INSPECT_ELEMENTS] == 1;
    const INode* n = v->chosen && v->chosen->type == NODE_ELEMENT ? v->chosen : NULL;
    v->restyle     = false;
    v->stale       = true;
    v->styles.n = v->computed.n = 0;
    if (n && inspect_want(v, all ? "CSS.getComputedStyleForNode" : "CSS.getMatchedStylesForNode",
                          "{'nodeId':%d}", n->id))
        buf_puts(all ? &v->computed : &v->styles, buf_str(&v->got));
    if (!all && n)
        look_up_values(v, n->id);
}

/**
 * Make the lines about the chosen node.
 * @param v (Inspect*)
 * @return (void)
 */
void istyle_rows(Inspect* v) {
    if (v->sub[INSPECT_ELEMENTS] == 1)
        computed_rows(v);
    else
        styles_rows(v);
}

/**
 * Do what a press on a line does.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (const IRow*)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
void istyle_press(Win* w, Inspect* v, const IRow* r, IPart on, int clicks) {
    const IStyle* s = r->at;
    if (r->kind == IR_RULE)
        edit_rule(w, v);
    else if (r->kind == IR_OWN && r->id == ISTYLE_CLASS)
        switch_class(v, r->run[0].s, !r->box);
    else if (r->kind == IR_OWN && r->id == ISTYLE_NEW_CLASS)
        inspect_edit_text(w, v, "class", S(""), false);
    else if (r->kind == IR_OWN)
        switch_state(v, r->id - ISTYLE_STATE);
    else if (r->kind != IR_STYLE)
        return;
    else if (on == ION_END)
        inspect_show_place(v, arena_printf(&v->rows, "css" STR_FMT, STR_ARG(s->sheet)),
                           s->sel_line);
    else if (on == ION_BOX)
        switch_style(v, s);
    else if (on == ION_COLOR && s->color.n)
        choose_color(v, s);
    else if (clicks == 2 && !s->one.n && s->selector.n && s->sel_line >= 0)
        edit_selector(w, v, s);
    else
        edit_style(w, v, s);
}
