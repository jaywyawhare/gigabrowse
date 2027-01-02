#include "../test.h"
#include "../../src/css/css_int.h"

static Document* doc;
static StyleEngine* se;
static Element* el;
static char out[8192];

/**
 * Copy a buffer into the shared output array, free it, and return the copy (cut at 8 KB).
 * @param b (Buf*)
 * @return (Str)
 */
static Str keep(Buf* b) {
    size_t n = MIN(b->n, sizeof out);
    if (n)
        memcpy(out, b->p, n);
    buf_free(b);
    return (Str){out, n};
}

/**
 * Return the computed value of prop on the test element, or "<none>"; valid until the next call.
 * @param prop (const char*)
 * @return (Str)
 */
static Str computed(const char* prop) {
    Buf b = {0};
    if (!style_serialize(se, style_of(se, el), str_c(prop), NULL, &b))
        buf_puts(&b, S("<none>"));
    return keep(&b);
}

static const char* const rows[][3] = {
    {"width", "2em", "40px"},
    {"width", "1in", "96px"},
    {"width", "calc(1em + 2px * 3)", "26px"},
    {"width", "min(10%, 3px)", "min(10%, 3px)"},
    {"width", "clamp(1px, 5px, 3px)", "3px"},
    {"width", "round(up, 11px, 5px)", "15px"},
    {"width", "calc(10px * sin(90deg))", "10px"},
    {"width", "calc(1px * pow(2, 3))", "8px"},
    {"width", "mod(18px, 5px)", "3px"},
    {"width", "hypot(3px, 4px)", "5px"},
    {"width", "abs(-3px)", "3px"},
    {"width", "fit-content", "fit-content"},
    {"width", "calc(50% - 10px)", "calc(50% - 10px)"},
    {"width", "calc(-10px)", "0px"},
    {"width", "50vmin", "360px"},
    {"width", "1rem", "16px"},
    {"margin-left", "auto", "auto"},
    {"margin", "1px 2px 3px", "1px 2px 3px"},
    {"inset", "0 auto", "0px auto"},
    {"padding", "1em 5%", "20px 5%"},
    {"border", "thick double red", "5px double rgb(255, 0, 0)"},
    {"border-radius", "1px 2px / 3px", "1px 2px / 3px"},
    {"border-width", "thin", "0px"},
    {"outline", "auto", "3px auto rgb(1, 2, 3)"},
    {"color", "red", "rgb(255, 0, 0)"},
    {"color", "rgb(1 2 3 / 50%)", "rgba(1, 2, 3, 0.5)"},
    {"color", "hsl(120 100% 50%)", "rgb(0, 255, 0)"},
    {"color", "color-mix(in srgb, red, blue)", "color(srgb 0.5 0 0.5)"},
    {"color", "oklch(0.5 0.1 20)", "oklch(0.5 0.1 20)"},
    {"color", "color(display-p3 1 0 0)", "color(display-p3 1 0 0)"},
    {"color", "rgb(from red g r b)", "color(srgb 0 1 0)"},
    {"color", "currentcolor", "rgb(1, 2, 3)"},
    {"text-emphasis", "none", "none rgb(1, 2, 3)"},
    {"text-emphasis-position", "auto", "auto"},
    {"color", "transparent", "rgba(0, 0, 0, 0)"},
    {"color", "light-dark(red, blue)", "rgb(255, 0, 0)"},
    {"color", "alpha(from red / sibling-index())", "color(srgb 1 0 0)"},
    {"color", "#abcd", "rgba(170, 187, 204, 0.867)"},
    {"background-color", "currentcolor", "rgb(1, 2, 3)"},
    {"border-top-color", "currentcolor", "rgb(1, 2, 3)"},
    {"font-size", "larger", "24px"},
    {"font-size", "x-large", "24px"},
    {"font-size", "150%", "30px"},
    {"font-weight", "bolder", "700"},
    {"font-weight", "350", "350"},
    {"font-family", "'A B', serif", "A B, serif"},
    {"font", "italic bold 10px/2 a, b", "italic 700 10px / 20px a, b"},
    {"font-stretch", "condensed", "75%"},
    {"font-style", "oblique 20deg", "oblique 20deg"},
    {"line-height", "1.5", "30px"},
    {"line-height", "normal", "normal"},
    {"line-height", "2em", "40px"},
    {"letter-spacing", "0.1em", "2px"},
    {"letter-spacing", "normal", "normal"},
    {"text-transform", "uppercase", "uppercase"},
    {"text-indent", "2em", "40px"},
    {"white-space", "pre", "pre"},
    {"white-space", "nowrap", "nowrap"},
    {"text-align", "center", "center"},
    {"text-shadow", "1px 2px red, 0 0 3px", "rgb(255, 0, 0) 1px 2px 0px, rgb(1, 2, 3) 0px 0px 3px"},
    {"text-decoration", "underline dotted", "underline dotted"},
    {"text-overflow", "ellipsis", "ellipsis"},
    {"tab-size", "4", "4"},
    {"overflow-wrap", "anywhere", "anywhere"},
    {"display", "inline-flex", "inline-flex"},
    {"display", "block flow-root", "flow-root"},
    {"display", "none", "none"},
    {"position", "sticky", "sticky"},
    {"float", "left", "left"},
    {"z-index", "3", "3"},
    {"opacity", "50%", "0.5"},
    {"opacity", "3", "1"},
    {"visibility", "hidden", "hidden"},
    {"overflow", "hidden", "hidden"},
    {"overflow-x", "scroll", "scroll"},
    {"box-sizing", "border-box", "border-box"},
    {"aspect-ratio", "16/9", "16 / 9"},
    {"object-fit", "cover", "cover"},
    {"object-position", "right 10px top 0", "calc(100% - 10px) 0px"},
    {"vertical-align", "middle", "middle"},
    {"box-shadow", "inset 0 0 1em 2px red", "rgb(255, 0, 0) 0px 0px 20px 2px inset"},
    {"background-image", "url(a.png)", "url(\"http://h.test/a.png\")"},
    {"background-image", "url(\"\")", "url(\"\")"},
    {"background-image", "linear-gradient(to right, red, blue 50%)",
     "linear-gradient(to right, rgb(255, 0, 0), rgb(0, 0, 255) 50%)"},
    {"background-position", "right 1em bottom 10%", "calc(100% - 20px) 90%"},
    {"background-size", "cover, 1em", "cover, 20px auto"},
    {"background-repeat", "no-repeat", "no-repeat"},
    {"background-clip", "text", "text"},
    {"transform", "translate(1em, 0)", "matrix(1, 0, 0, 1, 20, 0)"},
    {"transform", "rotate(90deg)", "matrix(0, 1, -1, 0, 0, 0)"},
    {"transform", "scale(2) translateX(3px)", "matrix(2, 0, 0, 2, 6, 0)"},
    {"rotate", "45deg", "45deg"},
    {"scale", "2", "2"},
    {"translate", "1em", "20px"},
    {"transform-origin", "0 0", "0px 0px"},
    {"filter", "blur(1em) opacity(50%)", "blur(20px) opacity(0.5)"},
    {"clip-path", "circle(1em)", "circle(20px)"},
    {"clip-path", "inset(1em round 2px)", "inset(20px round 2px)"},
    {"mix-blend-mode", "multiply", "multiply"},
    {"mask-image", "none", "none"},
    {"flex", "1", "1 1 0%"},
    {"flex", "none", "0 0 auto"},
    {"flex-flow", "column wrap", "column wrap"},
    {"align-items", "center", "center"},
    {"justify-content", "space-between", "space-between"},
    {"gap", "1em 2px", "20px 2px"},
    {"order", "-1", "-1"},
    {"grid-template-columns", "1fr minmax(1em, auto) repeat(2, [a] 10%)",
     "1fr minmax(20px, auto) repeat(2, [a] 10%)"},
    {"grid-template-areas", "'a a' '. b'", "\"a a\" \". b\""},
    {"grid-row", "1 / span 2", "1 / span 2"},
    {"grid-auto-flow", "column dense", "column dense"},
    {"list-style-type", "square", "square"},
    {"content", "normal", "normal"},
    {"quotes", "'<' '>'", "\"<\" \">\""},
    {"counter-increment", "a b 2", "a 1 b 2"},
    {"counter-reset", "reversed(a) b reversed(c) 3", "reversed(a) b 0 reversed(c) 3"},
    {"cursor", "pointer", "pointer"},
    {"user-select", "none", "none"},
    {"pointer-events", "none", "none"},
    {"columns", "2 1em", "20px 2"},
    {"column-rule", "1px solid red", "1px solid rgb(255, 0, 0)"},
    {"table-layout", "fixed", "fixed"},
    {"border-collapse", "collapse", "collapse"},
    {"border-spacing", "1em", "20px"},
    {"transition", "color 1s ease-in .5s", "color 1s ease-in 0.5s"},
    {"transition-property", "none", "none"},
    {"animation-name", "a, b", "a, b"},
    {"animation-duration", "1s, 200ms", "1s, 0.2s"},
    {"fill", "none", "none"},
    {"fill", "url(#a) red", "url(\"#a\") rgb(255, 0, 0)"},
    {"stroke-width", "2", "2px"},
    {"stroke-dasharray", "1 2%", "1px, 2%"},
    {"will-change", "transform", "transform"},
    {"contain", "strict", "strict"},
    {"margin-inline-start", "3px", "3px"},
    {"block-size", "7px", "7px"},
    {"border-inline-end-width", "3px", "0px"},
    {"writing-mode", "vertical-rl", "vertical-rl"},
    {"container", "a / size", "a / size"},
    {"scroll-snap-type", "x mandatory", "x mandatory"},
    {"touch-action", "pan-x", "pan-x"},
    {"text-size-adjust", "auto", "auto"},
    {"accent-color", "red", "rgb(255, 0, 0)"},
    {"color-scheme", "dark light", "dark light"},
    {"-webkit-line-clamp", "3", "3"},
    {"shape-outside", "circle(1em)", "circle(20px)"},
};

/**
 * Changes that show on screen without the property having a ComputedStyle field of its own, or that
 * cannot show.
 * @param p (const char*)
 * @return (bool)
 */
static bool no_damage_ok(const char* p) {
    return !strncmp(p, "animation", 9) || !strncmp(p, "transition", 10) ||
           !strcmp(p, "will-change") || !strcmp(p, "cursor") || !strncmp(p, "scroll-snap", 11) ||
           !strcmp(p, "touch-action") || !strcmp(p, "pointer-events") ||
           !strcmp(p, "user-select") || !strcmp(p, "text-size-adjust");
}

/**
 * Check each row of the value table, and that a changed value reports damage.
 * @return (void)
 */
static void test_values(void) {
    for (size_t i = 0; i < ARRAY_LEN(rows); i++) {
        Decls* d = style_inline(se, el);
        decls_set_text(d, S(""));
        style_inline_changed(se, el);
        style_update(se);
        char was_buf[512];
        Str w = computed(rows[i][0]), was = {was_buf, MIN(w.n, sizeof was_buf)};
        memcpy(was_buf, w.p, was.n);
        bool ok = decls_set(d, str_c(rows[i][0]), str_c(rows[i][1]), false);
        style_inline_changed(se, el);
        int dmg = style_update(se);
        Str got = ok ? computed(rows[i][0]) : S("<invalid>");
        if (!str_eq(got, str_c(rows[i][2])))
            fprintf(stderr, "%s: %s\n", rows[i][0], rows[i][1]);
        CHECK_STR(got, str_c(rows[i][2]));
        if (!str_eq(was, got) && !dmg && !no_damage_ok(rows[i][0])) {
            fprintf(stderr, "no damage for %s: %s\n", rows[i][0], rows[i][1]);
            CHECK(false);
        }
    }
}

/**
 * Check that the initial value of every longhand serializes to text that parses again.
 * @return (void)
 */
static void test_all_props(void) {
    decls_set_text(style_inline(se, el), S("all: initial"));
    style_inline_changed(se, el);
    style_update(se);
    const ComputedStyle* a = style_of(se, el);
    int bad                = 0;
    for (int p = 0; p < PROP_LONGHANDS; p++) {
        Buf b = {0};
        if (!style_put_prop(a, p, NULL, &b) || !b.n ||
            !css_supports(css_prop_name(p), buf_str(&b))) {
            fprintf(stderr, "initial %s: {" STR_FMT "}\n", css_prop_name(p).p,
                    STR_ARG(buf_str(&b)));
            bad++;
        }
        buf_free(&b);
    }
    CHECK(!bad);
    printf("%d longhands (%d flow-relative), %d shorthands\n", PROP_LONGHANDS,
           PROP_LONGHANDS - PROP_FIRST_LOGICAL, PROP_COUNT - PROP_LONGHANDS);
}

/**
 * Check media queries against one fixed environment, and their edge cases.
 * @return (void)
 */
static void test_media(void) {
    MediaEnv m = {
        .width = 800, .height = 600, .dpr = 2, .hover = true, .fine_pointer = true, .page_zoom = 1};

    static const struct {
        const char* q;
        bool yes;
    } q[] = {{"", true},
             {"all", true},
             {"screen", true},
             {"print", false},
             {"not print", true},
             {"(min-width: 800px)", true},
             {"(max-width: 799px)", false},
             {"(width >= 50em)", true},
             {"(400px < width <= 800px)", true},
             {"(width > 800px)", false},
             {"screen and (orientation: landscape)", true},
             {"(orientation: portrait), (hover)", true},
             {"not (hover)", false},
             {"(resolution: 2dppx)", true},
             {"(min-resolution: 192dpi)", true},
             {"(-webkit-min-device-pixel-ratio: 1.5)", true},
             {"(prefers-color-scheme: light)", true},
             {"(prefers-reduced-motion)", false},
             {"(pointer: fine) and (any-hover: hover)", true},
             {"(aspect-ratio: 4/3)", true},
             {"(min-width: 1px) or (max-width: 0)", true},
             {"(foo: bar)", false},
             {"not (foo: bar)", false},
             {"only screen and (min-width: 10px)", true},
             {"tv, screen", true},
             {"(width: calc(400px * 2))", true},
             {"&bad", false}};

    for (size_t i = 0; i < ARRAY_LEN(q); i++) {
        bool r = media_matches(str_c(q[i].q), &m);
        if (r != q[i].yes)
            fprintf(stderr, "media %s\n", q[i].q);
        CHECK(r == q[i].yes);
    }
}

/**
 * Check parsing, serializing and editing a declaration block.
 * @return (void)
 */
static void test_blocks(void) {
    Decls* d = decls_parse(S("margin: 1px; margin-left: 2px !important; color: red; color: nope; "
                             "background: url(x) red; --A: { a: b } ; width: var(--x)"),
                           S("http://b.test/c/"));
    Buf b    = {0};
    decls_text(d, &b);
    CHECK_STR(
        keep(&b),
        S("margin-top: 1px; margin-right: 1px; margin-bottom: 1px; margin-left: 2px !important; "
          "color: red; background: url(\"x\") red; --A: { a: b }; width: var(--x);"));
    CHECK(decls_important(d, S("margin-left")));
    decls_get(d, S("margin"), &b);
    CHECK(!b.n);
    CHECK(decls_set(d, S("margin-left"), S("1px"), false));
    decls_get(d, S("margin"), &b);
    CHECK_STR(keep(&b), S("1px"));
    CHECK(!decls_set(d, S("width"), S("bogus"), false));
    u32 was = decls_version(d);
    CHECK(decls_set(d, S("color"), S("RED"), false) && decls_version(d) == was);
    CHECK(decls_set(d, S("margin"), S("1px"), false) && decls_version(d) == was);
    CHECK(decls_set(d, S("color"), S("red"), true) && decls_version(d) != was);
    CHECK(decls_set(d, S("margin-inline-start"), S("9px"), false));
    was = decls_version(d);
    CHECK(decls_set(d, S("margin-left"), S("1px"), false) && decls_version(d) != was);
    CHECK_STR(decls_name(d, decls_count(d) - 1), S("margin-left"));
    CHECK(decls_set(d, S("padding"), S("var(--x)"), false));
    CHECK(decls_set(d, S("padding-top"), S("1px"), false));
    CHECK(decls_set(d, S("padding"), S("var(--x)"), false));
    decls_get(d, S("padding"), &b);
    CHECK_STR(keep(&b), S("var(--x)"));
    CHECK(decls_set(d, S("color"), S("rgb(255, 0, 0)"), true));
    decls_get(d, S("color"), &b);
    CHECK_STR(keep(&b), S("rgb(255, 0, 0)"));
    CHECK(decls_remove(d, S("background")));
    decls_get(d, S("background-color"), &b);
    CHECK(!b.n);
    decls_free(d);
}

/**
 * Check values that depend on other properties, and what ::marker accepts.
 * @return (void)
 */
static void test_adjusted(void) {
    CHECK(!css_supports(S("counter-set"), S("reversed(a)")) &&
          !css_supports(S("counter-reset"), S("reversed(none)")));
    Decls* d = style_inline(se, el);
    decls_set_text(d, S("display: inline; writing-mode: vertical-rl"));
    style_inline_changed(se, el);
    style_update(se);
    CHECK_STR(computed("display"), S("inline-block"));
    decls_set_text(d, S("display: inline; writing-mode: horizontal-tb"));
    style_inline_changed(se, el);
    style_update(se);
    CHECK_STR(computed("display"), S("inline"));
    decls_set_text(d, S("--p: 7px; padding-inline: var(--p); margin-block: 1px var(--p); "
                        "direction: rtl; border-inline-start: var(--p) solid"));
    style_inline_changed(se, el);
    style_update(se);
    CHECK_STR(computed("padding-left"), S("7px"));
    CHECK_STR(computed("padding-inline-end"), S("7px"));
    CHECK_STR(computed("padding-top"), S("0px"));
    CHECK_STR(computed("margin-bottom"), S("7px"));
    CHECK_STR(computed("margin-top"), S("1px"));
    CHECK_STR(computed("border-right-width"), S("7px"));
    CHECK_STR(computed("border-left-width"), S("0px"));
    Sheet* s = sheet_parse(S("#t { display: list-item } #t::marker { text-indent: 3px; quotes: "
                             "none; counter-increment: a 2; margin-left: 4px; width: 5px }"),
                           S(""), ORIGIN_AUTHOR);
    style_set_sheets(se, &doc->n, &s, 1);
    decls_set_text(d, S(""));
    style_inline_changed(se, el);
    style_update(se);
    const ComputedStyle* m = style_of_pseudo(se, el, PSEUDO_MARKER);
    CHECK(m && m->text_indent.v == 0);
    CHECK(m && m->margin[SIDE_LEFT].v == 0);
    CHECK(m && m->width.kind == LEN_AUTO);
    Buf b = {0};
    if (m)
        style_put_prop(m, PROP_counter_increment, NULL, &b);
    CHECK_STR(keep(&b), S("a 2"));
    style_set_sheets(se, &doc->n, NULL, 0);
    sheet_unref(s);
}

/**
 * Set the test element's inline style and check the computed value of one property.
 * @param style (const char*)
 * @param prop (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void set_and_check(const char* style, const char* prop, const char* want) {
    decls_set_text(style_inline(se, el), str_c(style));
    style_inline_changed(se, el);
    style_update(se);
    Str got = computed(prop);
    if (!str_eq(got, str_c(want)))
        printf("%s: %s is %.*s\n", style, prop, (int)got.n, got.p);
    CHECK_STR(got, str_c(want));
}

/**
 * Check the size of text in monospace, 13px by default: also where the size is a part of a size
 * that no length was given for, here or further out, and after such a length comes.
 * @return (void)
 */
static void test_monospace(void) {
    static const char* const t[][3] = {
        {"20px", "inherit", "20px"},   {"20px", "0.5em", "10px"},     {"medium", "inherit", "13px"},
        {"medium", "1em", "13px"},     {"medium", "200%", "26px"},    {"medium", "large", "16px"},
        {"150%", "inherit", "19.5px"}, {"calc(16px)", "1em", "16px"}, {"100%", "inherit", "13px"},
        {"16px", "inherit", "16px"},   {"16px", "medium", "13px"},    {"medium", "16px", "16px"}};
    Element* up = (Element*)el->n.parent;
    Buf b       = {0};
    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        b.n = 0;
        buf_printf(&b, "font-size: %s", t[i][0]);
        decls_set_text(style_inline(se, up), buf_str(&b));
        style_inline_changed(se, up);
        style_update(se);
        b.n = 0;
        buf_printf(&b, "font-family: monospace; font-size: %s%c", t[i][1], 0);
        set_and_check(b.p, "font-size", t[i][2]);
    }
    buf_free(&b);
    decls_set_text(style_inline(se, up), S("font-size: 20px; color: rgb(1,2,3)"));
    style_inline_changed(se, up);
}

/**
 * Check values from css-grid-3, css-flexbox-2, css-align-3 and css-sizing-4.
 * @return (void)
 */
static void test_boxes(void) {
    set_and_check("display: grid-lanes", "display", "grid-lanes");
    set_and_check("display: inline grid-lanes", "display", "inline-grid-lanes");
    set_and_check("grid-lanes-direction: row fill-reverse", "grid-lanes-direction",
                  "row fill-reverse");
    set_and_check("fit-tolerance: infinite", "fit-tolerance", "infinite");
    set_and_check("flex-flow: balance wrap column", "flex-wrap", "balance");
    set_and_check("flex-flow: balance wrap column", "flex-direction", "column");
    set_and_check("flex-wrap: balance wrap-reverse", "flex-wrap", "wrap-reverse balance");
    set_and_check("flex-wrap: nowrap balance", "flex-wrap", "nowrap");
    set_and_check("flex-line-count: 3", "flex-line-count", "3");
    set_and_check("flex-line-count: 0", "flex-line-count", "1");
    set_and_check("align-items: unsafe flex-end", "align-items", "unsafe flow-end");
    set_and_check("justify-self: safe normal", "justify-self", "safe normal");
    set_and_check("max-width: stretch(calc(10% + 4px))", "max-width", "stretch(calc(10% + 4px))");
    set_and_check("max-height: stretch", "max-height", "stretch");
    set_and_check("min-size: 5px 7px", "min-height", "7px");
    set_and_check("background-image: conic-gradient(in oklch, red, blue)", "background-repeat",
                  "repeat");
    CHECK(style_of(se, el)->bg[0].img.angle == 0);
    decls_set_text(style_inline(se, el), S(""));
    style_inline_changed(se, el);
    style_update(se);
}

/**
 * Check that one longhand of a list of animations or transitions can be inherited by itself.
 * @return (void)
 */
static void test_inherited_lists(void) {
    Element* up = as_el(el->n.parent);
    decls_set_text(style_inline(se, up), S("animation:a 3s linear infinite;transition:left 2s"));
    style_inline_changed(se, up);
    static const char half[] = "animation-duration:inherit;transition-duration:inherit;"
                               "transition-property:top";
    set_and_check(half, "animation-duration", "3s");
    set_and_check(half, "animation-name", "none");
    set_and_check(half, "animation-iteration-count", "1");
    set_and_check(half, "transition-duration", "2s");
    set_and_check(half, "transition-property", "top");
    set_and_check("animation:inherit", "animation-name", "a");
    set_and_check("animation-name:inherit;animation-delay:1s", "animation-delay", "1s");
    set_and_check("animation-name:inherit;animation-delay:1s", "animation-duration", "0s");
    decls_set_text(style_inline(se, up), S(""));
    style_inline_changed(se, up);
    set_and_check("", "animation-name", "none");
}

/**
 * Check the helper parsers: colors, lengths, fonts, transforms, supports, anonymous styles.
 * @return (void)
 */
static void test_small(void) {
    Color c;
    CHECK(css_parse_color(S("rebeccapurple"), (Color){0}, &c));
    css_serialize_color(c, &(Buf){0});
    CHECK(css_parse_legacy_color(S("chucknorris"), &c));
    CHECK(!css_parse_legacy_color(S("transparent"), &c));
    f32 px;
    CHECK(css_parse_length(S("1.5em"), 10, &px) && px == 15);
    CHECK(!css_parse_length(S("5%"), 10, &px));
    ComputedStyle* f;
    CHECK(css_parse_font_shorthand(S("bold 12px/3 Foo, sans-serif"), NULL, &f));
    CHECK(f->font_size == 12 && f->font_weight == 700 && f->nfamilies == 2 &&
          f->families[0] == ATOM("Foo"));
    style_unref(f);
    CHECK(!css_parse_font_shorthand(S("12px"), NULL, &f));
    Mat m;
    CHECK(css_parse_transform(S("translate(3px, 4px) scale(2)"), &m));
    CHECK(css_supports(S("display"), S("grid")) &&
          !css_supports(S("display"), S("grid !important")) &&
          !css_supports(S("displ"), S("grid")));
    CHECK(css_supports_condition(S("(display: grid) and selector(a > b)")) &&
          !css_supports_condition(S("(a: b)")) && css_supports_condition(S("not nobody(a b)")) &&
          !css_supports_condition(S("(nobody())")));
    ComputedStyle* an = style_anonymous(style_of(se, el), DISP_BLOCK);
    CHECK(an->display == DISP_BLOCK && an->margin[0].kind == LEN_PX && an->margin[0].v == 0);
    style_unref(an);
    ComputedStyle dark = *style_of(se, el);
    dark.dark          = true;
    an                 = style_anonymous(&dark, DISP_INLINE);
    CHECK(an->dark);
    style_unref(an);
}

/**
 * Test computed values, media queries, declaration blocks and the small CSS parsers.
 * @return (int)
 */
int main(void) {
    doc = doc_new(true);
    html_parse(
        doc,
        S("<!doctype html><div style='font-size: 20px; color: rgb(1,2,3)'><div id=t></div></div>"),
        true);
    doc->base_url = (Str){str_dupz(S("http://h.test/")), 14};
    se            = style_engine_new(doc, NULL, NULL);
    el            = doc_by_id(doc, ATOM("t"));
    test_values();
    test_all_props();
    test_media();
    test_blocks();
    test_adjusted();
    test_boxes();
    test_monospace();
    test_inherited_lists();
    test_small();
    style_engine_free(se);
    doc_free(doc);
    TEST_DONE();
}
