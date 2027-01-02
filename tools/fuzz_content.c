#include "fuzz.h"
#include "engine.h"
#include "image.h"
#include "paint.h"
#include "regexp.h"
#include "xpath.h"
#include "../src/engine/internal.h"
#include "../src/shell/feed.h"
#include "../src/image/checksum.h"
#include "../src/text/internal.h"

static const char shelf[] =
    "<!DOCTYPE html><html lang=en><body class='a b' id=b><h1 id=h title=x>A <b>b</b></h1><ul>"
    "<li class=a>1<li data-x=y>2<li>3</ul><div id=d style='color: red; --v: 3px'><p>text <span "
    "class='c a'>more</span><p lang=de-AT><a href=x>l</a><input type=checkbox checked></div>"
    "<table><tr><td>1<td colspan=2>2</table><svg><g><rect width=5 /></g></svg><x-y></x-y>";

/**
 * Parse a page in pieces, write it out, and read that and its start as a fragment.
 * @param in (Str) a byte of what to do, then the page
 * @return (void)
 */
static void run_html(Str in) {
    u8 how        = fuzz_byte(&in);
    size_t step   = how & 1 ? 1 + how / 8u : in.n + 1;
    Document* d   = doc_new(true);
    HtmlParser* p = html_parser_new(d, NULL, how & 2);
    for (size_t at = 0; at < in.n; at += step)
        html_parser_feed(p, str_sub(in, at, MIN(at + step, in.n)));
    html_parser_finish(p);
    html_parser_free(p);
    Buf out = {0}, tree = {0};
    html_serialize(&d->n, true, &out);
    xml_serialize(&d->n, true, false, &tree);
    dom_dump(&d->n, &tree);
    Document* again = doc_new(true);
    html_parse(again, buf_str(&out), false);
    static const char* const inside[] = {"div", "table", "select", "template", "svg", "tr"};
    Element* e = el_new(again, how & 4 ? NS_SVG : NS_HTML, atom(str_c(inside[how / 8 % 6])));
    Node* f    = html_parse_fragment(again, e, in, false, true);
    node_append(&e->n, f);
    doc_free(again);
    doc_free(d);
    buf_free(&out);
    buf_free(&tree);
}

/**
 * Parse XML, and an XPath expression in front of it.
 * @param in (Str) a line of XPath, then the XML
 * @return (void)
 */
static void run_xml(Str in) {
    Str path = fuzz_line(&in), err = {0};
    Document* d = doc_new(false);
    xml_parse(d, in, &err);
    free((char*)err.p);
    Buf out = {0};
    xml_serialize(&d->n, true, true, &out);
    dom_dump(&d->n, &out);
    Document* h = doc_new(true);
    html_parse(h, str_c(shelf), false);
    const char* exc;
    XPathExpr* x = xpath_compile(path, NULL, NULL, &exc);
    for (int i = 0; x && i < 2; i++) {
        XPathValue v = {0};
        if (xpath_eval(x, (XPathNode){i ? &d->n : &h->n, NULL}, &v))
            xpath_to_string(&v, &out);
        xpath_value_free(&v);
    }
    if (x)
        xpath_free(x);
    doc_free(h);
    doc_free(d);
    buf_free(&out);
}

/**
 * Decode bytes in a legacy encoding, found by its number or by sniffing.
 * @param in (Str) a byte for the encoding, then the bytes
 * @return (void)
 */
static void run_text(Str in) {
    static const char* const names[] = {
        "utf-8",  "gbk",      "gb18030",  "big5",   "euc-jp",      "shift_jis",     "iso-2022-jp",
        "euc-kr", "utf-16le", "utf-16be", "koi8-r", "windows-874", "x-user-defined"};
    u8 how           = fuzz_byte(&in);
    const char* name = how % 16 < ARRAY_LEN(names) ? enc_for_label(str_c(names[how % 16]))
                                                   : enc_sniff_html(in, S(""));
    EncDecoder* d    = enc_decoder_new(name, how & 16, how & 32);
    Buf out = {0}, back = {0};
    size_t step = how & 64 ? 3 : in.n + 1;
    bool ok     = true;
    for (size_t at = 0; ok && at < in.n; at += step)
        ok = enc_decode(d, str_sub(in, at, MIN(at + step, in.n)), false, &out);
    if (ok)
        enc_decode(d, S(""), true, &out);
    enc_decoder_free(d);
    enc_encode(name, buf_str(&out), true, &back);
    enc_sniff_xml(in, S("text/xml"));
    buf_free(&out);
    buf_free(&back);
}

/**
 * Read everything of a rule and the rules in it as script can.
 * @param r (Rule*)
 * @param out (Buf*)
 * @param depth (int)
 * @return (void)
 */
static void read_rule(Rule* r, Buf* out, int depth) {
    rule_text(r, out);
    out->n = 0;
    rule_prelude(r, out);
    Decls* d = rule_decls(r);
    for (int i = 0; d && i < MIN(decls_count(d), 50); i++)
        decls_get(d, decls_name(d, i), out);
    for (int i = 0; depth < 20 && i < rule_nchildren(r); i++)
        read_rule(rule_child(r, i), out, depth + 1);
}

/**
 * Give a small page a style sheet and ask for computed values.
 * @param in (Str)
 * @return (void)
 */
static void run_css(Str in) {
    Document* d = doc_new(true);
    html_parse(d, str_c(shelf), false);
    StyleEngine* se = style_engine_new(d, NULL, NULL);
    style_set_env(se, &(MediaEnv){.width = 800, .height = 600, .dpr = 2, .page_zoom = 1});
    Sheet* s = sheet_parse(in, S("https://a.test/"), ORIGIN_AUTHOR);
    Buf out  = {0};
    for (int i = 0; i < sheet_nrules(s); i++)
        read_rule(sheet_rule(s, i), &out, 0);
    style_set_sheets(se, &d->n, &s, 1);
    style_update(se);
    int turn = 0;
    for (Node* n = &d->n; n; n = node_walk(n, &d->n, false)) {
        if (n->type != NODE_ELEMENT)
            continue;
        ComputedStyle* cs = style_of(se, (Element*)n);
        out.n             = 0;
        for (int p = turn++ % 7; cs && p < css_prop_count(); p += 7)
            style_serialize(se, cs, css_prop_name(p), NULL, &out);
        for (int k = PSEUDO_BEFORE; k <= PSEUDO_SELECTION; k++)
            style_of_pseudo(se, (Element*)n, k);
    }
    AnimEvent ev;
    for (int i = 0; i < 3; i++) {
        style_tick(se, 1 + i);
        style_update(se);
        while (style_next_anim_event(se, &ev)) {
        }
    }
    const char* exc;
    if (sheet_nrules(s)) {
        sheet_insert_rule(s, in, 0, &exc);
        sheet_delete_rule(s, 0, &exc);
        style_update(se);
    }
    style_engine_free(se);
    sheet_unref(s);
    doc_free(d);
    buf_free(&out);
}

/**
 * Tell whether a list of media queries ends where its text does: a bracket or string left open in
 * it would swallow a query put behind it, and is not closed when written.
 * @param in (Str)
 * @param out (Str) the same, as written
 * @return (bool)
 */
static bool media_closed(Str in, Str out) {
    Buf more = {0}, got = {0};
    buf_puts(&more, in);
    buf_puts(&more, S(",print"));
    media_serialize(buf_str(&more), &got);
    bool yes = out.n && str_ends(buf_str(&got), S(", print"));
    buf_free(&more);
    buf_free(&got);
    return yes;
}

/**
 * Read media queries, sizes, conditions, selectors and values that stand alone.
 * @param in (Str) a byte for the kind, then the text; what is written must read back the same
 * @return (void)
 */
static void run_query(Str in) {
    MediaEnv env = {.width = 800, .height = 600, .dpr = 2, .page_zoom = 1};
    Buf out = {0}, again = {0};
    SourceSize size;
    u8 kind = fuzz_byte(&in);
    Color c;
    Mat m;
    if (kind % 4 == 0) {
        bool yes = media_matches(in, &env);
        media_serialize(in, &out);
        media_serialize(buf_str(&out), &again);
        bool closed = media_closed(in, buf_str(&out));
        if (closed)
            fuzz_same(buf_str(&out), buf_str(&again), "a media query");
        if (closed && yes != media_matches(buf_str(&out), &env))
            panic("a media query matches otherwise when it is read back");
    } else if (kind % 4 == 1) {
        css_source_size(in, &env, true, &size);
        css_supports_condition(in);
    } else if (kind % 4 == 2) {
        Selector* s = selector_parse(in, kind & 4, kind & 8);
        if (s) {
            Document* d = doc_new(true);
            html_parse(d, str_c(shelf), false);
            selector_text(s, &out);
            selector_query(s, &d->n);
            selector_matches(s, doc_element(d), NULL);
            Selector* t = selector_parse(buf_str(&out), kind & 4, kind & 8);
            if (t)
                selector_free(t);
            doc_free(d);
            selector_free(s);
        }
    } else {
        css_parse_color_text(in, (Color){0}, &c, &out);
        css_parse_legacy_color(in, &c);
        css_parse_transform(in, &m);
        ComputedStyle* cs;
        if (css_parse_font_shorthand(in, NULL, &cs))
            style_unref(cs);
        if (css_parse_filter(in, NULL, &cs))
            style_unref(cs);
        Decls* d = decls_parse(in, S(""));
        decls_text(d, &out);
        decls_free(d);
    }
    buf_free(&out);
    buf_free(&again);
}

/**
 * Draw an SVG picture.
 * @param in (Str)
 * @return (void)
 */
static void run_svg(Str in) {
    ReplacedInfo info = {0};
    svg_image_size(in, &info);
    Surface* s = svg_render_image(in, 100, 80, 1);
    if (s)
        surface_free(s);
}

static f64 stop_at;

/**
 * Stop a script whose time is up.
 * @param ud (void*)
 * @return (bool)
 */
static bool is_late(void* ud) {
    UNUSED(ud);
    return now_ms() > stop_at;
}

/**
 * Make a runtime with small limits for one script.
 * @return (JSRuntime*)
 */
static JSRuntime* small_runtime(void) {
    JSRuntime* rt = js_runtime_new();
    js_set_interrupt(rt, is_late, NULL);
    js_set_memory_limit(rt, 64u << 20);
    js_set_stack_limit(rt, 512u << 10);
    stop_at = now_ms() + 200;
    return rt;
}

/**
 * Check that v is an exception exactly when one is pending, and forget it.
 * @param cx (JSContext*)
 * @param v (JSValue)
 * @return (void)
 */
static void settle(JSContext* cx, JSValue v) {
    if ((v == JS_EXCEPTION) != js_has_exception(cx))
        panic("an exception is lost or left over");
    if (v == JS_EXCEPTION)
        js_take_exception(cx);
}

/**
 * Run a script, or a module when its first byte says so.
 * @param in (Str)
 * @return (void)
 */
static void run_js(Str in) {
    u8 how        = fuzz_byte(&in);
    JSRuntime* rt = small_runtime();
    JSContext* cx = js_context_new(rt);
    if (how & 1) {
        JSValue m = js_module_compile(cx, in, S("m"));
        if (m == JS_EXCEPTION)
            settle(cx, m);
        else if (!js_module_nrequests(m))
            settle(cx, js_module_evaluate(cx, m));
    } else
        settle(cx, js_eval(cx, in, S("f"), 1, how & 2 ? JS_EVAL_STRICT : 0));
    js_run_jobs(rt);
    if (js_has_exception(cx))
        js_take_exception(cx);
    js_context_free(cx);
    js_runtime_free(rt);
}

/**
 * Compile a WebAssembly module and call what it exports.
 * @param in (Str)
 * @return (void)
 */
static void run_wasm(Str in) {
    static const char call[] =
        "for (const k in e) { const f = e[k]; if (typeof f == 'function') for (const a of [[], [1, "
        "2, 3], [-1, 1e9, 7], [2n ** 40n, 5n, 1n]]) try { f(...a); } catch {} }";
    JSRuntime* rt = small_runtime();
    JSContext* cx = js_context_new(rt);
    JSValue p     = js_promise_new(cx);
    JSValue* root = js_root(rt, p);
    js_wasm_compile(cx, p, in, true, JS_UNDEFINED, "f()");
    js_run_jobs(rt);
    JSValue r;
    if (js_promise_state(*root, &r) == 1) {
        JSValue i = js_get(cx, r, S("instance"));
        JSValue e = i == JS_EXCEPTION ? i : js_get(cx, i, S("exports"));
        if (e != JS_EXCEPTION && js_set(cx, js_global(cx), S("e"), e))
            settle(cx, js_eval(cx, str_c(call), S("f"), 1, 0));
    }
    if (js_has_exception(cx))
        js_take_exception(cx);
    js_unroot(rt, root);
    js_context_free(cx);
    js_runtime_free(rt);
}

/**
 * Compile a regular expression and search a text for it, as Latin-1 and as UTF-16.
 * @param in (Str) a byte of flags, a line of the pattern, then the text
 * @return (void)
 */
static void run_regexp(Str in) {
    int flags = fuzz_byte(&in);
    Str pat   = fuzz_line(&in);
    u16* w    = xmalloc(2 * (MAX(pat.n, in.n) + 1));
    size_t n  = 0;
    for (size_t i = 0; i < pat.n; i++) {
        u8 b   = (u8)pat.p[i];
        w[n++] = b == 0xF8 && i + 1 < pat.n ? (u16)(0xD800 | (u8)pat.p[++i] << 3) : b;
    }
    const char* err;
    Regexp* re = re_compile(w, n, flags, &err);
    if (re) {
        i32* caps = xmalloc(sizeof(i32) * 2 * (size_t)re_ngroups(re));
        stop_at   = now_ms() + 100;
        for (int width = 1; width <= 2; width++) {
            for (size_t i = 0; i < in.n; i++)
                w[i] = (u8)in.p[i] == 0xF8 ? 0xD83D : (u8)in.p[i] == 0xF9 ? 0xDE00 : (u8)in.p[i];
            const void* text = width == 1 ? (const void*)in.p : w;
            for (size_t at = 0; at <= in.n && at < 3 && !is_late(NULL); at++)
                if (re_exec(re, text, width, in.n, at, caps, is_late, NULL) == 1 &&
                    (caps[0] > caps[1] || caps[1] > (i32)in.n))
                    panic("a match outside of the text");
        }
        for (int i = 0; i < re_ngroups(re); i++)
            re_group_name(re, i, &n);
        free(caps);
        re_free(re);
    }
    free(w);
}

/**
 * Load a font, look at its glyphs and write some text with it.
 * @param in (Str)
 * @return (void)
 */
static void run_font(Str in) {
    static const char* const texts[] = {"Office AVATAR, To fi 1/2 f\xCC\x81i",
                                        "\xD8\xA8\xD9\x90\xD8\xB3\xD9\x92 \xD9\x84\xD8\xA7",
                                        "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBF",
                                        "\xE4\xB8\xAD\xEF\xB8\x80 \xF0\x9F\x98\x80"};
    Font* f                          = font_load(in, 0);
    if (!f)
        return;
    font_family(f), font_weight(f), font_metrics(f, 16), font_baselines(f, 16);
    Path p = {0};
    for (u32 g = 0; g < 24; g++) {
        u32 gids[16], gid = g < 12 ? g : (u32)f->nglyphs - g + 14;
        Color cols[16];
        bool fg[16];
        Rect box;
        p.verbs.n = p.pts.n = 0;
        font_outline(f, gid, &p);
        font_advance(f, gid, 16), font_vert_advance(f, gid, 16), font_glyph_box(f, gid, &box);
        if (g < 6) {
            font_color_layers(f, gid, gids, cols, fg, 16);
            font_bitmap(f, gid, 32, &box);
        }
    }
    path_free(&p);
    FontSet* fs = fontset_new();
    fontset_add(fs, S("F"), 1, 1000, 50, 200, 0, NULL, 0, f);
    Atom fam[1]       = {atom(S("F"))};
    FontVariation v[] = {{{'w', 'g', 'h', 't'}, 650}, {{'o', 'p', 's', 'z'}, 9}};
    FontFeature ff[]  = {{{'d', 'l', 'i', 'g'}, 1}, {{'a', 'a', 'l', 't'}, 2}};
    FontDesc d        = {.families  = fam,
                         .nfamilies = 1,
                         .size      = 16,
                         .weight    = 400,
                         .stretch   = 100,
                         .vars      = v,
                         .nvars     = 2};
    FontStack* st     = fontstack_get(fs, &d);
    Arena a           = {0};
    for (size_t i = 0; i < ARRAY_LEN(texts); i++) {
        ShapeOpts o = {.rtl = i == 1, .features = ff, .nfeatures = 2};
        int runs;
        text_shape(st, str_c(texts[i]), &o, &a, &runs);
    }
    arena_free(&a);
    fontset_free(fs);
    font_unref(f);
}

/**
 * Give the chunks of a damaged PNG good check sums again.
 * @param p (u8*)
 * @param n (size_t)
 * @return (void)
 */
static void mend_png(u8* p, size_t n) {
    for (size_t at = 8; at + 12 <= n;) {
        size_t len =
            (size_t)p[at] << 24 | (size_t)p[at + 1] << 16 | (size_t)p[at + 2] << 8 | p[at + 3];
        if (len > n - at - 12)
            return;
        u32 c = crc32_ieee(0, p + at + 4, len + 4);
        for (int i = 0; i < 4; i++)
            p[at + 8 + len + (size_t)i] = (u8)(c >> (24 - 8 * i));
        at += len + 12;
    }
}

/**
 * Decode a picture.
 * @param in (Str)
 * @return (void)
 */
static void run_image(Str in) {
    u8* p = xmalloc(in.n + 1);
    memcpy(p, in.n ? in.p : "", in.n);
    if (str_starts(in, S("\x89PNG")))
        mend_png(p, in.n);
    Str data = str_n((char*)p, in.n);
    int w, h;
    image_sniff(data);
    if (image_size(data, &w, &h) && (i64)w * h < 4000000) {
        Image* im = image_decode(data);
        if (im)
            image_free(im);
    }
    free(p);
}

/**
 * Decompress bytes in one of the formats, and compress and decompress them.
 * @param in (Str) a byte for the format, then the bytes
 * @return (void)
 */
static void run_pack(Str in) {
    Buf out = {0}, back = {0};
    size_t max = 4u << 20;
    u8 how     = fuzz_byte(&in);
    if (how % 8 < 3) {
        Inflater* z = inflater_new((InflateFormat)(how % 8));
        bool extra;
        for (size_t at = 0; at < in.n && out.n < max; at += 7)
            if (inflater_feed(z, str_sub(in, at, MIN(at + 7, in.n)), &out, &extra))
                break;
        inflater_free(z);
        out.n = 0;
        size_t used;
        inflate_stream(in, (InflateFormat)(how % 8), &out, max, &used);
    } else if (how % 8 == 3)
        brotli_decode(in, &out, max);
    else if (how % 8 == 4)
        zstd_decode(in, &out, max);
    else {
        deflate_raw(in, &out);
        if (!inflate_raw(buf_str(&out), &back, in.n) || !str_eq(buf_str(&back), in))
            panic("what was packed unpacks differently");
    }
    buf_free(&out);
    buf_free(&back);
}

/**
 * Refuse to open a tab, as page host.
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param fg (bool)
 * @return (Page*)
 */
static Page* no_tab(void* ud, Str url, Str target, bool fg) {
    UNUSED(ud), UNUSED(url), UNUSED(target), UNUSED(fg);
    return NULL;
}

/**
 * Load a page, paint it, touch it and leave.
 * @param html (Str)
 * @param ms (f64) how long scripts and timers go on
 * @return (void)
 */
static void visit(Str html, f64 ms) {
    Browser* b = browser_new(&(BrowserConfig){.get_only = true});
    Page* p    = page_new(b, &(PageHost){.open = no_tab}, 400, 300, 1);
    Surface* s = surface_new(400, 300);
    page_load_html(p, html, S("http://127.0.0.1:9/dir/page.html"));
    page_run(p, ms);
    page_paint(p, s);
    MouseInfo m = {.x = 30, .y = 20, .detail = 1};
    page_mouse_move(p, &m);
    page_mouse_button(p, &m, true);
    page_mouse_button(p, &m, false);
    page_resize(p, 250, 300, 1);
    page_run(p, 5);
    page_paint(p, s);
    page_free(p);
    surface_free(s);
    browser_free(b);
}

/**
 * Read a feed, or a page that names one.
 * @param in (Str) a byte of what to do, a line for the content type, then the text
 * @return (void)
 */
static void run_feed(Str in) {
    u8 how   = fuzz_byte(&in);
    Str type = fuzz_line(&in);
    Feed f   = {0};
    feed_parse(in, how & 1, type, S("https://a.test/dir/feed"), 1.7e12, &f);
    feed_free(&f);
}

/**
 * Read a Content-Security-Policy and ask it about an address.
 * @param in (Str) a byte of what to do, a line for the address, then the policy
 * @return (void)
 */
static void run_csp(Str in) {
    static const char* const dest[] = {"script", "style", "image", "connect", "frame", "worker"};
    u8 how                          = fuzz_byte(&in);
    Str url                         = fuzz_line(&in);
    Url self                        = {0};
    if (!url_parse(S("https://a.test/dir/page"), NULL, &self))
        return;
    Csp* c = csp_add(NULL, in, &self, how & 1, how & 2);
    for (size_t i = 0; i < ARRAY_LEN(dest); i++)
        csp_allows(c, str_c(dest[i]), url, how & 4);
    csp_evals(c);
    csp_unref(c);
    url_free(&self);
}

/**
 * Open a page.
 * @param in (Str)
 * @return (void)
 */
static void run_page(Str in) { visit(in, 40); }

/**
 * Hand bytes to the interfaces of the platform that parse them.
 * @param in (Str) a byte for the first one to ask, then the bytes
 * @return (void)
 */
static void run_api(Str in) {
    static const char head
        [] = "<script>const u = Uint8Array.of(",
    tail[] =
        "), s = new TextDecoder('latin1').decode(u), n = s.indexOf('\\n'), "
        "a = s.slice(0, n), b = s.slice(n + 1), q = f => { try { const p = f(); if (p && p.catch) "
        "p.catch(() => {}); } catch {} }, T = [() => new Response(u, {headers: {'content-type': "
        "'multipart/form-data; boundary=x'}}).formData(), () => new Response(u, {headers: "
        "{'content-type': 'application/x-www-form-urlencoded'}}).formData(), () => new "
        "URLPattern(a, b).exec(b), () => new URLPattern({pathname: a}).exec({pathname: b}), () => "
        "createImageBitmap(new Blob([u])), () => new FontFace('f', u).load(), () => new "
        "Response(new Blob([u]).stream().pipeThrough(new "
        "DecompressionStream('gzip'))).arrayBuffer(), () => ['raw', 'pkcs8', 'spki'].forEach(k => "
        "[{name: 'RSA-OAEP', hash: 'SHA-256'}, {name: 'ECDSA', namedCurve: 'P-256'}, "
        "'Ed25519'].forEach(g => crypto.subtle.importKey(k, u, g, true, []).catch(() => {}))), () "
        "=> crypto.subtle.importKey('jwk', JSON.parse(s), {name: 'ECDH', namedCurve: 'P-256'}, "
        "true, []), () => new DOMParser().parseFromString(s, 'image/svg+xml'), () => { const d = "
        "document.createElement('div'); d.setHTML(a); d.innerHTML = b; document.body.append(d); }, "
        "() => { new Path2D(a); const c = new OffscreenCanvas(9, 9).getContext('2d'); c.font = a; "
        "c.filter = b; c.fillStyle = b; c.letterSpacing = a; c.fillText(b, 0, 9); }, () => { "
        "document.cookie = a; new DOMMatrix(b); CSS.registerProperty({name: '--p', syntax: a, "
        "inherits: false, initialValue: b}); }, () => Temporal.ZonedDateTime.from(a), () => new "
        "Intl.DateTimeFormat(a, {timeZone: b}).format(0), () => new Date(a) + "
        "Temporal.Duration.from(b), () => document.evaluate(a, document, null, 0), () => "
        "structuredClone(JSON.parse(s)), () => { const i = document.createElement('input'); for "
        "(i.type of ['date', 'time', 'week', 'month', 'color', 'number', 'email', 'url', "
        "'datetime-local', 'range']) { i.value = a; i.pattern = b; i.checkValidity(); } }, () => { "
        "document.body.animate(JSON.parse(s), {duration: 9, easing: a}); }];q(T[";
    u8 which = fuzz_byte(&in);
    Buf b    = {0};
    buf_puts(&b, S("<!DOCTYPE html><body>"));
    buf_puts(&b, str_c(head));
    for (size_t i = 0; i < in.n; i++)
        buf_printf(&b, i ? ",%d" : "%d", (u8)in.p[i]);
    buf_puts(&b, str_c(tail));
    buf_printf(&b, "%d %% T.length]);</script>", which);
    visit(buf_str(&b), 60);
    buf_free(&b);
}

static const Str html_seeds[] = {
    S("\0<!DOCTYPE html><title>x&amp;&notit;</title><table><b><tr><td>a<td>b</table><p><i><b>x"
      "</i>y</b><select><option>1<svg><desc><p>q</svg><template><tr></template>"),
    S("\3<script><!--<script></script>--></script><style>a</style><math><mi><p>x</math>"
      "<frameset><!--x--!><![CDATA[y]]><textarea>\nq</textarea><a href=x><a href='y' x=1 x=2>"),
};
static const Str xml_seeds[] = {
    S("//li[position()=2]/@*|id('d')//text()[contains(.,'x')]\n<?xml version='1.0'?><!DOCTYPE r "
      "[<!ENTITY e 'v&#x41;'><!ELEMENT r ANY><!ATTLIST r a CDATA 'd'>]><r xmlns:p='u' p:a='&e;'>"
      "<p:c/><![CDATA[x]]><!--y--><?pi z?></r>"),
    S("count(//*[@id])+sum(//li)*-2 mod 3>=substring-after('a','b')\n<a/>"),
};
static const Str text_seeds[] = {S("\2\x81\x30\x81\x30\xB0\xA1\xFE\x39"),
                                 S("\6\x1B$B\x30\x21\x1B(J\\\x1B(I1"),
                                 S("\x4F<meta charset=euc-kr>\xB0\xA1")};
static const Str css_seeds[]  = {
    S("@media (min-width:1px) and (hover){.a{color:red;margin:1px calc(2em + 3%);&:hover>b{--x:{a}"
      "}}}@supports (display:grid){p{grid:auto-flow/repeat(2,[a] 1fr)}}@keyframes k{0%,50%{top:0}"
      "to{top:1px}}*{animation:k 1s steps(2) infinite;transition:all .1s}"),
    S("@layer a,b.c;@container n (width>1px) and style(--v:3px){li::before{content:counter(i,x) "
      "attr(id)}}@counter-style x{system:cyclic;symbols:'a' '\\62'}@property --q{syntax:'<length>';"
      "inherits:false;initial-value:0px}@scope(.a)to(.b){:scope{width:var(--q,1px)}}@font-face{"
      "font-family:F;src:url(x)format('woff2');unicode-range:U+4??}"),
    S("div:has(> p:nth-child(2n+1 of .c)):not(#x,.y)|a,[data-x^='y' i]{background:url(a)0 0/cover,"
      "linear-gradient(in oklch,red 1%,hsl(from red h s l/.5));font:italic 1em/2 'A',serif;filter:"
      "blur(1px);transform:matrix(1,2,3,4,5,6)rotate(1turn);clip-path:path('M0 0L1 1z')}"),
};
static const Str query_seeds[] = {
    S("\0not screen and (min-width: 20em), (400px <= width < 90rem) or (resolution > 1.5dppx)"),
    S("\1(max-width: 50px) 10vw, calc(100vw - 2rem)"),
    S("\1(display: grid) and (not (--x: y)) or selector(a > b)"),
    S("\2ul > li:nth-last-of-type(-n+3):is(.a, :where(#b))::before, svg|*[a|='b' s] ~ :lang(de)"),
    S("\3color-mix(in lch longer hue, red 20%, color(display-p3 1 0 none / 50%))"),
    S("\3italic bold 12px/2 'A', serif"),
    S("\3margin: 1px auto; border: 1px solid; font: 1em x; grid-area: a / 1 / span 2"),
};
static const Str svg_seeds[] = {
    S("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 90 90'><defs><linearGradient id='g'>"
      "<stop offset='.5' stop-color='red'/></linearGradient><filter id='f'><feTurbulence "
      "baseFrequency='.1'/><feGaussianBlur stdDeviation='2'/><feColorMatrix type='saturate' "
      "values='.5'/></filter><clipPath id='c'><circle r='30'/></clipPath><mask id='m'><rect "
      "width='50' height='50' fill='#fff'/></mask><marker id='k' orient='auto'><path "
      "d='M0 0h5'/></marker></defs><g clip-path='url(#c)' mask='url(#m)' filter='url(#f)'><path "
      "d='M10 10a5 6 30 1 0 9 9q1 2 3 4t5 5C1 2 3 4 5 6zM0 0h9v9' fill='url(#g)' stroke='blue' "
      "stroke-dasharray='3 1' marker-mid='url(#k)'/><use href='#g' x='5'/><text x='1 2 3' dy='1'>"
      "ab<tspan rotate='5'>c</tspan></text></g></svg>"),
    S("<svg xmlns='http://www.w3.org/2000/svg' width='50%' height='2em'><pattern id='p' width='9' "
      "height='9' patternTransform='rotate(5) scale(2)'><rect width='4' "
      "height='4'/></pattern><rect "
      "rx='3' width='40' height='40' fill='url(#p)'/><polygon points='1,2 3 4,5'/><ellipse rx='5'/>"
      "<image href='data:image/gif;base64,R0lGODlhAQABAAAAACw=' width='5' height='5'/></svg>"),
};
static const Str js_seeds[] = {
    S("\0class A extends Array{#p=1;static{this.t=super.name}get #g(){return this.#p}m(o){return "
      "#p in o&&o.#g}async*[Symbol.iterator](){yield*super.values()}}new A(1,2).m(new A)"),
    S("\0var m=new Map([[1,{}],['k',2n**70n]]);for(var[k,v]of m){m.delete(k)}[...'a\\u{1F600}'].map"
      "((x,i)=>x+i).sort().join().replace(/(?<n>.)\\d/gu,'$<n>$&');JSON.parse('[1,{\"a\":null}]')"),
    S("\1import d,{e as f}from'x';export{f as g};export default class{};await 1;import.meta"),
    S("\2label:for(let i=0,j=9;i<j;i++){switch(i){case 1:continue label;default:try{if(i>3)break "
      "label}finally{j-=1}}}new Uint8Array(new ArrayBuffer(8,{maxByteLength:16})).subarray(1,5).set"
      "([1]);`a${1+`b`}`"),
};
static const Str wasm_seeds[] = {
    S("\0asm\1\0\0\0\1\7\1\x60\2\x7F\x7F\1\x7F\3\2\1\0\5\3\1\0\1\7\5\1\1"
      "f\0\0\x0A\x10\1\x0E\1\1"
      "\x7F\x20\0\x20\1\x6A\x21\2\x20\2\x28\2\0\x0B"),
    S("\0asm\1\0\0\0\1\5\1\x60\1\x7E\1\x7E\3\2\1\0\4\4\1\x70\0\2\6\6\1\x7E\1\x42\5\x0B\7\5\1\1g\0\0"
      "\x09\7\1\0\x41\0\x0B\1\0\x0A\x17\1\x15\0\x02\x40\x03\x40\x20\0\x50\x0D\1\x20\0\x42\1\x7D"
      "\x21\0\x0C\0\x0B\x0B\x23\0\x0B"),
};
static const Str regexp_seeds[] = {
    S("\0(a*)*b|(?=c)(?<!d)\\1[^\\w-z]{2,}?$\naaaaaaaaaaaaaaaaac"),
    S("\x10(?<n>\\p{L}|\\u{1F600})\\k<n>+[\xF8\x07-\xF8\xC0]\nabaa\xF8\xF9"),
    S("\x82[\\p{Emoji}--[a-c]&&\\q{ab|c}](?i:x)\\b\nXx c ab"),
    S("\5^(?:.|\\s)*?(\\d+)(?!\\1)$\n12\n\n34"),
};
static const Str font_none[]   = {S("\0\1\0\0\0\1\0\0\0\0\0\0cmap\0\0\0\0\0\0\0\x1C\0\0\0\0")};
static const Str image_seeds[] = {
    S("GIF89a\2\0\2\0\x80\0\0\xFF\0\0\0\0\xFF!\xF9\4\5\0\0\0\0,\0\0\0\0\2\0\2\0\0\2\3D\x02\5\0;"),
    S("BM\x3A\0\0\0\0\0\0\0\x36\0\0\0\x28\0\0\0\1\0\0\0\1\0\0\0\1\0\x18\0\0\0\0\0\4\0\0\0\0\0\0\0\0"
      "\0\0\0\0\0\0\0\0\0\0\0\1\2\3\0"),
};
static const Str pack_seeds[] = {S("\0\xF2\x48\xCD\xC9\xC9\x07\0"), S("\3\x0B\2\x80hello\3"),
                                 S("\4\x28\xB5\x2F\xFD\x20\5\x29\0\0hello"),
                                 S("\5hello hello hello hello"),
                                 S("\2\x1F\x8B\x08\0\0\0\0\0\0\3\x4B\4\0\x43\xBE\xB7\xE8\1\0\0\0")};
static const Str page_seeds[] = {
    S("<!DOCTYPE html><style>.g{display:grid;grid-template:1fr/repeat(3,auto)}td{float:left}#a::"
      "first-letter{font-size:3em}</style><div class=g><p id=a>text word<span style='position:"
      "absolute;inset:0'>x</span><table><tr><td rowspan=2>1<td>2</table></div><script>a.append(a"
      ".cloneNode(true));a.style.columns=3;a.getBoundingClientRect();a.remove()</script>"),
    S("<body contenteditable><select multiple size=2><option>a<option>b</select><ruby>a<rt>b</ruby>"
      "<ul style='writing-mode:vertical-rl;list-style:square inside'><li dir=rtl>\xD7\xA9 1 a"
      "</ul><details open><summary>s</summary><canvas></canvas><iframe srcdoc='<b>x'></iframe>"),
};
static const Str api_seeds[] = {
    S("\0--x\r\nContent-Disposition: form-data; name=\"a\"; filename=\"b\"\r\nContent-Type: "
      "x/y\r\n\r\nv\r\n--x--\r\n"),
    S("\1a=b&c=%20+d"),
    S("\2https://*.a.test/:id(\\d+)?/*\nhttps://b.a.test/5/x"),
    S("\3/{a}?/:b+\n/a/b/c"),
    S("\7\x30\x2A\x30\5\6\3\x2B\x65\x70\3\x21\0"
      "0123456789abcdef0123456789abcdef"),
    S("\x08{\"kty\":\"EC\",\"crv\":\"P-256\",\"x\":\"AA\",\"y\":\"AA\"}"),
    S("\x0A<b onclick=x>a</b>\n<table><script>1</script>"),
    S("\x0BM0 0L9 9Z\nblur(2px)"),
    S("\x0C"
      "a=b; path=/\ntranslate(1px,2px)"),
    S("\x0D"
      "2020-01-01T00:00[Europe/Vienna][u-ca=hebrew]\n"),
    S("\x0E"
      "de-AT-u-ca-buddhist-nu-arab\nAsia/Tokyo"),
    S("\x0FMon, 1 Jan 2020\nP1Y2M3DT4.5H"),
    S("\x10//p[1]\n"),
    S("\x11{\"a\":[1,null]}"),
    S("\x12"
      "2020-W05\n[a-z]+"),
    S("\x13[{\"opacity\":\"0\",\"offset\":0.5}]")};

static const Str feed_seeds[] = {
    S("\0application/rss+xml\n<rss><channel><title>t</title><item><title>a</title><link>/a</link>"
      "<guid>1</guid><pubDate>Sun, 06 Nov 1994 08:49:37 GMT</pubDate></item></channel></rss>"),
    S("\0application/atom+xml\n<feed xmlns='http://www.w3.org/2005/Atom' xml:base='/b/'><entry>"
      "<link href='x'/><updated>2027-01-02T10:00:00.5+01:00</updated></entry></feed>"),
    S("\0application/feed+json\n{\"version\":\"https://jsonfeed.org/version/1\",\"items\":[{"
      "\"id\":\"1\",\"url\":\"/a\",\"date_published\":\"2027-01-02T10:00:00Z\"}]}"),
    S("\0text/html\n<link rel=alternate type=application/rss+xml href=/f title=x><base href=/d/>"),
};
static const Str csp_seeds[] = {
    S("\0https://b.a.test:8443/x/y?q\ndefault-src 'self' *.a.test:* https://c.test/x/; "
      "script-src 'nonce-abc' 'sha256-47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWG3hSuFU=' "
      "'strict-dynamic' blob: data:; report-uri /r; sandbox allow-scripts; "
      "require-trusted-types-for 'script'; trusted-types a b, img-src http://[::1]:80/"),
};
#define TARGET(name) {#name, run_##name, name##_seeds, ARRAY_LEN(name##_seeds), NULL}

const FuzzTarget fuzz_targets[] = {TARGET(html),
                                   TARGET(xml),
                                   TARGET(text),
                                   TARGET(css),
                                   TARGET(query),
                                   TARGET(svg),
                                   TARGET(js),
                                   TARGET(wasm),
                                   TARGET(regexp),
                                   {"font", run_font, font_none, 1, NULL},
                                   TARGET(image),
                                   TARGET(pack),
                                   TARGET(page),
                                   TARGET(api),
                                   TARGET(feed),
                                   TARGET(csp),
                                   {0}};
