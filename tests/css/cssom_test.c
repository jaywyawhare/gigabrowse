#include "../test.h"
#include "css.h"
#include <math.h>

static Arena A;

/**
 * Move a buffer's text to the test arena and free the buffer.
 * @param b (Buf*)
 * @return (Str)
 */
static Str keep(Buf* b) {
    Str s = arena_str(&A, buf_str(b));
    buf_free(b);
    return s;
}

/**
 * Return the serialization of a declaration block (cssText).
 * @param d (const Decls*)
 * @return (Str)
 */
static Str text(const Decls* d) {
    Buf b = {0};
    decls_text(d, &b);
    return keep(&b);
}

/**
 * Return the value of property p in a declaration block, empty when it has none.
 * @param d (const Decls*)
 * @param p (const char*)
 * @return (Str)
 */
static Str get(const Decls* d, const char* p) {
    Buf b = {0};
    decls_get(d, str_c(p), &b);
    return keep(&b);
}

/**
 * Set property p to v without a priority; false when the value is refused.
 * @param d (Decls*)
 * @param p (const char*)
 * @param v (const char*)
 * @return (bool)
 */
static bool set(Decls* d, const char* p, const char* v) {
    return decls_set(d, str_c(p), str_c(v), false);
}

/**
 * Check which shorthands a serialized declaration block uses.
 * @return (void)
 */
static void blocks(void) {
    static const char* const t[][2] = {
        {"border: 1px; border-top: 1px;", "border: 1px;"},
        {"border: 1px solid red;", "border: 1px solid red;"},
        {"border: 1px red;", "border: 1px red;"},
        {"border: red;", "border: red;"},
        {"border-top: 1px; border-right: 1px; border-bottom: 1px; border-left: 1px; border-image: "
         "none;",
         "border: 1px;"},
        {"border-top: 1px; border-right: 1px; border-bottom: 1px; border-left: 1px;",
         "border-width: 1px; border-style: none; border-color: currentcolor;"},
        {"border-top: 1px; border-right: 2px; border-bottom: 3px; border-left: 4px;",
         "border-width: 1px 2px 3px 4px; border-style: none; border-color: currentcolor;"},
        {"border: 1px; border-top: 2px;", "border-width: 2px 1px 1px; border-style: none; "
                                          "border-color: currentcolor; border-image: none;"},
        {"border: 1px; border-top: 1px !important;",
         "border-right: 1px; border-bottom: 1px; border-left: 1px; border-image: none; border-top: "
         "1px !important;"},
        {"border: 1px; border-top-color: red;",
         "border-width: 1px; border-style: none; border-color: red currentcolor currentcolor; "
         "border-image: none;"},
        {"border: solid; border-style: dotted", "border: dotted;"},
        {"border-width: 1px;", "border-width: 1px;"},
        {"overflow-x: scroll; overflow-y: hidden;", "overflow: scroll hidden;"},
        {"overflow-x: scroll; overflow-y: scroll;", "overflow: scroll;"},
        {"overflow-x: initial; overflow-y: initial", "overflow: initial;"},
        {"outline-width: 2px; outline-style: dotted; outline-color: blue;",
         "outline: 2px dotted blue;"},
        {"margin-top: 1px; margin-right: 2px; margin-bottom: 3px; margin-left: 4px;",
         "margin: 1px 2px 3px 4px;"},
        {"list-style-type: circle; list-style-position: inside; list-style-image: none;",
         "list-style: inside circle;"},
        {"list-style-type: lower-alpha;", "list-style-type: lower-alpha;"},
        {"font-family: sans-serif; line-height: 2em; font-size: 3em; font-style: italic; "
         "font-weight: bold;",
         "font-family: sans-serif; line-height: 2em; font-size: 3em; font-style: italic; "
         "font-weight: bold;"},
        {"padding-top: 1px; padding-right: 2px; padding-bottom: 3px; padding-left: 4px;",
         "padding: 1px 2px 3px 4px;"},
        {"margin-top: 10px; margin-right: 10px; margin-left: 10px; margin-bottom: 10px;",
         "margin: 10px;"},
        {"margin-right: 10px; margin-left: 10px; margin-top: 10px; margin-bottom: 10px !important;",
         "margin-right: 10px; margin-left: 10px; margin-top: 10px; margin-bottom: 10px "
         "!important;"},
        {"margin: 10px !important", "margin: 10px !important;"},
        {"margin: initial", "margin: initial;"},
        {"flex: initial", "flex: initial;"},
        {"flex: 0", "flex: 0 1 0%;"},
        {"flex: initial; flex-basis: initial; flex-shrink: initial;", "flex: initial;"},
        {"flex: initial; flex-shrink: 0;",
         "flex-grow: initial; flex-basis: initial; flex-shrink: 0;"},
        {"flex: initial; flex-basis: 0; flex-shrink: 2;",
         "flex-grow: initial; flex-basis: 0px; flex-shrink: 2;"},
        {"font: 10px/1 Ahem", "font: 10px / 1 Ahem;"},
        {"font-size:   var(--a);", "font-size: var(--a);"},
        {"font: var(--a)", "font: var(--a);"},
        {"font:var(  --a  )", "font: var(  --a  );"},
        {"all: inherit", "all: inherit;"},
        {"width: 100px; all: inherit; height: inherit", "all: inherit;"},
        {"direction: ltr; all: inherit; unicode-bidi: plaintext",
         "direction: ltr; all: inherit; unicode-bidi: plaintext;"},
        {"width: 100px; --a: a; all: inherit; --b: b; height: inherit",
         "--a: a; all: inherit; --b: b;"},
        {"padding: 10px !important; padding-left: 20px;", "padding: 10px !important;"},
        {"border-width: 1px; border-style: solid; border-color: black",
         "border-width: 1px; border-style: solid; border-color: black;"},
        {"color:RED;COLOR:bogus;background-Color:#FF0000",
         "color: red; background-color: rgb(255, 0, 0);"},
        {"--A: x ; --a:{a:b}; --e:;", "--A: x; --a: {a:b}; --e: ;"},
        {"inset: 1px 2px; gap: 3px; place-items: center; columns: 2; border-radius: 1px 2px / 3px",
         "inset: 1px 2px; gap: 3px; place-items: center; columns: 2; border-radius: 1px 2px / "
         "3px;"},
        {"background: url(x) 0 0 / cover, red", "background: url(\"x\") 0px 0px / cover, red;"},
        {"grid-area: a; grid-template: 'a b' 1fr / 2fr 1fr",
         "grid-area: a; grid-template: \"a b\" 1fr / 2fr 1fr;"},
        {"transition: left 1s, top 2s ease-in 3s; animation: k 1s both",
         "transition: left 1s, top 2s ease-in 3s; animation: 1s both k;"},
    };
    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        Decls* d = decls_parse(str_c(t[i][0]), S("http://x/"));
        CHECK_STR(text(d), str_c(t[i][1]));
        Decls* again = decls_parse(text(d), S("http://x/"));
        CHECK_STR(text(again), text(d));
        decls_free(again);
        decls_free(d);
    }
}

/**
 * Check setting, removing and ordering of declarations, custom properties included.
 * @return (void)
 */
static void edits(void) {
    Decls* d = decls_parse(S(""), S("http://x/"));
    CHECK(set(d, "left", "10px") && set(d, "right", "20px"));
    CHECK_STR(text(d), S("left: 10px; right: 20px;"));
    CHECK(set(d, "left", "1px"));
    CHECK_STR(get(d, "left"), S("1px"));
    CHECK(!set(d, "left", "red") && !set(d, "left", "1px; right: 2px") &&
          !set(d, "left", "1px !important") && !set(d, "nonsense", "1px"));
    CHECK_STR(get(d, "left"), S("1px"));
    CHECK(set(d, "left", "") && !get(d, "left").n && decls_count(d) == 1);
    CHECK(!decls_remove(d, S("left")) && decls_remove(d, S("RIGHT")) && !decls_count(d));
    CHECK(set(d, "margin", "20px 20px 20px 20px") && decls_count(d) == 4);
    CHECK_STR(get(d, "margin"), S("20px"));
    decls_set(d, S("margin-top"), S("initial"), true);
    CHECK_STR(get(d, "margin"), S(""));
    CHECK(decls_important(d, S("margin-top")) && !decls_important(d, S("margin")));
    CHECK(decls_remove(d, S("margin")) && !decls_count(d));
    decls_set_text(d, S("background: var(--a); background-position: var(--b)"));
    CHECK_STR(get(d, "background"), S(""));
    CHECK_STR(get(d, "background-color"), S(""));
    decls_set_text(d, S("width: 50px; color: green; direction: rtl"));
    decls_remove(d, S("all"));
    CHECK_STR(text(d), S("direction: rtl;"));
    decls_set_text(d, S("all: revert; width: 50px"));
    CHECK_STR(get(d, "all"), S(""));
    CHECK_STR(get(d, "color"), S("revert"));
    CHECK(set(d, "all", "unset"));
    CHECK_STR(get(d, "all"), S("unset"));
    CHECK_STR(get(d, "width"), S("unset"));
    decls_set_text(d, S("padding-top: 0px; padding-block-start: 4px; color: red"));
    CHECK(set(d, "padding-top", "0px"));
    CHECK_STR(decls_name(d, decls_count(d) - 1), S("padding-top"));
    CHECK(set(d, "color", "blue") && set(d, "width", "1px"));
    CHECK_STR(text(d), S("padding-block-start: 4px; color: blue; padding-top: 0px; width: 1px;"));
    CHECK(set(d, "--x", "  a  b ") && set(d, "--y", " ") && set(d, "--z", "1px"));
    CHECK_STR(get(d, "--x"), S("a  b"));
    CHECK(!set(d, "--x", "a;b") && !set(d, "--x", "a)") && decls_remove(d, S("--y")) &&
          !decls_remove(d, S("--Z")));
    static const char* const v[][3] = {
        {"color", "rgb(255,255,255)", "rgb(255, 255, 255)"},
        {"color", "rgba(0,0,0,0.5)", "rgba(0, 0, 0, 0.5)"},
        {"padding", "clamp(10px,20%,3em)", "clamp(10px, 20%, 3em)"},
        {"width", "min(50%,  100px)", "min(50%, 100px)"},
        {"background-image", "linear-gradient(to right,red,blue)",
         "linear-gradient(to right, red, blue)"},
        {"font-family", "a  b, 'c d', \"serif\", serif", "a b, c d, \"serif\", serif"},
        {"content", "'\\A \"'", "\"\\a \\\"\""},
        {"width", "calc(1px + 2% + 3em)", "calc(2% + 3em + 1px)"},
        {"transform", "translate(1px,0)rotate(.5turn)", "translate(1px, 0px) rotate(0.5turn)"},
        {"font-variant", "normal", "normal"},
        {"font-variant", "none", "none"},
        {"grid-row", "auto", "auto"},
        {"border-spacing", "1px 1px", "1px"},
        {"left", "1E3px", "1000px"},
        {"opacity", "50%", "0.5"}};
    for (size_t i = 0; i < ARRAY_LEN(v); i++) {
        CHECK(set(d, v[i][0], v[i][1]));
        CHECK_STR(get(d, v[i][0]), str_c(v[i][2]));
    }
    CHECK(set(d, "font-variant", "normal") && set(d, "font-variant-ligatures", "none"));
    CHECK_STR(get(d, "font-variant"), S("none"));
    CHECK(set(d, "font-variant-caps", "small-caps"));
    CHECK_STR(get(d, "font-variant"), S(""));
    CHECK(set(d, "font", "menu"));
    CHECK_STR(get(d, "font-variant"), S("normal"));
    decls_free(d);
}

/**
 * No block encloses a style attribute: a stray brace spoils only the declaration it is in.
 * @return (void)
 */
static void stray_braces(void) {
    static const char* const v[][2] = {{"} color: red; z-index: 1", "z-index: 1;"},
                                       {"z-index: 1; }color: red", "z-index: 1;"},
                                       {"{}color: red; z-index: 1", "z-index: 1;"},
                                       {"@foo{}z-index: 1", "z-index: 1;"},
                                       {"-webkit-line-clamp: auto", ""},
                                       {"-webkit-line-clamp: none", "-webkit-line-clamp: none;"},
                                       {"content: counter(a, decimal) counters(a, '.', decimal)",
                                        "content: counter(a) counters(a, \".\");"}};
    for (size_t i = 0; i < ARRAY_LEN(v); i++) {
        Decls* d = decls_parse(str_c(v[i][0]), S(""));
        CHECK_STR(text(d), str_c(v[i][1]));
        decls_free(d);
    }
}

/**
 * Every shorthand takes the wide keywords, gives them back, and goes away again.
 * @return (void)
 */
static void shorthands(void) {
    Decls* d = decls_parse(S(""), S(""));
    for (int p = 0; p < css_prop_count(); p++) {
        Str name = css_prop_name(p);
        if (!name.n)
            continue;
        for (int imp = 0; imp < 2; imp++) {
            bool ok = decls_set(d, name, S("revert-layer"), imp);
            Buf b   = {0};
            decls_get(d, name, &b);
            ok &= str_eq(buf_str(&b), S("revert-layer")) && decls_important(d, name) == imp;
            Buf t = {0}, w = {0};
            decls_text(d, &t);
            buf_puts(&w, name);
            buf_puts(&w, imp ? S(": revert-layer !important;") : S(": revert-layer;"));
            ok &= str_eq(buf_str(&t), buf_str(&w)) || str_starts(name, S("-"));
            ok |= str_eq(name, S("size")) || str_eq(name, S("min-size")) ||
                  str_eq(name, S("max-size"));
            if (!ok)
                printf("  " STR_FMT ": " STR_FMT "\n", STR_ARG(name), STR_ARG(buf_str(&t)));
            CHECK(ok);
            buf_free(&b);
            buf_free(&t);
            buf_free(&w);
            CHECK(decls_remove(d, name) && !decls_count(d));
        }
    }
    decls_free(d);
}

/**
 * Return the serialization of a rule (cssText).
 * @param r (Rule*)
 * @return (Str)
 */
static Str rtext(Rule* r) {
    Buf b = {0};
    rule_text(r, &b);
    return keep(&b);
}

/**
 * Return the prelude of a rule: its selector, media or condition text.
 * @param r (Rule*)
 * @return (Str)
 */
static Str prelude(Rule* r) {
    Buf b = {0};
    rule_prelude(r, &b);
    return keep(&b);
}

/**
 * Check the serialization of each kind of rule.
 * @return (void)
 */
static void rules(void) {
    static const char* const t[][2] = {
        {"@media {}", "@media  {\n}"},
        {"@media spEech {}", "@media speech {\n}"},
        {"@media not all {}", "@media not all {\n}"},
        {"@media all and (color) {}", "@media (color) {\n}"},
        {"@media not all and (color) {}", "@media not all and (color) {\n}"},
        {"@media screen and (cOLor) {}", "@media screen and (color) {\n}"},
        {"@media print and (max-width: 23px) and (max-width: 45px) {}",
         "@media print and (max-width: 23px) and (max-width: 45px) {\n}"},
        {"@media screen and (max-width: 0px), screen and (color) {}",
         "@media screen and (max-width: 0px), screen and (color) {\n}"},
        {"@media (400px<=width<calc(1em*50)){}", "@media (400px <= width < calc(50em)) {\n}"},
        {"@media print { #foo { z-index: 23; float: left; } }",
         "@media print {\n  #foo { z-index: 23; float: left; }\n}"},
        {"@media print { a{}; b{}; }", "@media print {\n  a { }\n  b { }\n}"},
        {".c{border:1px solid black}", ".c { border: 1px solid black; }"},
        {"a{}", "a { }"},
        {"a>b , c{}", "a > b, c { }"},
        {"a{color:red;&:hover{left:0}top:1px}",
         "a {\n  color: red;\n  &:hover { left: 0px; }\n  top: 1px;\n}"},
        {"@import url(\"support/a-green.css\");", "@import url(\"support/a-green.css\");"},
        {"@import 'a.css' all;", "@import url(\"a.css\") all;"},
        {"@import url(\"a\") supports((display: flex) or (display: block));",
         "@import url(\"a\") supports((display: flex) or (display: block));"},
        {"@import url('quote\"quote');", "@import url(\"quote\\\"quote\");"},
        {"@import 'a' layer(x.y) screen;", "@import url(\"a\") layer(x.y) screen;"},
        {"@import 'a' layer;", "@import url(\"a\") layer;"},
        {"@page {}", "@page { }"},
        {"@page named:First{margin:1cm;size:jis-b5 landscape;float:left}",
         "@page named:first { margin: 1cm; size: jis-b5 landscape; }"},
        {"@container \\!-name (inline-size > 200px    ) {}",
         "@container \\!-name (inline-size > 200px) {\n}"},
        {"@container (100px>WIDTH>10px) and style(--a: b){}",
         "@container (100px > width > 10px) and style(--a: b) {\n}"},
        {"@container NAMe {}", "@container NAMe {\n}"},
        {"@supports (display:grid){a{}}", "@supports (display:grid) {\n  a { }\n}"},
        {"@layer a , b.c;", "@layer a, b.c;"},
        {"@layer x{}", "@layer x {\n}"},
        {"@layer {}", "@layer {\n}"},
        {"@container n (min-width:0px){}", "@container n (min-width: 0px) {\n}"},
        {"@scope (a) to (.b){}", "@scope (a) to (.b) {\n}"},
        {"@starting-style{a{top:0}}", "@starting-style {\n  a { top: 0px; }\n}"},
        {"@keyframes k{FROM,50.0%{left:0}to{left:1px}}",
         "@keyframes k {\n  0%, 50% { left: 0px; }\n  100% { left: 1px; }\n}"},
        {"@namespace svg 'u';", "@namespace svg url(\"u\");"},
        {"@namespace \"u\";", "@namespace url(\"u\");"},
        {"@counter-style foo{system:cyclic;symbols:a;suffix:' '}",
         "@counter-style foo { system: cyclic; symbols: a; suffix: \" \"; }"},
        {"@font-face{font-family:x;src:url(a)}", "@font-face { font-family: x; src: url(\"a\"); }"},
        {"@property --x{syntax:'<length>';inherits:true;initial-value:1px}",
         "@property --x { syntax: \"<length>\"; inherits: true; initial-value: 1px; }"},
    };
    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        Sheet* s = sheet_parse(str_c(t[i][0]), S("http://x/"), ORIGIN_AUTHOR);
        CHECK(sheet_nrules(s) == 1);
        if (sheet_nrules(s) == 1) {
            Str out = rtext(sheet_rule(s, 0));
            CHECK_STR(out, str_c(t[i][1]));
            Sheet* u = sheet_parse(out, S("http://x/"), ORIGIN_AUTHOR);
            CHECK(sheet_nrules(u) == 1);
            if (sheet_nrules(u))
                CHECK_STR(rtext(sheet_rule(u, 0)), out);
            sheet_unref(u);
        }
        sheet_unref(s);
    }
}

/**
 * Check inserting and deleting rules, the exceptions they name, and prelude edits.
 * @return (void)
 */
static void rule_edits(void) {
    const char* exc = NULL;
    Sheet* two      = sheet_parse(S("@media print { a{}; } i{}"), S("http://x/"), ORIGIN_AUTHOR);
    CHECK(sheet_nrules(two) == 2);
    sheet_unref(two);
    Sheet* s = sheet_parse(
        S("@import 'a'; @media all { * {} } @keyframes k { 0% { opacity: 0; animation-name: none } "
          "} @page { margin-top: 10px; transform: scale(1) } p { color: red }"),
        S("http://x/"), ORIGIN_AUTHOR);
    CHECK(sheet_nrules(s) == 5);
    Rule *m = sheet_rule(s, 1), *k = sheet_rule(s, 2), *page = sheet_rule(s, 3),
         *p = sheet_rule(s, 4);
    CHECK(rule_insert(m, S(".foo {}"), 0, &exc) == 0 && rule_nchildren(m) == 2);
    CHECK_STR(rtext(rule_child(m, 0)), S(".foo { }"));
    CHECK(rule_parent(rule_child(m, 0)) == m && rule_sheet(rule_child(m, 0)) == s);
#define THROWS(call, name)                                                                         \
    do {                                                                                           \
        exc = NULL;                                                                                \
        CHECK(!(call));                                                                            \
        CHECK_STR(str_c(exc ? exc : ""), S(name));                                                 \
    } while (0)
    THROWS(rule_insert(m, S("???"), 3, &exc) >= 0, "IndexSizeError");
    THROWS(rule_insert(m, S("???"), 0, &exc) >= 0, "SyntaxError");
    THROWS(rule_insert(m, S("@import url(foo.css);"), 0, &exc) >= 0, "HierarchyRequestError");
    THROWS(rule_insert(m, S("a {} b {}"), 0, &exc) >= 0, "SyntaxError");
    THROWS((sheet_insert_rule(s, S("p { color: red; } garbage"), 1, &exc) >= 0), "SyntaxError");
    THROWS((sheet_insert_rule(s, S("a{}"), 0, &exc) >= 0), "HierarchyRequestError");
    THROWS((sheet_insert_rule(s, S("@import 'b';"), 5, &exc) >= 0), "HierarchyRequestError");
    THROWS((sheet_insert_rule(s, S("@namespace a 'b';"), 1, &exc) >= 0), "InvalidStateError");
    THROWS((sheet_insert_rule(s, S("ns|div { color: red }"), 5, &exc) >= 0), "SyntaxError");
    THROWS((sheet_insert_rule(s, S("a{}"), 6, &exc) >= 0), "IndexSizeError");
    THROWS(sheet_delete_rule(s, 5, &exc), "IndexSizeError");
    THROWS(rule_remove(m, 2, &exc), "IndexSizeError");
    CHECK((sheet_insert_rule(s, S("@import 'b' print;"), 1, &exc) >= 0) && sheet_nrules(s) == 6);
    CHECK_STR(rtext(sheet_rule(s, 1)), S("@import url(\"b\") print;"));
    CHECK(sheet_delete_rule(s, 0, &exc) && sheet_nrules(s) == 5);
    CHECK(rule_remove(m, 0, &exc) && rule_nchildren(m) == 1);
    CHECK(rule_set_prelude(p, S("a:HOVER,b")));
    CHECK_STR(prelude(p), S("a:hover, b"));
    CHECK(!rule_set_prelude(p, S("a:bogus")) && !rule_set_prelude(p, S("")));
    CHECK_STR(prelude(p), S("a:hover, b"));
    CHECK(rule_set_prelude(m, S("SCREEN,  bad$, print")));
    CHECK_STR(prelude(m), S("screen, not all, print"));
    Rule* f                           = rule_child(k, 0);
    static const char* const key[][2] = {
        {".5%", "0.5%"}, {"1e1%", "10%"}, {"From, TO", "0%, 100%"}, {" 25% , 75% ", "25%, 75%"}};
    for (size_t i = 0; i < ARRAY_LEN(key); i++) {
        CHECK(rule_set_prelude(f, str_c(key[i][0])));
        CHECK_STR(prelude(f), str_c(key[i][1]));
    }
    CHECK(!rule_set_prelude(f, S("150%")) && !rule_set_prelude(f, S("-5%")) &&
          !rule_set_prelude(f, S("a")));
    CHECK_STR(prelude(f), S("25%, 75%"));
    CHECK_STR(prelude(page), S(""));
    CHECK(rule_set_prelude(page, S("named:First")) && !rule_set_prelude(page, S("named :first")));
    CHECK_STR(prelude(page), S("named:first"));
    CHECK_STR(text(rule_decls(f)), S("opacity: 0;"));
    CHECK(!set(rule_decls(f), "animation-name", "none") && decls_count(rule_decls(f)) == 1);
    CHECK(!set(rule_decls(page), "transform", "none") && decls_count(rule_decls(page)) == 1);
    decls_set_text(rule_decls(page), S("margin-bottom: 10px; transform: scale(1);"));
    CHECK_STR(text(rule_decls(page)), S("margin-bottom: 10px;"));
    decls_set_text(rule_decls(f), S("margin-bottom: 10px; animation-name: none;"));
    CHECK_STR(text(rule_decls(f)), S("margin-bottom: 10px;"));
    sheet_unref(s);
    s = sheet_parse(S("@import 'a';"), S("http://x/"), ORIGIN_AUTHOR);
    CHECK(
        (sheet_insert_rule(s, S("@namespace foo url(\"http://example.com/ns\");"), 1, &exc) >= 0) &&
        rule_type(sheet_rule(s, 1)) == RULE_NAMESPACE);
    CHECK((sheet_insert_rule(s, S("foo|a {}"), 2, &exc) >= 0));
    CHECK_STR(prelude(sheet_rule(s, 2)), S("foo|a"));
    THROWS(sheet_delete_rule(s, 1, &exc), "InvalidStateError");
    sheet_unref(s);
    static const char* const ns[][3] = {
        {"|e", "|e", "|e"},       {"*|e", "e", "*|e"},      {"*", "*", "*"},
        {"*|*", "*", "*|*"},      {"ns|e", "ns|e", "ns|e"}, {"ns|*.c", "ns|*.c", "ns|*.c"},
        {"*|*.c", ".c", "*|*.c"}, {"*.c", ".c", ".c"},      {"*::before", "::before", "::before"}};
    for (size_t i = 0; i < ARRAY_LEN(ns); i++)
        for (int dflt = 0; dflt < 2; dflt++) {
            s = sheet_parse(arena_printf(&A, "%s@namespace ns url(ns);%s{}",
                                         dflt ? "@namespace url(default_ns);" : "", ns[i][0]),
                            S("http://x/"), ORIGIN_AUTHOR);
            CHECK(sheet_nrules(s) == 2 + dflt);
            if (sheet_nrules(s) == 2 + dflt)
                CHECK_STR(prelude(sheet_rule(s, 1 + dflt)), str_c(ns[i][1 + dflt]));
            sheet_unref(s);
        }
}

/**
 * Drop blocks and rules that come to nothing; the leak check of a debug build on Linux sees one
 * that is not freed.
 * @return (void)
 */
static void dropped(void) {
    Sheet* s = sheet_parse(S("a { b {} d: } @media print { a { e { } f: ; } } @property --x { "
                             "syntax: '<length>'; inherits: false; initial-value: red } "
                             "@property --g:}"),
                           S("http://x/"), ORIGIN_AUTHOR);
    CHECK(sheet_nrules(s) == 2 && rule_nchildren(sheet_rule(s, 0)) == 1);
    sheet_unref(s);
}

/**
 * Check the serialization of media query lists.
 * @return (void)
 */
static void media(void) {
    static const char* const t[][2] = {
        {"  screen  ,  print  ", "screen, print"},
        {"NOT  PRINT", "not print"},
        {"", ""},
        {"bad$", "not all"},
        {"screen, bad$, print", "screen, not all, print"},
        {"(min-width: 10px) and (min-height: 10px)", "(min-width: 10px) and (min-height: 10px)"},
        {"(color) and (color)", "(color) and (color)"},
        {"only screen and (COLOR)", "only screen and (color)"},
        {"(width>=600px)and (not (hover))", "(width >= 600px) and (not (hover))"},
        {"(width>=600px) and not (hover)", "not all"},
        {"not (HOVER:none)", "not (hover: none)"},
        {"(aspect-ratio:16/9)", "(aspect-ratio: 16 / 9)"},
        {"(min-resolution:2dppx) or (max-width:1e2px)",
         "(min-resolution: 2dppx) or (max-width: 100px)"},
        {"(100px<width<=200px)", "(100px < width <= 200px)"},
        {"((color))", "((color))"},
        {"(bogus:1)", "(bogus:1)"},
        {"or", "not all"},
        {"all and (color) or (hover)", "not all"},
        {"(prefers-color-scheme:dark),tv", "(prefers-color-scheme: dark), tv"}};
    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        Buf b = {0};
        media_serialize(str_c(t[i][0]), &b);
        CHECK_STR(keep(&b), str_c(t[i][1]));
    }
}

/**
 * Copy from a to b the inline declarations that other computed values depend on.
 * @param se (StyleEngine*)
 * @param a (Element*)
 * @param b (Element*)
 * @return (void)
 */
static void copy_context(StyleEngine* se, Element* a, Element* b) {
    static const char* const with[] = {
        "font-size", "color",        "writing-mode",  "direction",         "display", "position",
        "float",     "border-style", "outline-style", "column-rule-style", "overflow"};
    for (size_t k = 0; k < ARRAY_LEN(with); k++) {
        Buf v = {0};
        decls_get(style_inline(se, a), str_c(with[k]), &v);
        if (v.n)
            decls_set(style_inline(se, b), str_c(with[k]), buf_str(&v), false);
        buf_free(&v);
    }
}

/**
 * Set every property of b to the computed value of a and check that it comes out the same.
 * @param se (StyleEngine*)
 * @param a (Element*)
 * @param b (Element*)
 * @param i (size_t) number of the case, for messages
 * @return (int) properties that failed
 */
static int computed_round_trip(StyleEngine* se, Element* a, Element* b, size_t i) {
    int bad = 0;
    for (int p = 0; p < css_prop_count(); p++) {
        Str name = css_prop_name(p);
        if (!name.n || str_eq(name, S("all")))
            continue;
        Buf x = {0}, y = {0};
        style_update(se);
        bool known = style_serialize(se, style_of(se, a), name, NULL, &x);
        CHECK(known || !x.n);
        if (x.n) {
            decls_set_text(style_inline(se, b), S(""));
            copy_context(se, a, b);
            bool ok = decls_set(style_inline(se, b), name, buf_str(&x), false);
            style_inline_changed(se, b);
            style_update(se);
            style_serialize(se, style_of(se, b), name, NULL, &y);
            if (!ok || !str_eq(buf_str(&x), buf_str(&y))) {
                bad++;
                printf("  %zu " STR_FMT ": " STR_FMT " -> %s " STR_FMT "\n", i, STR_ARG(name),
                       STR_ARG(buf_str(&x)), ok ? "" : "invalid", STR_ARG(buf_str(&y)));
            }
        }
        buf_free(&x);
        buf_free(&y);
    }
    return bad;
}

/**
 * Check values that depend on the box: getComputedStyle gives the used ones.
 * @param se (StyleEngine*)
 * @param a (Element*)
 * @return (void)
 */
static void used_values(StyleEngine* se, Element* a) {
    el_set(a, ATOM("style"),
           S("width: 50%; padding: 1px; margin: 5% auto; box-sizing: border-box; border: 2px "
             "solid; transform: translate(50%, 10px); display: grid; grid-template-columns: 1fr "
             "[x] 2fr; position: relative; top: 10%"));
    style_update(se);
    const f32 cols[2]                  = {100, 200};
    UsedValues u                       = {.has_box    = true,
                                          .width      = 300,
                                          .height     = 40,
                                          .margin     = {40, 246, 40, 246},
                                          .padding    = {1, 1, 1, 1},
                                          .inset      = {60, 0, -60, 0},
                                          .grid_cols  = cols,
                                          .ngrid_cols = 2};
    static const char* const used[][2] = {{"width", "300px"},
                                          {"height", "40px"},
                                          {"margin", "40px 246px"},
                                          {"margin-left", "246px"},
                                          {"top", "60px"},
                                          {"bottom", "-60px"},
                                          {"inset", "60px 0px -60px"},
                                          {"grid-template-columns", "100px [x] 200px"},
                                          {"transform", "matrix(1, 0, 0, 1, 150, 10)"},
                                          {"transform-origin", "150px 20px"},
                                          {"inline-size", "300px"},
                                          {"margin-block-start", "40px"},
                                          {"padding", "1px"},
                                          {"line-height", "normal"}};
    for (size_t i = 0; i < ARRAY_LEN(used); i++) {
        Buf x = {0};
        style_serialize(se, style_of(se, a), str_c(used[i][0]), &u, &x);
        CHECK_STR(keep(&x), str_c(used[i][1]));
    }
}

/**
 * What getComputedStyle says for any property is a value of that property, and means the same.
 * @return (void)
 */
static void computed(void) {
    static const char* const css[] = {
        "",
        "position: absolute; inset: 1px 2% auto calc(1px + 3%); margin: 1px 2px; padding: 1em 2%; "
        "border: 2px dashed red; width: 50%; height: max(1px, 3%); z-index: 3; float: left; "
        "display: grid",
        "display: flex; flex: 2 3 10%; align-items: safe center; gap: 1px 2%; order: -1; "
        "justify-content: space-between; writing-mode: vertical-rl; direction: rtl; "
        "text-orientation: upright",
        "font: italic small-caps bold condensed 20px/1.5 a, 'b c', serif; font-feature-settings: "
        "'x' 2, 'abcd'; font-variation-settings: 'wght' 3; letter-spacing: 1px; word-spacing: 2%; "
        "text-indent: 1em hanging; text-decoration: underline wavy red 2px; text-shadow: 1px 2px "
        "3px red, 0 0 blue; tab-size: 4; quotes: 'a' 'b'",
        "background: url(a) 1px 2px / 3px auto repeat-x content-box, linear-gradient(45deg, red "
        "1%, 20%, blue) right 3px bottom 5% fixed, color(display-p3 1 0 0 / .5); "
        "background-blend-mode: multiply, screen; mask: url(b) center / contain no-repeat; "
        "border-image: url(c) 1 fill / 2px / 3; border-radius: 1px 2px / 3%",
        "grid-template: [a] 1fr [b c] minmax(1px, 2fr) / repeat(auto-fill, 10px) [d]; grid-area: 1 "
        "/ a / span 2 / auto; grid-auto-flow: dense; grid-auto-columns: 1px 2px; columns: 2 10px; "
        "column-rule: 1px solid; break-before: page; orphans: 3",
        "transform: translate(1px, 2%) rotate3d(1, 2, 3, 4deg) matrix(1, 2, 3, 4, 5, 6) "
        "perspective(4px); transform-origin: 1px 2% 3px; perspective: 5px; translate: 1px 2px 3px; "
        "rotate: y 4deg; scale: 2 3; filter: blur(1px) drop-shadow(1px 2px red); clip-path: "
        "circle(5px at 1px 2%); opacity: .3; will-change: left, transform; mix-blend-mode: hue; "
        "backface-visibility: hidden",
        "transition: left 1s, --x 2s steps(3) -1s allow-discrete; animation: k 1s infinite "
        "alternate both paused, m 2s cubic-bezier(.1, .2, .3, 1.4); animation-composition: add, "
        "replace; scroll-snap-type: x mandatory; scroll-padding: 1px 2px; overflow: hidden auto; "
        "overscroll-behavior: none; resize: both; cursor: url(z) 1 2, pointer; counter-reset: a 1 "
        "b; content: counter(a) 'x' attr(y); list-style: square inside url(q)",
        "clip-path: polygon(evenodd, 1px 2%, 3px 4px); shape-outside: inset(1px round 2px); "
        "object-position: 1px 2%; object-fit: cover; container: a / inline-size; "
        "contain-intrinsic-size: auto 1px 2px; color: oklch(.5 .1 20); fill: url(#a) red; stroke: "
        "red; stroke-dasharray: 1 2%; accent-color: red; caret-color: blue; scrollbar-color: red "
        "blue; aspect-ratio: auto 2 / 3; vertical-align: 3px; text-align: center; white-space: "
        "pre-wrap; box-shadow: inset 1px 2px 3px 4px red, 0 0 blue; outline: 3px solid red; "
        "line-height: normal"};
    Document* d = doc_new(true);
    html_parse(d, S("<div id=a></div><div id=b></div>"), true);
    FontSet* fs     = fontset_new();
    StyleEngine* se = style_engine_new(d, fs, NULL);
    style_set_env(se, &(MediaEnv){.width = 800, .height = 600, .dpr = 1, .page_zoom = 1});
    Element *a = doc_by_id(d, ATOM("a")), *b = doc_by_id(d, ATOM("b"));
    int bad = 0;
    for (size_t i = 0; i < ARRAY_LEN(css); i++) {
        el_set(a, ATOM("style"), str_c(css[i]));
        bad += computed_round_trip(se, a, b, i);
    }
    CHECK(bad == 0);
    used_values(se, a);
    CHECK(!style_serialize(se, style_of(se, a), S("nonsense"), NULL, &(Buf){0}));
    style_engine_free(se);
    fontset_free(fs);
    doc_free(d);
}

/**
 * Test the CSS object model on declaration blocks, rules, media queries and computed styles.
 * @return (int)
 */
int main(void) {
    blocks();
    edits();
    stray_braces();
    shorthands();
    rules();
    rule_edits();
    dropped();
    media();
    computed();
    arena_free(&A);
    TEST_DONE();
}
