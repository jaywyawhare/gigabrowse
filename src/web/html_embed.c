#include "forms.h"
#include "fetch.h"

typedef struct Pic {
    int nw, nh;
    bool complete, broken, any;
} Pic;

/**
 * Ask the page for size and load state of an image; complete when there is no page.
 * @param e (Element*)
 * @return (Pic)
 */
static Pic pic(Element* e) {
    Pic p   = {.complete = true};
    Web* me = web_of_node(&e->n);
    if (!me || !me->page)
        return p;
    p.any = page_image_surface(me->page, e, &p.nw, &p.nh, &p.complete, &p.broken) != NULL;
    return p;
}

/**
 * Return width or height of an image in CSS px: as laid out, from the attribute, or natural.
 * @param e (Element*)
 * @param height (bool)
 * @param p (Pic)
 * @return (u32)
 */
static u32 rendered(Element* e, bool height, Pic p) {
    f32 a, b;
    if (web_content_size(web_of_node(&e->n), e, &a, &b))
        return (u32)MAX(0, lroundf(height ? b : a));
    i64 n;
    if (web_parse_long(el_get(e, height ? A_height : A_width), &n) && n >= 0 && n <= INT32_MAX)
        return (u32)n;
    return (u32)MAX(0, height ? p.nh : p.nw);
}

WEB_GET(HTMLImageElement, width) { return js_number(rendered(ELEM, false, pic(ELEM))); }

WEB_GET(HTMLImageElement, height) { return js_number(rendered(ELEM, true, pic(ELEM))); }

/**
 * Setter of a reflected unsigned long: values above INT32_MAX become 0.
 * @param w (WCall*)
 * @param a (Atom)
 * @return (JSValue)
 */
static JSValue set_dim(WCall* w, Atom a) {
    char t[24];
    int n = snprintf(t, sizeof t, "%u", w->a[0].ul > INT32_MAX ? 0u : (unsigned)w->a[0].ul);
    el_set(ELEM, a, str_n(t, (size_t)n));
    return JS_UNDEFINED;
}

WEB_SET(HTMLImageElement, width) { return set_dim(w, A_width); }

WEB_SET(HTMLImageElement, height) { return set_dim(w, A_height); }

WEB_GET(HTMLImageElement, naturalWidth) { return js_int(pic(ELEM).nw); }

WEB_GET(HTMLImageElement, naturalHeight) { return js_int(pic(ELEM).nh); }

WEB_GET(HTMLImageElement, complete) {
    if (!el_has(ELEM, A_srcset) && (!el_has(ELEM, A_src) || !el_get(ELEM, A_src).n)) {
        Node* p = NODE->parent;
        if (!p || !el_is(p, T_picture))
            return JS_TRUE;
    }
    return js_bool(pic(ELEM).complete);
}

WEB_GET(HTMLImageElement, currentSrc) {
    Web* me = web_of_node(NODE);
    return web_empty_str(w->w, me && me->page ? page_image_src(me->page, ELEM) : S(""));
}

/**
 * Return the x or y property of an image.
 * @param w (WCall*)
 * @param y (bool)
 * @return (JSValue)
 */
static JSValue image_xy(WCall* w, bool y) {
    i32 a = 0, b = 0;
    web_image_xy(web_of_node(NODE), ELEM, &a, &b);
    return js_int(y ? b : a);
}

WEB_GET(HTMLImageElement, x) { return image_xy(w, false); }

WEB_GET(HTMLImageElement, y) { return image_xy(w, true); }

/**
 * decode() settles once the bitmap is there, which is when the image is complete.
 * @param w (Web*)
 * @param pair (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void decode_look(Web* w, JSValue pair, void* ud) {
    JSValue img = js_get_index(w->cx, pair, 0), promise = js_get_index(w->cx, pair, 1),
            src = js_get_index(w->cx, pair, 2);
    Element* e  = (Element*)web_unwrap_node(img);
    if (!e)
        return;
    Pic p     = pic(e);
    bool same = js_strict_equals(src, web_str(w, el_get(e, A_src)));
    if (same && !p.complete && web_active(w)) {
        web_post_task(w, decode_look, pair, NULL, 15);
        return;
    }
    if (same && p.complete && !p.broken && p.any)
        js_resolve(w->cx, promise, JS_UNDEFINED);
    else
        js_reject(
            w->cx, promise,
            web_dom_exception(w, S("EncodingError"), S("The source image cannot be decoded.")));
}

WEB_OP(HTMLImageElement, decode) {
    JSValue p = js_promise_new(w->cx), a[3] = {w->this_val, p, web_str(w->w, el_get(ELEM, A_src))};
    web_post_task(w->w, decode_look, js_array(w->cx, a, 3), NULL, 0);
    return p;
}

/**
 * Make an HTML element without a parent in the window's document.
 * @param w (WCall*)
 * @param tag (Atom)
 * @return (Element*)
 */
static Element* made(WCall* w, Atom tag) { return el_new(w->w->doc, NS_HTML, tag); }

WEB_FACTORY(HTMLImageElement) {
    Element* e = made(w, T_img);
    JSValue v  = web_construct_node(w, &e->n);
    char b[16];
    if (w->a[0].has) {
        snprintf(b, sizeof b, "%u", w->a[0].u);
        el_set(e, A_width, str_c(b));
    }
    if (w->a[1].has) {
        snprintf(b, sizeof b, "%u", w->a[1].u);
        el_set(e, A_height, str_c(b));
    }
    return v;
}

/**
 * Tell whether e is an <input type=image>.
 * @param e (const Element*)
 * @return (bool)
 */
static bool image_button(const Element* e) { return control_type(e) == CTL_IMAGE; }

WEB_GET(HTMLInputElement, width) {
    return js_number(image_button(ELEM) ? rendered(ELEM, false, pic(ELEM)) : 0);
}

WEB_GET(HTMLInputElement, height) {
    return js_number(image_button(ELEM) ? rendered(ELEM, true, pic(ELEM)) : 0);
}

WEB_SET(HTMLInputElement, width) {
    char b[16];
    snprintf(b, sizeof b, "%u", w->a[0].u <= INT32_MAX ? w->a[0].u : 0);
    el_set(ELEM, A_width, str_c(b));
    return JS_UNDEFINED;
}

WEB_SET(HTMLInputElement, height) {
    char b[16];
    snprintf(b, sizeof b, "%u", w->a[0].u <= INT32_MAX ? w->a[0].u : 0);
    el_set(ELEM, A_height, str_c(b));
    return JS_UNDEFINED;
}

/**
 * Parse the href of the link `this`; false when missing or invalid.
 * @param w (WCall*)
 * @param u (Url*)
 * @return (bool) the caller frees u
 */
static bool link_url(WCall* w, Url* u) {
    if (!el_has(ELEM, A_href))
        return false;
    Buf b = {0};
    bool ok =
        web_resolve_url(NODE->doc, el_get(ELEM, A_href), &b) && url_parse(buf_str(&b), NULL, u);
    buf_free(&b);
    return ok;
}

/**
 * Getter of one part of a link's URL; ":" as protocol and "" otherwise when there is no URL.
 * @param w (WCall*)
 * @param k (UrlPart)
 * @return (JSValue)
 */
static JSValue link_get(WCall* w, UrlPart k) {
    Url u = {0};
    if (!link_url(w, &u))
        return web_str(w->w, k == URL_PROTOCOL ? S(":") : S(""));
    Buf b = {0};
    switch (k) {
    case URL_PROTOCOL:
        buf_printf(&b, STR_FMT ":", STR_ARG(u.scheme));
        break;
    case URL_USERNAME:
        buf_puts(&b, u.username);
        break;
    case URL_PASSWORD:
        buf_puts(&b, u.password);
        break;
    case URL_HOST:
        buf_puts(&b, u.host);
        if (u.port >= 0)
            buf_printf(&b, ":%d", u.port);
        break;
    case URL_HOSTNAME:
        buf_puts(&b, u.host);
        break;
    case URL_PORT:
        if (u.port >= 0)
            buf_printf(&b, "%d", u.port);
        break;
    case URL_PATHNAME:
        buf_puts(&b, u.path);
        break;
    case URL_SEARCH:
        if (u.query.n)
            buf_printf(&b, "?" STR_FMT, STR_ARG(u.query));
        break;
    case URL_HASH:
        if (u.fragment.n)
            buf_printf(&b, "#" STR_FMT, STR_ARG(u.fragment));
        break;
    default:
        break;
    }
    JSValue v = web_empty_str(w->w, buf_str(&b));
    buf_free(&b);
    url_free(&u);
    return v;
}

/**
 * Setter of one part of a link's URL: rewrites href, or does nothing without a valid URL.
 * @param w (WCall*)
 * @param k (UrlPart)
 * @return (JSValue)
 */
static JSValue link_set(WCall* w, UrlPart k) {
    Url u = {0};
    if (!link_url(w, &u))
        return JS_UNDEFINED;
    url_set(&u, k, w->a[0].s);
    el_set(ELEM, A_href, u.href);
    url_free(&u);
    return JS_UNDEFINED;
}

/**
 * Getter of a link's href: resolved, or as written when it does not parse.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue link_href(WCall* w) {
    if (!el_has(ELEM, A_href))
        return web_str(w->w, S(""));
    Buf b = {0};
    web_resolve_url(NODE->doc, el_get(ELEM, A_href), &b);
    JSValue v = web_empty_str(w->w, buf_str(&b));
    buf_free(&b);
    return v;
}

/**
 * Getter of a link's origin, "" without a valid URL.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue link_origin(WCall* w) {
    Url u = {0};
    Buf b = {0};
    if (link_url(w, &u)) {
        url_origin(&u, &b);
        url_free(&u);
    }
    JSValue v = web_empty_str(w->w, buf_str(&b));
    buf_free(&b);
    return v;
}

#define PART(I, name, k)                                                                           \
    WEB_GET(I, name) { return link_get(w, k); }                                                    \
    WEB_SET(I, name) { return link_set(w, k); }
// clang-format off
#define LINK(I)                                                                                    \
    WEB_GET(I, href) { return link_href(w); }                                                      \
    WEB_SET(I, href) {                                                                             \
        el_set(ELEM, A_href, w->a[0].s);                                                           \
        return JS_UNDEFINED;                                                                       \
    }                                                                                              \
    WEB_GET(I, origin) { return link_origin(w); }                                                  \
    PART(I, protocol, URL_PROTOCOL)                                                                \
    PART(I, username, URL_USERNAME)                                                                \
    PART(I, password, URL_PASSWORD)                                                                \
    PART(I, host, URL_HOST)                                                                        \
    PART(I, hostname, URL_HOSTNAME)                                                                \
    PART(I, port, URL_PORT)                                                                        \
    PART(I, pathname, URL_PATHNAME)                                                                \
    PART(I, search, URL_SEARCH)                                                                    \
    PART(I, hash, URL_HASH)
// clang-format on
LINK(HTMLAnchorElement)
LINK(HTMLAreaElement)

WEB_GET(HTMLBaseElement, href) {
    Buf b    = {0};
    Str v    = el_get(ELEM, A_href);
    Url base = {0}, u = {0};
    Document* d = NODE->doc;
    Str kept    = web_doc(d)->fallback_base;
    Str fb      = kept.n ? kept : d->url;
    bool have   = url_parse(fb, NULL, &base);
    if (url_parse(v, have ? &base : NULL, &u)) {
        buf_puts(&b, u.href);
        url_free(&u);
    } else
        buf_puts(&b, v);
    if (have)
        url_free(&base);
    JSValue r = web_empty_str(w->w, buf_str(&b));
    buf_free(&b);
    return r;
}

WEB_SET(HTMLBaseElement, href) {
    el_set(ELEM, A_href, w->a[0].s);
    return JS_UNDEFINED;
}

/**
 * Collection filter: <area> elements.
 * @param e (Element*)
 * @param root (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool is_area(Element* e, Node* root, void* ud) { return el_is(&e->n, T_area); }

WEB_GET(HTMLMapElement, areas) {
    static const char k;
    JSValue v = *web_same(w->w, NODE, WI_Element, &k);
    if (!v) {
        v = web_collection_filter(w->w, WI_HTMLCollection, NODE, is_area, NULL);
        *web_same(w->w, NODE, WI_Element, &k) = v;
    }
    return v;
}

WEB_OP(HTMLEmbedElement, getSVGDocument) { return JS_NULL; }

WEB_GET(HTMLMarqueeElement, loop) {
    i64 n;
    return js_int(
        web_parse_long(el_get(ELEM, ATOM("loop")), &n) && (n > 0 && n <= INT32_MAX) ? (i32)n : -1);
}

WEB_SET(HTMLMarqueeElement, loop) {
    if (w->a[0].i <= 0 && w->a[0].i != -1)
        return web_fail(w, "IndexSizeError", "The provided value (%d) is neither positive nor -1.",
                        w->a[0].i);
    char b[16];
    snprintf(b, sizeof b, "%d", w->a[0].i);
    el_set(ELEM, ATOM("loop"), str_c(b));
    return JS_UNDEFINED;
}

WEB_OP(HTMLMarqueeElement, start) { return JS_UNDEFINED; }

WEB_OP(HTMLMarqueeElement, stop) { return JS_UNDEFINED; }

WEB_FACTORY(HTMLAudioElement) {
    Element* e = made(w, T_audio);
    JSValue v  = web_construct_node(w, &e->n);
    el_set(e, ATOM("preload"), S("auto"));
    if (w->a[0].has)
        el_set(e, A_src, w->a[0].s);
    return v;
}
