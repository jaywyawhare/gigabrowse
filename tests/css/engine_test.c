#include "../test.h"
#include "css.h"
#include "css_props.h"

typedef struct T {
    Document* d;
    StyleEngine* se;
    Sheet* s;
    Str css;
} T;

/**
 * Build a styled document from html and css; the caller ends it with done().
 * @param html (const char*)
 * @param css (const char*)
 * @return (T)
 */
static T load(const char* html, const char* css) {
    T t = {.d = doc_new(true)};
    html_parse(t.d, str_c(html), true);
    t.se = style_engine_new(t.d, NULL, NULL);
    t.s  = sheet_parse_q(str_c(css), S("http://x.test/a.css"), ORIGIN_AUTHOR,
                         t.d->quirks == QUIRKS_YES);
    style_set_sheets(t.se, &t.d->n, &t.s, 1);
    style_update(t.se);
    return t;
}

/**
 * Free the engine, sheet and document of a test.
 * @param t (T*)
 * @return (void)
 */
static void done(T* t) {
    style_engine_free(t->se);
    sheet_unref(t->s);
    doc_free(t->d);
}

/**
 * Return the element with id s, or NULL.
 * @param t (T*)
 * @param s (const char*)
 * @return (Element*)
 */
static Element* id(T* t, const char* s) { return doc_by_id(t->d, atom(str_c(s))); }

static char out[4096];

/**
 * Return prop of a computed style, or "<none>"; valid until the next call.
 * @param se (StyleEngine*)
 * @param cs (ComputedStyle*)
 * @param prop (const char*)
 * @return (Str)
 */
static Str val_of(StyleEngine* se, ComputedStyle* cs, const char* prop) {
    Buf b = {0};
    if (!cs || !style_serialize(se, cs, str_c(prop), NULL, &b)) {
        buf_free(&b);
        return S("<none>");
    }
    size_t n = MIN(b.n, sizeof out - 1);
    if (n)
        memcpy(out, b.p, n);
    buf_free(&b);
    return (Str){out, n};
}

/**
 * Update styles and return the computed value of prop on element i.
 * @param t (T*)
 * @param i (const char*)
 * @param prop (const char*)
 * @return (Str)
 */
static Str get(T* t, const char* i, const char* prop) {
    style_update(t->se);
    return val_of(t->se, style_of(t->se, id(t, i)), prop);
}

/**
 * Update styles and return the computed value of prop on a pseudo-element of element i.
 * @param t (T*)
 * @param i (const char*)
 * @param pseudo (int)
 * @param prop (const char*)
 * @return (Str)
 */
static Str pget(T* t, const char* i, int pseudo, const char* prop) {
    style_update(t->se);
    return val_of(t->se, style_of_pseudo(t->se, id(t, i), pseudo), prop);
}

#define IS(i, prop, want) CHECK_STR(get(&t, i, prop), S(want))
#define PIS(i, ps, prop, want) CHECK_STR(pget(&t, i, ps, prop), S(want))
#define HTML "<!doctype html>"

/**
 * Check specificity, !important, inline style, inheritance and relative units.
 * @return (void)
 */
static void test_basic(void) {
    T t = load(
        HTML "<div id=a class='x y' style='color:blue; margin-left: 3px'><p id=b>t<span "
             "id=c></span></p></div>",
        "div { color: red; padding: 1em 2em; font-size: 20px } #a { width: calc(50% + 10px) } .x.y "
        "{ height: 10vw } p { color: inherit; margin: 0 auto !important } #b { margin: 5px }"
        "#a { margin-left: 9px } span { all: unset; color: green }");
    IS("a", "color", "rgb(0, 0, 255)");
    IS("a", "padding", "20px 40px");
    IS("a", "width", "calc(50% + 10px)");
    IS("a", "height", "128px");
    IS("a", "margin-left", "3px");
    IS("b", "color", "rgb(0, 0, 255)");
    IS("b", "margin", "0px auto");
    IS("b", "font-size", "20px");
    IS("b", "display", "block");
    IS("c", "color", "rgb(0, 128, 0)");
    IS("c", "display", "inline");
    done(&t);
}

/**
 * Check cascade layer order, its reversal for !important, and revert-layer.
 * @return (void)
 */
static void test_layers(void) {
    T t = load(
        HTML "<div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div>",
        "@layer one, two; @layer two { #a { color: red } } @layer one { #a#a { color: green } } "
        "@layer two { #b { color: red !important } } @layer one { div { color: green !important } "
        "} #b { color: blue !important }"
        "@layer one.x { #c { color: red } } @layer one { #c { color: green } } @layer two { #c { "
        "width: 5px } }"
        "@layer { #d { width: 1px } } #d { width: revert-layer } @layer { #e { width: 7px } } "
        "@layer { #e { width: revert-layer } }"
        "p { color: red }");
    IS("a", "color", "rgb(0, 128, 0)");
    IS("b", "color", "rgb(0, 128, 0)");
    IS("c", "color", "rgb(0, 128, 0)");
    IS("d", "width", "1px");
    IS("e", "width", "7px");
    done(&t);
}

/**
 * Check revert against the user agent sheet, presentational hints and custom properties.
 * @return (void)
 */
static void test_revert(void) {
    T t = load(
        HTML "<p id=a>x<b id=b>y</b><font id=f color=red>z</font></p><div id=v "
             "dir=rtl></div><ul><li id=l></ul>",
        "#a { display: inline; display: revert; margin-top: 3px } p { margin-block-start: revert } "
        "#a { margin-top: revert }"
        "b { font-weight: 300 } #b { font-weight: revert } #f { color: revert; --x: 1 } * { --x: 2 "
        "} #f { --x: revert-layer } #v { margin-inline-start: 4px; direction: revert }");
    IS("a", "display", "block");
    IS("a", "margin-top", "16px");
    IS("b", "font-weight", "700");
    IS("f", "color", "rgb(0, 0, 0)");
    IS("f", "--x", "2");
    IS("v", "margin-right", "4px");
    IS("v", "direction", "rtl");
    IS("l", "display", "list-item");
    done(&t);
}

/**
 * Check @scope limits, :scope and the choice of the nearest scope root.
 * @return (void)
 */
static void test_scope(void) {
    T t = load(
        HTML "<div class=light><p id=a>x</p><div class=dark><p id=b></p><div class=light><p "
             "id=c></p></div></div></div><div class=card><i id=i></i><div class=hole><i "
             "id=j></i></div></div>",
        "@scope (.light) { p { color: rgb(1,1,1) } } @scope (.dark) { p { color: rgb(2,2,2) } }"
        "@scope (.card) to (.hole) { i { color: green } :scope { width: 5px } } .card { width: 6px "
        "}");
    IS("a", "color", "rgb(1, 1, 1)");
    IS("b", "color", "rgb(2, 2, 2)");
    IS("c", "color", "rgb(1, 1, 1)");
    IS("i", "color", "rgb(0, 128, 0)");
    IS("j", "color", "rgb(0, 0, 0)");
    done(&t);
}

/**
 * Check nested rules, nested conditional rules and the order of later declarations.
 * @return (void)
 */
static void test_nesting(void) {
    T t = load(
        HTML "<div id=a class=p><b id=b class=q></b></div>",
        ".p { color: red; & .q { color: green; @media (width > 100px) { width: 7px } } &.p { "
        "height: 2px } color: blue }"
        "@media (width < 100px) { #a { height: 9px } } @supports (display: grid) and (not (foo: "
        "bar)) { #a { min-width: 4px } } @supports (foo: bar) { #a { min-width: 5px } }");
    IS("a", "color", "rgb(0, 0, 255)");
    IS("b", "color", "rgb(0, 128, 0)");
    IS("b", "width", "7px");
    IS("a", "height", "2px");
    IS("a", "min-width", "4px");
    done(&t);
}

/**
 * Check that deep nesting, where each level names its parent twice, takes no exponential time.
 * @return (void)
 */
static void test_nesting_bomb(void) {
    Buf css = {0};
    buf_puts(&css, S("p {"));
    for (int i = 0; i < 48; i++)
        buf_puts(&css, S("& &, & & {"));
    buf_puts(&css, S("color: red"));
    buf_putc(&css, 0);
    T t = load(HTML "<p id=a>x</p>", css.p);
    IS("a", "color", "rgb(0, 0, 0)");
    done(&t);
    buf_free(&css);
}

/**
 * Check var() with fallbacks and cycles, and registered custom properties.
 * @return (void)
 */
static void test_vars(void) {
    T t = load(
        HTML "<div id=a><p id=b></p><p id=c class=k></p></div>",
        "@property --len { syntax: '<length>'; inherits: false; initial-value: 3px }"
        "#a { --w: 10px; --c: var(--w); --cyc: var(--cyc2); --cyc2: var(--cyc); width: var(--w); "
        "height: var(--cyc, 4px); margin: var(--nope, 1px 2px); font-size: 10px; --len: 2em }"
        "#b { width: calc(var(--c) * 2); height: var(--len); padding: var(--w) 0; color: var(--w); "
        "background: var(--bad) }"
        "#c { --w: initial; width: var(--w, 1px); border: var(--none); --c: inherit; height: "
        "var(--c); --len: inherit; min-height: var(--len) }");
    IS("a", "width", "10px");
    IS("a", "height", "4px");
    IS("a", "margin", "1px 2px");
    IS("a", "--len", "20px");
    IS("b", "width", "20px");
    IS("b", "height", "3px");
    IS("b", "padding", "10px 0px");
    IS("b", "color", "rgb(0, 0, 0)");
    IS("c", "width", "1px");
    IS("c", "height", "10px");
    IS("c", "min-height", "20px");
    done(&t);
    t = load(HTML "<p id=a class=k></p><p id=b class=k style='font-size: 20px'></p><p id=c "
                  "class=k></p><div class=k><i id=d></i></div>",
             "@property --len { syntax: '<length>'; inherits: false; initial-value: 3px } "
             "@property --in { syntax: '<length>'; inherits: true; initial-value: 0px }"
             "body { font-size: 10px } .k { --len: 2em; --in: 3em; --w: var(--len); width: "
             "var(--len); min-width: var(--in) } #c { font-size: 30px } i { font-size: 7px; "
             "height: var(--len); min-height: var(--in) }");
    IS("a", "width", "20px");
    IS("b", "width", "40px");
    IS("c", "width", "60px");
    IS("c", "min-width", "90px");
    IS("a", "--len", "20px");
    IS("b", "--len", "40px");
    IS("d", "--len", "3px");
    IS("d", "min-height", "30px");
    done(&t);
}

/**
 * Many nested sets of variables, some of them big: the chain is merged from time to time.
 * @return (void)
 */
static void test_deep_vars(void) {
    Buf h = {0}, c = {0};
    for (int i = 0; i < 40; i++)
        buf_printf(&h, "<div id=n%d class=\"l%d\">", i, i);
    buf_puts(&c, S(".l0 {"));
    for (int i = 0; i < 300; i++)
        buf_printf(&c, "--big%d: %dpx;", i, i);
    buf_puts(&c, S("}"));
    for (int i = 1; i < 40; i++)
        buf_printf(&c, ".l%d { --big%d: %dpx; --own%d: %dpx; --last: %dpx }", i, i, 1000 + i, i, i,
                   i);
    buf_putc(&h, 0);
    buf_putc(&c, 0);
    T t = load(h.p, c.p);
    IS("n39", "--big0", "0px");
    IS("n39", "--big7", "1007px");
    IS("n6", "--big7", "7px");
    IS("n39", "--big299", "299px");
    IS("n39", "--own1", "1px");
    IS("n39", "--last", "39px");
    IS("n12", "--last", "12px");
    IS("n12", "--own13", "<none>");
    done(&t);
    buf_free(&h);
    buf_free(&c);
}

/**
 * Check attr() with units, types and fallbacks.
 * @return (void)
 */
static void test_attr(void) {
    T t = load(
        HTML "<div id=a data-w=12 data-c='rgb(1, 2, 3)' title=hey></div><div id=b data-w=20></div>",
        "div { width: attr(data-w px); color: attr(data-c type(<color>), blue); height: attr(nope "
        "type(<length>), 3px) } div::before { content: attr(title) '!' }");
    IS("a", "width", "12px");
    IS("b", "width", "20px");
    IS("a", "color", "rgb(1, 2, 3)");
    IS("b", "color", "rgb(0, 0, 255)");
    IS("a", "height", "3px");
    PIS("a", PSEUDO_BEFORE, "content", "\"hey\" \"!\"");
    done(&t);
}

/**
 * Check rules for attributes that begin with a long value, which have an index of their own.
 * @return (void)
 */
static void test_value_prefix(void) {
    T t = load(
        HTML "<a id=a href='https://ads.example/x'></a><a id=b href='https://ads.example'></a>"
             "<a id=c href='HTTPS://ads.example/x' rel='https://ads.example/x'></a>"
             "<a id=d href='https://ads.example/' title='https://ads.example/x'></a>",
        "a[href^='https://ads.example/'] { color: red }"
        "a[title][href^='https://ads.example/'], [title^='https://ads.example/'] { width: 1px }"
        "a[href^='https://ads.EXAMPLE/x' i] { height: 2px }"
        ":is(#b, [href^='https://ads.example/x']) { margin: 3px }"
        ":not([href^='https://ads.example/x']) { padding: 4px }"
        "a[href^='https://ads.example/x']::before { content: 'x' }");
    IS("a", "color", "rgb(255, 0, 0)");
    IS("b", "color", "rgb(0, 0, 238)");
    IS("c", "color", "rgb(0, 0, 238)");
    IS("d", "color", "rgb(255, 0, 0)");
    IS("a", "width", "auto");
    IS("c", "width", "auto");
    IS("d", "width", "1px");
    IS("a", "height", "2px");
    IS("c", "height", "2px");
    IS("d", "height", "auto");
    IS("a", "margin", "3px");
    IS("b", "margin", "3px");
    IS("d", "margin", "0px");
    IS("a", "padding", "0px");
    IS("d", "padding", "4px");
    PIS("a", PSEUDO_BEFORE, "content", "\"x\"");
    el_set(id(&t, "b"), A_href, S("https://ads.example/y"));
    el_set(id(&t, "a"), A_href, S("https://ads.example"));
    IS("b", "color", "rgb(255, 0, 0)");
    IS("a", "color", "rgb(0, 0, 238)");
    done(&t);
}

/**
 * Check rules that all share a class, which are filed under their other classes instead.
 * @return (void)
 */
static void test_crowded_class(void) {
    Buf c = {0};
    for (int i = 0; i < 300; i++)
        buf_printf(&c, ".all.n%d { left: %dpx } ", i, i);
    buf_puts(&c, S(".all { top: 1px } .all.n7.other { color: red } .all.all { right: 2px }"
                   ".all:is(.n7, .n9) { bottom: 3px } #w .all.n9 { width: 4px }"
                   ".all { &.n8 { height: 5px } } div.all.n299:hover { margin: 6px }"));
    T t = load(HTML "<div id=w><div id=a class='all n7'></div><div id=b class='n299 all'></div>"
                    "<div id=c class='n7'></div><div id=d class='all n9 other'></div>"
                    "<div id=e class='all n8'></div></div>",
               c.p);
    IS("a", "left", "7px");
    IS("a", "top", "1px");
    IS("a", "right", "2px");
    IS("a", "bottom", "3px");
    IS("a", "color", "rgb(0, 0, 0)");
    IS("b", "left", "299px");
    IS("b", "bottom", "auto");
    IS("c", "left", "auto");
    IS("c", "top", "auto");
    IS("d", "width", "4px");
    IS("d", "color", "rgb(0, 0, 0)");
    IS("e", "height", "5px");
    el_set(id(&t, "a"), A_class, S("other n7 all"));
    el_set(id(&t, "c"), A_class, S("n12 all"));
    el_set(id(&t, "b"), A_class, S("n299"));
    IS("a", "color", "rgb(255, 0, 0)");
    IS("c", "left", "12px");
    IS("b", "left", "auto");
    buf_free(&c);
    done(&t);
}

/**
 * A page's own rules style the track and the knob of a slider, over ours.
 * @return (void)
 */
static void test_slider_parts(void) {
    T t =
        load(HTML "<input id=r type=range><input id=o type=range>",
             "#r::-webkit-slider-runnable-track { height: 4px; background-color: blue } "
             "#r::-webkit-slider-thumb { -webkit-appearance: none; width: 24px; margin-top: -6px; "
             "background-color: red }");
    PIS("r", PSEUDO_SLIDER_TRACK, "height", "4px");
    PIS("r", PSEUDO_SLIDER_TRACK, "background-color", "rgb(0, 0, 255)");
    PIS("r", PSEUDO_SLIDER_THUMB, "appearance", "none");
    PIS("r", PSEUDO_SLIDER_THUMB, "width", "24px");
    PIS("r", PSEUDO_SLIDER_THUMB, "height", "16px");
    PIS("r", PSEUDO_SLIDER_THUMB, "margin-top", "-6px");
    PIS("r", PSEUDO_SLIDER_THUMB, "background-color", "rgb(255, 0, 0)");
    PIS("o", PSEUDO_SLIDER_THUMB, "appearance", "auto");
    PIS("o", PSEUDO_SLIDER_THUMB, "width", "16px");
    done(&t);
}

/**
 * Check pseudo-element styles and the properties that apply to each.
 * @return (void)
 */
static void test_pseudo(void) {
    T t = load(HTML "<div id=a><p id=p>x</p></div><ul><li id=l>x</ul><input id=i "
                    "placeholder=x><div id=f style='display:flex'></div>",
               "#a::before { content: 'x'; color: red } #a::after { content: none } #p::first-line "
               "{ color: green; width: 5px } li::marker { color: blue; width: 5px } #a::selection "
               "{ color: red }"
               "#i::placeholder { color: green } #f::before { content: ''; display: inline } "
               "#a:hover::after { content: 'h' }");
    PIS("a", PSEUDO_BEFORE, "color", "rgb(255, 0, 0)");
    PIS("a", PSEUDO_AFTER, "color", "<none>");
    PIS("p", PSEUDO_FIRST_LINE, "color", "rgb(0, 128, 0)");
    PIS("p", PSEUDO_FIRST_LINE, "width", "auto");
    PIS("p", PSEUDO_SELECTION, "color", "rgb(255, 0, 0)");
    PIS("p", PSEUDO_BEFORE, "color", "<none>");
    PIS("l", PSEUDO_MARKER, "color", "rgb(0, 0, 255)");
    PIS("l", PSEUDO_MARKER, "width", "auto");
    PIS("i", PSEUDO_PLACEHOLDER, "color", "rgb(0, 128, 0)");
    PIS("f", PSEUDO_BEFORE, "display", "block");
    el_set_state(id(&t, "a"), EL_HOVER, true);
    PIS("a", PSEUDO_AFTER, "content", "\"h\"");
    el_set_state(id(&t, "a"), EL_HOVER, false);
    PIS("a", PSEUDO_AFTER, "content", "<none>");
    done(&t);
}

/**
 * Check :host, ::slotted, ::part and the cascade across a shadow tree.
 * @return (void)
 */
static void test_shadow(void) {
    T t = load(HTML "<div id=h class=o><b id=s slot=n></b><i id=u></i></div>",
               ".o { color: red; width: 5px !important } #s { color: rgb(1,1,1); height: 1px } "
               "::part(pp) { color: rgb(9,9,9) } .in { color: red }");
    Element* h = id(&t, "h");
    Node* r    = shadow_attach(h, false);
    Node* f    = html_parse_fragment(
        t.d, h, S("<p id=q class=in part=pp></p><slot name=n id=sl></slot><p id=z class=in></p>"),
        true, false);
    node_append(r, f);
    Element *q = el_first_child(r), *z = (Element*)r->last;
    Sheet* s = sheet_parse(S(":host { color: green; height: 3px; width: 6px !important } :host(.o) "
                             "{ min-width: 2px } ::slotted(b) { color: rgb(2,2,2); height: 2px; "
                             "width: 3px } .in { color: rgb(3,3,3) } :host #z { width: 8px }"),
                           S(""), ORIGIN_AUTHOR);
    style_set_sheets(t.se, r, &s, 1);
    IS("h", "color", "rgb(255, 0, 0)");
    IS("h", "height", "3px");
    IS("h", "width", "6px");
    IS("h", "min-width", "2px");
    IS("s", "color", "rgb(1, 1, 1)");
    IS("s", "width", "3px");
    CHECK_STR(val_of(t.se, style_of(t.se, q), "color"), S("rgb(9, 9, 9)"));
    CHECK_STR(val_of(t.se, style_of(t.se, z), "color"), S("rgb(3, 3, 3)"));
    CHECK_STR(val_of(t.se, style_of(t.se, z), "width"), S("8px"));
    CHECK(id(&t, "u")->style == NULL);
    CHECK_STR(val_of(t.se, style_of(t.se, id(&t, "u")), "font-style"), S("italic"));
    el_set(h, A_class, S("other"));
    IS("h", "color", "rgb(0, 128, 0)");
    IS("h", "min-width", "auto");
    sheet_unref(s);
    done(&t);
}

/**
 * Change a ::part() rule of the document while the shadow tree has no sheets of its own.
 * @return (void)
 */
static void test_part_change(void) {
    static const char* const css[]  = {"::part(x) { color: rgb(1,1,1) }",
                                       "::part(x) { color: rgb(2,2,2) }", "p { color: red }"};
    static const char* const want[] = {"rgb(1, 1, 1)", "rgb(2, 2, 2)", "rgb(0, 0, 0)"};
    T t                             = load(HTML "<div id=h></div>", "");
    Node* r                         = shadow_attach(id(&t, "h"), false);
    Element* e                      = el_new(t.d, NS_HTML, T_div);
    el_set(e, A_part, S("x"));
    node_append(r, &e->n);
    for (size_t i = 0; i < ARRAY_LEN(css); i++) {
        Sheet* s = sheet_parse(str_c(css[i]), S(""), ORIGIN_AUTHOR);
        style_set_sheets(t.se, &t.d->n, &s, 1);
        style_update(t.se);
        CHECK_STR(val_of(t.se, style_of(t.se, e), "color"), str_c(want[i]));
        sheet_unref(s);
    }
    done(&t);
}

/**
 * Check the presentational attributes of HTML and SVG.
 * @return (void)
 */
static void test_hints(void) {
    T t = load("<body bgcolor=red text=#00ff00 link=blue><table id=t border=2 cellpadding=5 "
               "cellspacing=3 width=50% align=center><tr id=r valign=top><td id=d width=30 "
               "align=right bgcolor=chucknorris nowrap><th id=h></table>"
               "<font id=f size=+2 face='a, \"b c\"' color=navy>x</font><img id=i width=100 "
               "height=50 align=left border=1><a id=l href=x>q</a><p id=p align=center hidden><div "
               "id=x dir=auto>&#x5d0;</div><hr id=hr size=5 noshade>"
               "<svg id=svg width=20 height=10><g id=g transform='translate(1 2) rotate(30, 4 5)' "
               "fill=red stroke-width=2></g></svg><a-b id=un></a-b><noscript "
               "id=no2></noscript><noscript id=no></noscript>",
               "#i { width: 7px } td { padding-left: 1px } #no { display: block !important }");
    IS("un", "display", "inline");
    IS("no2", "display", "none");
    IS("no", "display", "none");
    t.d->scripting = false;
    el_set(id(&t, "no"), A_style, S("color: red"));
    IS("no", "display", "block");
    IS("t", "border-top-width", "2px");
    IS("t", "border-top-style", "outset");
    IS("t", "border-spacing", "3px");
    IS("t", "width", "50%");
    IS("t", "margin-left", "auto");
    IS("t", "font-size", "16px");
    IS("d", "vertical-align", "top");
    IS("d", "text-align", "-webkit-right");
    IS("d", "background-color", "rgb(192, 0, 0)");
    IS("d", "padding", "5px 5px 5px 1px");
    IS("d", "border-top-style", "inset");
    IS("d", "white-space", "nowrap");
    IS("h", "text-align", "center");
    IS("f", "font-size", "24px");
    IS("f", "color", "rgb(0, 0, 128)");
    IS("f", "font-family", "a, b c");
    IS("i", "width", "7px");
    IS("i", "float", "left");
    IS("i", "aspect-ratio", "auto 100 / 50");
    IS("i", "border-top-width", "1px");
    IS("l", "color", "rgb(0, 0, 255)");
    IS("p", "display", "none");
    IS("x", "direction", "rtl");
    IS("hr", "border-top-width", "2px");
    IS("svg", "width", "20px");
    IS("g", "fill", "rgb(255, 0, 0)");
    IS("g", "stroke-width", "2px");
    CHECK(style_of(t.se, id(&t, "g"))->ntransform == 4);
    el_set(id(&t, "t"), A_cellpadding, S("8"));
    IS("d", "padding-top", "8px");
    text_set(as_text(id(&t, "x")->n.first), S("abc"));
    IS("x", "direction", "ltr");
    done(&t);
}

/**
 * Replace a declaration by one that differs in what only its text or a layer without image tells.
 * @return (void)
 */
static void test_near_values(void) {
    static const char* const cases[][3] = {
        {"font-synthesis", "style", "oblique-only"},
        {"font-synthesis", "weight style", "weight oblique-only"},
        {"background-position-x", "1px, 2px", "1px, 3px"},
        {"background-position-y", "1px, 2px, 10px", "1px, 2px, calc(100% - 10px)"},
        {"background-size", "1px auto, 2px auto", "1px auto, 3px auto"},
        {"background-repeat", "repeat, no-repeat", "repeat, space"},
        {"mask-position", "1px 1px, 2px 2px", "1px 1px, 3px 2px"}};
    T t = load(HTML "<div id=a></div>", "");
    for (size_t i = 0; i < ARRAY_LEN(cases); i++)
        for (int k = 1; k <= 2; k++) {
            Buf b = {0};
            buf_printf(&b, "%s: %s", cases[i][0], cases[i][k]);
            el_set(id(&t, "a"), A_style, buf_str(&b));
            style_update(t.se);
            CHECK_STR(val_of(t.se, style_of(t.se, id(&t, "a")), cases[i][0]), str_c(cases[i][k]));
            buf_free(&b);
        }
    done(&t);
}

/**
 * Check the damage and the styles after class, tree and display changes.
 * @return (void)
 */
static void test_update(void) {
    T t =
        load(HTML "<div id=a><p id=b><span id=c></span></p><p id=d></p></div><div id=e></div><div "
                  "style='font-size: 3px'><p><i id=r style='width: 2rem'></i></p></div>",
             ".on { color: red } .on + #e { width: 5px } #a.w p { height: 3px } p:first-child { "
             "min-width: 1px } #e:has(> i) { height: 4px } .f { display: flex } .none { display: "
             "none } [hidden] { display: none }");
    CHECK(style_update(t.se) == DAMAGE_NONE);
    ComputedStyle* bs = style_of(t.se, id(&t, "b"));
    el_set(id(&t, "a"), A_class, S("on"));
    int d = style_update(t.se);
    CHECK(d & DAMAGE_PAINT && d & DAMAGE_LAYOUT && !(d & DAMAGE_TREE));
    IS("c", "color", "rgb(255, 0, 0)");
    IS("e", "width", "5px");
    CHECK(style_of(t.se, id(&t, "b")) != bs);
    el_set(id(&t, "a"), A_class, S("w"));
    IS("c", "color", "rgb(0, 0, 0)");
    IS("e", "width", "auto");
    IS("b", "height", "3px");
    IS("b", "min-width", "1px");
    Node* n = &el_new(t.d, NS_HTML, T_p)->n;
    node_insert(&id(&t, "a")->n, n, &id(&t, "b")->n);
    style_update(t.se);
    CHECK_STR(val_of(t.se, style_of(t.se, (Element*)n), "min-width"), S("1px"));
    IS("b", "min-width", "auto");
    node_remove(n);
    IS("b", "min-width", "1px");
    Node* i = &el_new(t.d, NS_HTML, T_i)->n;
    node_append(&id(&t, "e")->n, i);
    IS("e", "height", "4px");
    node_remove(i);
    IS("e", "height", "auto");
    el_set(id(&t, "b"), A_class, S("f"));
    IS("c", "display", "block");
    el_set(id(&t, "b"), A_class, S(""));
    IS("c", "display", "inline");
    el_set(id(&t, "a"), A_class, S("none"));
    CHECK(style_update(t.se) & DAMAGE_TREE);
    CHECK(id(&t, "c")->style == NULL);
    IS("c", "display", "inline");
    el_set(id(&t, "a"), A_class, S("w"));
    IS("c", "display", "inline");
    CHECK(id(&t, "c")->style != NULL);
    Element* e = id(&t, "e");
    decls_set(style_inline(t.se, e), S("width"), S("11px"), false);
    style_inline_changed(t.se, e);
    CHECK_STR(el_get(e, A_style), S("width: 11px;"));
    IS("e", "width", "11px");
    el_set(e, A_style, S("width: 12px"));
    IS("e", "width", "12px");
    el_remove_attr(e, A_style);
    IS("e", "width", "auto");
    decls_set(style_inline(t.se, doc_element(t.d)), S("font-size"), S("20px"), false);
    style_inline_changed(t.se, doc_element(t.d));
    IS("r", "width", "40px");
    el_set(id(&t, "b"), A_style, S("opacity: inherit"));
    IS("b", "max-width", "none");
    el_set(id(&t, "b"), A_style, S("max-width: inherit; opacity: inherit"));
    IS("b", "max-width", "none");
    el_set(id(&t, "a"), A_style, S("max-width: 7px"));
    IS("b", "max-width", "7px");
    el_remove_attr(id(&t, "a"), A_style);
    IS("b", "max-width", "none");
    el_set(id(&t, "b"), A_style, S("background-image: inherit"));
    IS("b", "background-image", "none");
    el_set(id(&t, "a"), A_style, S("background-image: url(x)"));
    CHECK(!str_eq(get(&t, "b", "background-image"), S("none")));
    el_remove_attr(id(&t, "a"), A_style);
    el_remove_attr(id(&t, "b"), A_style);
    const char* exc;
    CHECK(sheet_insert_rule(t.s, S("#e { width: 1px }"), 0, &exc) == 0);
    IS("e", "width", "1px");
    decls_set(rule_decls(sheet_rule(t.s, 0)), S("width"), S("2px"), false);
    IS("e", "width", "2px");
    CHECK(sheet_delete_rule(t.s, 0, &exc));
    IS("e", "width", "auto");
    done(&t);
}

/**
 * Check viewport units, media queries, color schemes and rem after the environment changes.
 * @return (void)
 */
static void test_env(void) {
    T t =
        load(HTML "<div id=a><p id=b></p></div>",
             "#a { width: 10vw; font-size: 2rem } @media (max-width: 500px) { #b { height: 1px } "
             "} :root { color-scheme: light dark } #b { color: light-dark(red, green) } @media "
             "(prefers-color-scheme: dark) { #a { height: 3px } }"
             "@media print { #a { height: 4px } } html.big { font-size: 20px } @media "
             "(prefers-contrast: no-preference) { #a { top: 1px } } @media (prefers-contrast) { "
             "#a { top: 2px } } @media (prefers-contrast: more) { #b { top: 3px } } @media "
             "(prefers-contrast: less) { #b { top: 4px } } @media (prefers-reduced-motion) { #a { "
             "left: 5px } }");
    IS("a", "top", "1px");
    IS("b", "top", "auto");
    IS("a", "left", "auto");
    IS("a", "width", "128px");
    IS("a", "font-size", "32px");
    IS("b", "height", "auto");
    MediaEnv m = {
        .width = 400, .height = 300, .dpr = 2, .hover = true, .fine_pointer = true, .page_zoom = 1};
    style_set_env(t.se, &m);
    IS("a", "width", "40px");
    IS("b", "height", "1px");
    IS("b", "color", "rgb(255, 0, 0)");
    m.dark = true;
    style_set_env(t.se, &m);
    IS("b", "color", "rgb(0, 128, 0)");
    IS("a", "height", "3px");
    m.more_contrast = m.reduced_motion = true;
    style_set_env(t.se, &m);
    IS("a", "top", "2px");
    IS("b", "top", "3px");
    IS("a", "left", "5px");
    el_set(doc_element(t.d), A_class, S("big"));
    IS("a", "font-size", "40px");
    done(&t);
}

/**
 * Check that the text size the user wants applies once to what is given in absolute units and in
 * rem, and to nothing that is not text.
 * @return (void)
 */
static void test_text_scale(void) {
    T t = load(HTML "<div id=a><p id=b><i id=c></i></p><p id=d></p><p id=e></p></div>",
               "#a { font-size: 10px; width: 100px; line-height: 20px } #b { font-size: 2em } "
               "#c { font-size: 1rem; line-height: 1.5 } #d { font-size: medium; width: 10rem } "
               "#e { font: inherit; margin: 0 1em }");
    MediaEnv m = {.width = 800, .height = 600, .dpr = 1, .page_zoom = 1, .text_scale = 1.5f};
    style_set_env(t.se, &m);
    IS("a", "font-size", "15px");
    IS("a", "line-height", "30px");
    IS("a", "width", "100px");
    IS("b", "font-size", "30px");
    IS("c", "font-size", "24px");
    IS("d", "font-size", "24px");
    IS("d", "width", "240px");
    IS("e", "font-size", "15px");
    IS("e", "margin-left", "15px");
    m.text_scale = 0;
    style_set_env(t.se, &m);
    IS("a", "font-size", "10px");
    IS("a", "line-height", "20px");
    IS("d", "font-size", "16px");
    done(&t);
}

static f32 cw = 300;

/**
 * Report a container of variable width and height 50 (StyleHooks.container_size).
 * @param ud (void*)
 * @param e (Element*)
 * @param w (f32*)
 * @param h (f32*)
 * @return (bool)
 */
static bool size_of(void* ud, Element* e, f32* w, f32* h) {
    UNUSED(ud);
    UNUSED(e);
    *w = cw;
    *h = 50;
    return true;
}

/**
 * Check container size and style queries, and restyling when a container is resized.
 * @return (void)
 */
static void test_container(void) {
    T t = {.d = doc_new(true)};
    html_parse(t.d, S(HTML "<div id=a><p id=b></p><div id=n><i id=c></i></div></div>"), true);
    t.se = style_engine_new(t.d, NULL, &(StyleHooks){.container_size = size_of});
    t.s  = sheet_parse(
        S("#a { container: box / inline-size; --t: dark } @container box (width >= 300px) { #b { "
          "width: 1px } } @container (height > 1px) { #b { width: 2px } } @container (min-width: "
          "200px) and (max-width: 299px) { #b { height: 7px } }"
          "#c { width: 10cqw; } @container style(--t: dark) { #c { height: 5px } } @container nope "
          "(width > 1px) { #c { height: 6px } }"),
        S(""), ORIGIN_AUTHOR);
    style_set_sheets(t.se, &t.d->n, &t.s, 1);
    IS("b", "width", "1px");
    IS("c", "width", "30px");
    IS("c", "height", "5px");
    CHECK(!style_containers_changed(t.se));
    cw = 250;
    CHECK(style_containers_changed(t.se));
    IS("b", "width", "auto");
    IS("b", "height", "7px");
    IS("c", "width", "25px");
    done(&t);
}

/**
 * Check that an imported sheet lands in its cascade layer.
 * @return (void)
 */
static void test_import(void) {
    T t = load(HTML "<div id=a></div>", "@layer base; @import 'b.css' layer(base) screen; @import "
                                        "url(c.css) print; #a { color: red }");
    Str url, media;
    CHECK(sheet_next_import(t.s, 0, &url, &media));
    CHECK_STR(url, S("http://x.test/b.css"));
    Sheet* k = sheet_parse(S("#a { color: green; width: 3px }"), url, ORIGIN_AUTHOR);
    sheet_set_import(t.s, 0, k);
    sheet_unref(k);
    IS("a", "color", "rgb(255, 0, 0)");
    IS("a", "width", "3px");
    done(&t);
}

/**
 * Check @font-face descriptors and that a face matches by its normalized family name.
 * @return (void)
 */
static void test_faces(void) {
    Document* d = doc_new(true);
    html_parse(d, S("<p>"), true);
    FontSet* fs     = fontset_new();
    StyleEngine* se = style_engine_new(d, fs, NULL);
    Sheet* s =
        sheet_parse(S("@font-face { font-family: X; src: local('Foo Bar'), url(a.woff2) "
                      "format('woff2'), url(b.eot) format('embedded-opentype'); font-weight: 100 "
                      "900; font-display: swap; unicode-range: U+0-FF, U+131 }"
                      "@font-face { font-family: Y } @font-face { src: url(x) }"),
                    S("http://h.test/css/m.css"), ORIGIN_AUTHOR);
    style_set_sheets(se, &d->n, &s, 1);
    int n;
    const FontFaceReq* f = style_font_faces(se, &n);
    CHECK(n == 1);
    if (n == 1) {
        CHECK(f->n == 2 && f->is_local[0] && !f->is_local[1]);
        CHECK_STR(f->urls[0], S("Foo Bar"));
        CHECK_STR(f->urls[1], S("http://h.test/css/a.woff2"));
        CHECK_STR(f->display, S("swap"));
    }
    Sheet* s2 =
        sheet_parse(S("@font-face { font-family: Two  Words; src: local(Foo Bar), url(a.woff2) }"),
                    S("http://h.test/"), ORIGIN_AUTHOR);
    style_set_sheets(se, &d->n, &s2, 1);
    f = style_font_faces(se, &n);
    CHECK(n == 1);
    u32 id;
    CHECK(fontset_match(fs,
                        &(FontDesc){.families  = &(Atom){ATOM("Two Words")},
                                    .nfamilies = 1,
                                    .size      = 16,
                                    .weight    = 400,
                                    .stretch   = 100},
                        'a', &id, 1) == 1 &&
          n && id == f->id);
    if (n)
        CHECK_STR(f->urls[0], S("Foo Bar"));
    sheet_unref(s2);
    style_update(se);
    style_engine_free(se);
    sheet_unref(s);
    fontset_free(fs);
    doc_free(d);
}

/**
 * Check user agent styles of form controls, dialog, details and nested lists.
 * @return (void)
 */
static void test_controls(void) {
    T t =
        load(HTML "<input id=a><input id=b type=checkbox><button id=c>x</button><select "
                  "id=d></select><textarea id=e></textarea><dialog id=g open></dialog><details "
                  "id=h><summary id=i></summary><p id=j></details><ul><li><ul id=k><li></ul></ul>",
             "");
    IS("a", "border-top-width", "2px");
    IS("a", "border-top-style", "inset");
    IS("a", "font-size", "13.3333px");
    IS("a", "color", "rgb(0, 0, 0)");
    IS("a", "background-color", "rgb(255, 255, 255)");
    IS("a", "display", "inline-block");
    IS("b", "width", "auto");
    IS("c", "background-color", "rgb(239, 239, 239)");
    IS("c", "text-align", "center");
    IS("d", "border-top-width", "1px");
    IS("e", "white-space", "pre-wrap");
    IS("g", "position", "absolute");
    IS("i", "display", "list-item");
    IS("j", "display", "none");
    el_set(id(&t, "h"), A_open, S(""));
    IS("j", "display", "block");
    IS("k", "list-style-type", "circle");
    IS("k", "margin-top", "0px");
    done(&t);
}

/**
 * Test the cascade, shadow trees, presentational hints and incremental updates.
 * @return (int)
 */
int main(void) {
    test_basic();
    test_layers();
    test_revert();
    test_scope();
    test_nesting();
    test_nesting_bomb();
    test_vars();
    test_deep_vars();
    test_attr();
    test_value_prefix();
    test_crowded_class();
    test_pseudo();
    test_slider_parts();
    test_shadow();
    test_part_change();
    test_hints();
    test_near_values();
    test_update();
    test_env();
    test_text_scale();
    test_container();
    test_import();
    test_faces();
    test_controls();
    TEST_DONE();
}
