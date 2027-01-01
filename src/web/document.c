#include "internal.h"
#include "os.h"
#include <time.h>

/**
 * Replace an owned string by a copy of v, unless they are equal.
 * @param slot (Str*)
 * @param v (Str)
 * @return (void)
 */
static void put_url(Str* slot, Str v) {
    if (str_eq(*slot, v))
        return;
    free((char*)slot->p);
    *slot = (Str){str_dupz(v), v.n};
}

/**
 * Document.base_url is kept by us: the first <base href>, else the document's URL (or its creator's
 * base for about: documents).
 * @param d (Document*)
 * @return (void)
 */
void web_update_base(Document* d) {
    if (d->template_owner)
        return;
    WebDocData* x = web_doc(d);
    bool about    = str_starts(d->url, S("about:"));
    if (!x->base_known) {
        x->base_known = true;
        if (about && !str_starts(d->base_url, S("about:")))
            x->fallback_base = (Str){str_dupz(d->base_url), d->base_url.n};
    }
    Str base    = about && x->fallback_base.n ? x->fallback_base : d->url;
    Element* el = NULL;
    for (Node* n = d->n.first; n && !el; n = node_next(n, &d->n))
        if (el_is(n, T_base) && el_attr_ns((Element*)n, 0, A_href))
            el = (Element*)n;
    if (el) {
        Url b, u;
        bool ok = url_parse(base, NULL, &b);
        if (url_parse(el_get(el, A_href), ok ? &b : NULL, &u)) {
            if (!str_eq(u.scheme, S("data")) && !str_eq(u.scheme, S("javascript")))
                put_url(&d->base_url, u.href);
            else
                put_url(&d->base_url, base);
            url_free(&u);
        } else
            put_url(&d->base_url, base);
        if (ok)
            url_free(&b);
    } else
        put_url(&d->base_url, base);
}

/**
 * Append the base URL of a document; templates use that of their owner.
 * @param d (Document*)
 * @param out (Buf*)
 * @return (void)
 */
void web_doc_base_url(Document* d, Buf* out) {
    if (d->template_owner)
        d = d->template_owner;
    buf_puts(out, d->base_url);
}

/**
 * Append url resolved against the document's base; false: not valid, appended as it is.
 * @param d (Document*)
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool web_resolve_url(Document* d, Str url, Buf* out) {
    if (d->template_owner)
        d = d->template_owner;
    Url b, u;
    bool based = url_parse(d->base_url, NULL, &b),
         ok    = url_parse_enc(url, based ? &b : NULL, d->encoding.n ? d->encoding.p : "UTF-8", &u);
    buf_puts(out, ok ? u.href : url);
    if (ok)
        url_free(&u);
    if (based)
        url_free(&b);
    return ok;
}

#define PAGE_DOC (w->w->doc == DOC && w->w->page)

WEB_CTOR(Document) {
    Document* d   = web_doc_new(w->w, false);
    JSValue proto = web_ctor_proto(w);
    if (js_is_exception(proto))
        return proto;
    JSValue v = web_node_object(w->w, WI_Document, d, proto);
    web_node_wrapped(&d->n, v);
    return v;
}

WEB_CLASS(XMLDocument, .legacy = NULL);
WEB_EXPOSE(XMLDocument)

/**
 * Read ElementCreationOptions; *reg is 0 when not given, JS_NULL for null.
 * @param w (WCall*)
 * @param o (const WVal*)
 * @param is (Atom*)
 * @param reg (JSValue*)
 * @return (bool) false: threw
 */
static bool options(WCall* w, const WVal* o, Atom* is, JSValue* reg) {
    *is  = 0;
    *reg = 0;
    if (o->kind != WT_DICT)
        return true;
    const WVal *i = &o->dict[WD_ElementCreationOptions_is],
               *r = &o->dict[WD_ElementCreationOptions_customElementRegistry];
    if (i->has)
        *is = atom(i->s);
    if (r->has && i->has) {
        web_fail(w, "NotSupportedError",
                 "'is' and 'customElementRegistry' cannot be used together.");
        return false;
    }
    if (r->has)
        *reg = js_is_object(r->v) ? r->v : JS_NULL;
    return true;
}

/**
 * Return the atom of the HTML namespace URI.
 * @return (Atom)
 */
static Atom html_ns(void) {
    static Atom a;
    if (!a)
        a = atom(ns_uri(NS_HTML));
    return a;
}

WEB_OP(Document, createElement) {
    Str s = w->a[0].s;
    if (!web_valid_element_name(s))
        return web_fail(w, "InvalidCharacterError",
                        "The tag name provided ('" STR_FMT "') is not a valid name.", STR_ARG(s));
    Atom is;
    JSValue reg;
    if (!options(w, &w->a[1], &is, &reg))
        return JS_EXCEPTION;
    Document* d = DOC;
    Atom name   = atom(d->is_html ? web_lower(w, s) : s);
    bool html   = d->is_html || str_eq(d->content_type, S("application/xhtml+xml"));
    WebQName q  = {.local = name, .name = name, .ns = html ? html_ns() : 0};
    return web_wrap_node(w->w, &web_create_element(w->w, d, &q, is, reg, true)->n);
}

WEB_OP(Document, createElementNS) {
    WebQName q;
    Atom is;
    JSValue reg;
    if (!web_split_name(w, &w->a[0], w->a[1].s, false, &q) || !options(w, &w->a[2], &is, &reg))
        return JS_EXCEPTION;
    return web_wrap_node(w->w, &web_create_element(w->w, DOC, &q, is, reg, true)->n);
}

WEB_OP(Document, createDocumentFragment) { return web_wrap_node(w->w, fragment_new(DOC)); }

WEB_OP(Document, createTextNode) { return web_wrap_node(w->w, text_new(DOC, w->a[0].s)); }

WEB_OP(Document, createComment) { return web_wrap_node(w->w, comment_new(DOC, w->a[0].s)); }

WEB_OP(Document, createCDATASection) {
    if (DOC->is_html)
        return web_fail(w, "NotSupportedError",
                        "This operation is not supported for HTML documents.");
    if (str_find(w->a[0].s, S("]]>")) >= 0)
        return web_fail(
            w, "InvalidCharacterError",
            "String cannot contain ']]>' since that is the end delimiter of a CData section.");
    return web_wrap_node(w->w, cdata_new(DOC, w->a[0].s));
}

/**
 * Tell whether c may start an XML Name (NameStartChar).
 * @param c (u32)
 * @return (bool)
 */
static bool name_start(u32 c) {
    static const u32 ranges[][2] = {{0xC0, 0xD6},     {0xD8, 0xF6},     {0xF8, 0x2FF},
                                    {0x370, 0x37D},   {0x37F, 0x1FFF},  {0x200C, 0x200D},
                                    {0x2070, 0x218F}, {0x2C00, 0x2FEF}, {0x3001, 0xD7FF},
                                    {0xF900, 0xFDCF}, {0xFDF0, 0xFFFD}, {0x10000, 0xEFFFF}};
    if (c < 128)
        return c == ':' || c == '_' || ch_alpha((int)c);
    for (size_t i = 0; i < ARRAY_LEN(ranges); i++)
        if (c >= ranges[i][0] && c <= ranges[i][1])
            return true;
    return false;
}

/**
 * Tell whether c may follow in an XML Name but not start it.
 * @param c (u32)
 * @return (bool)
 */
static bool name_extra(u32 c) {
    return c == '-' || c == '.' || (c < 128 && ch_digit((int)c)) || c == 0xB7 ||
           (c >= 0x300 && c <= 0x36F) || c == 0x203F || c == 0x2040;
}

/**
 * Tell whether s is an XML Name.
 * @param s (Str)
 * @return (bool)
 */
static bool pi_name(Str s) {
    const char *p = s.p, *end = s.p + s.n;
    for (bool first = true; p < end; first = false) {
        u32 c = utf8_next(&p, end);
        if (!name_start(c) && (first || !name_extra(c)))
            return false;
    }
    return s.n > 0;
}

WEB_OP(Document, createProcessingInstruction) {
    if (!pi_name(w->a[0].s))
        return web_fail(w, "InvalidCharacterError",
                        "The target provided ('" STR_FMT "') is not a valid name.",
                        STR_ARG(w->a[0].s));
    if (str_find(w->a[1].s, S("?>")) >= 0)
        return web_fail(w, "InvalidCharacterError",
                        "The data provided ('" STR_FMT "') contains '?>'.", STR_ARG(w->a[1].s));
    return web_wrap_node(w->w, pi_new(DOC, w->a[0].s, w->a[1].s));
}

WEB_OP(Document, importNode) {
    Node* n       = w->a[0].p;
    const WVal* o = &w->a[1];
    bool deep     = o->kind == WT_BOOL && o->b;
    JSValue reg   = JS_NULL;
    if (o->kind == WT_DICT) {
        deep = !o->dict[WD_ImportNodeOptions_selfOnly].b;
        if (o->dict[WD_ImportNodeOptions_customElementRegistry].has)
            reg = o->dict[WD_ImportNodeOptions_customElementRegistry].v;
    }
    if (n->type == NODE_DOCUMENT || n->is_shadow_root)
        return web_fail(w, "NotSupportedError",
                        "The node provided is a %s, which may not be imported.",
                        n->is_shadow_root ? "shadow root" : "document");
    if (n->type == NODE_ATTR) {
        AttrNode* x = (AttrNode*)n;
        Str v       = x->owner ? el_attr_ns(x->owner, x->ns_uri, x->local)->value : x->value;
        return web_attr_new(w->w, DOC, x->name, x->local, x->prefix, x->ns_uri, v);
    }
    return web_wrap_node(w->w, web_clone_node(w->w, n, DOC, deep, reg));
}

WEB_OP(Document, adoptNode) {
    Node* n = w->a[0].p;
    if (n->type == NODE_DOCUMENT)
        return web_fail(w, "NotSupportedError",
                        "The node provided is of type '#document', which may not be adopted.");
    if (n->is_shadow_root)
        return web_fail(w, "HierarchyRequestError",
                        "The node provided is a shadow root, which may not be adopted.");
    if (n->type == NODE_ATTR) {
        AttrNode* x = (AttrNode*)n;
        if (x->owner)
            el_remove_attr_ns(x->owner, x->ns_uri, x->local);
    }
    web_adopt(w->w, n, DOC);
    return w->a[0].v;
}

WEB_OP(Document, createAttribute) {
    if (!web_valid_attr_name(w->a[0].s))
        return web_fail(w, "InvalidCharacterError",
                        "The localName provided ('" STR_FMT "') contains an invalid character.",
                        STR_ARG(w->a[0].s));
    Atom a = atom(DOC->is_html ? web_lower(w, w->a[0].s) : w->a[0].s);
    return web_attr_new(w->w, DOC, a, a, 0, 0, S(""));
}

WEB_OP(Document, createAttributeNS) {
    WebQName q;
    return web_split_name(w, &w->a[0], w->a[1].s, true, &q)
               ? web_attr_new(w->w, DOC, q.name, q.local, q.prefix, q.ns, S(""))
               : JS_EXCEPTION;
}

typedef struct Impl {
    WebObj o;
    JSValue doc;
} Impl;

/**
 * Mark the document of a DOMImplementation.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void impl_trace(JSTracer* t, void* p) { js_trace(t, ((Impl*)p)->doc); }

WEB_CLASS(DOMImplementation, .trace = impl_trace);

WEB_GET(Document, implementation) {
    Impl* i = web_obj_new(w->w, WI_DOMImplementation, sizeof *i);
    i->doc  = w->this_val;
    return i->o.self;
}

#define IMPL_DOC ((Document*)web_unwrap_node(((Impl*)w->self)->doc))
#define IMPL_W (((Impl*)w->self)->o.w)

WEB_OP(DOMImplementation, createDocumentType) {
    if (!web_valid_doctype_name(w->a[0].s))
        return web_fail(w, "InvalidCharacterError",
                        "The qualified name provided ('" STR_FMT
                        "') contains an invalid character.",
                        STR_ARG(w->a[0].s));
    return web_wrap_node(IMPL_W, doctype_new(IMPL_DOC, w->a[0].s, w->a[1].s, w->a[2].s));
}

WEB_OP(DOMImplementation, createDocument) {
    WebQName q = {0};
    if (w->a[1].s.n && !web_split_name(w, &w->a[0], w->a[1].s, false, &q))
        return JS_EXCEPTION;
    Document* d                 = web_doc_new(IMPL_W, false);
    web_doc(d)->is_xml_document = true;
    JSValue v                   = web_wrap_node(IMPL_W, &d->n);
    Str ns                      = w->a[0].kind == WT_UNDEF ? S("") : w->a[0].s;
    if (str_eq(ns, ns_uri(NS_HTML))) {
        put_url(&d->content_type, S("application/xhtml+xml"));
        d->is_xhtml = true;
    } else if (str_eq(ns, ns_uri(NS_SVG)))
        put_url(&d->content_type, S("image/svg+xml"));
    if (w->a[2].p)
        web_insert_node(IMPL_W, &d->n, w->a[2].p, NULL);
    if (q.name)
        web_insert_node(IMPL_W, &d->n, &web_create_element(IMPL_W, d, &q, 0, JS_NULL, false)->n,
                        NULL);
    return v;
}

WEB_OP(DOMImplementation, createHTMLDocument) {
    Document* d = web_doc_new(IMPL_W, true);
    node_append(&d->n, doctype_new(d, S("html"), S(""), S("")));
    Element *html = el_new(d, NS_HTML, T_html), *head = el_new(d, NS_HTML, T_head);
    node_append(&d->n, &html->n);
    node_append(&html->n, &head->n);
    if (w->a[0].has) {
        Element* t = el_new(d, NS_HTML, T_title);
        node_append(&head->n, &t->n);
        node_append(&t->n, text_new(d, w->a[0].s));
    }
    node_append(&html->n, &el_new(d, NS_HTML, T_body)->n);
    return web_wrap_node(IMPL_W, &d->n);
}

WEB_OP(DOMImplementation, hasFeature) { return JS_TRUE; }

WEB_GET(Document, URL) { return web_str(w->w, DOC->url); }

WEB_GET(Document, documentURI) { return web_str(w->w, DOC->url); }

WEB_GET(Document, compatMode) {
    return web_str(w->w, DOC->quirks == QUIRKS_YES ? S("BackCompat") : S("CSS1Compat"));
}

WEB_GET(Document, characterSet) { return web_str(w->w, DOC->encoding); }

WEB_GET(Document, charset) { return web_str(w->w, DOC->encoding); }

WEB_GET(Document, inputEncoding) { return web_str(w->w, DOC->encoding); }

WEB_GET(Document, contentType) { return web_str(w->w, DOC->content_type); }

WEB_GET(Document, doctype) {
    Node* n = NODE->first;
    while (n && n->type != NODE_DOCTYPE)
        n = n->next;
    return web_wrap_node(w->w, n);
}

WEB_GET(Document, documentElement) { return web_wrap_node(w->w, (Node*)doc_element(DOC)); }

WEB_GET(Document, rootElement) {
    Element* e = doc_element(DOC);
    return web_wrap_node(w->w, e && el_is_svg(&e->n, T_svg) ? &e->n : NULL);
}

WEB_GET(Document, referrer) { return web_str(w->w, PAGE_DOC ? page_referrer(w->w->page) : S("")); }

/**
 * about:blank and about:srcdoc speak for the page that made them.
 * @param w (WCall*)
 * @param u (Url*)
 * @return (bool)
 */
static bool parse_doc_url(WCall* w, Url* u) {
    if (!PAGE_DOC)
        return false;
    return url_parse(str_starts(DOC->url, S("about:")) && w->w->page &&
                             !page_sandboxed_origin(w->w->page)
                         ? page_origin(w->w->page)
                         : DOC->url,
                     NULL, u);
}

/**
 * A sandboxed frame shows a page of this address but does not speak for it.
 * @param w (WCall*)
 * @return (bool)
 */
static bool cookies_denied(WCall* w) {
    return PAGE_DOC && page_sandboxed_origin(w->w->page) && str_starts(DOC->url, S("http"));
}

/**
 * Does a page of another site hold this one, however far up?
 * @param p (Page*)
 * @param u (const Url*)
 * @return (bool)
 */
static bool cross_site_ancestor(Page* p, const Url* u) {
    bool cross = false;
    for (Page* q = page_parent(p); q && !cross; q = page_parent(q)) {
        Url a;
        cross = !url_parse(page_origin(q), NULL, &a);
        if (!cross) {
            cross = !url_same_site(&a, u);
            url_free(&a);
        }
    }
    return cross;
}

/**
 * Append the origin, and for a frame inside another site also the site of the top-level page,
 * unless the user turned that off there.
 * @param p (Page*) or NULL
 * @param out (Buf*) that ends with the origin
 * @param start (size_t) where that begins
 * @return (void)
 */
static void partition(Page* p, Buf* out, size_t start) {
    Url u, t;
    if (p && page_bare(p) && !str_eq(str_sub(buf_str(out), start, out->n), S("null"))) {
        buf_printf(out, "^" STR_FMT, STR_ARG(page_top_origin(p)));
        return;
    }
    if (!p || !page_parent(p) || !url_parse(str_sub(buf_str(out), start, out->n), NULL, &u))
        return;
    Str top = page_origin(page_top(p));
    if (cross_site_ancestor(p, &u) &&
        (!page_browser(p) || net_protection(browser_net(page_browser(p)), top))) {
        buf_putc(out, '^');
        if (url_parse(top, NULL, &t)) {
            Str d = psl_registrable_domain(t.host);
            buf_printf(out, STR_FMT "://" STR_FMT, STR_ARG(t.scheme), STR_ARG(d.n ? d : t.host));
            url_free(&t);
        } else
            buf_printf(out, "null %llu", (unsigned long long)page_origin_serial(page_top(p)));
    }
    url_free(&u);
}

/**
 * What a document of an origin has as its storage key when it is in a page: see partition; in a
 * browser that is apart from the others also its number.
 * @param p (Page*) or NULL
 * @param origin (Str)
 * @param out (Buf*)
 * @return (void)
 */
void web_storage_key_at(Page* p, Str origin, Buf* out) {
    size_t start = out->n;
    buf_puts(out, origin);
    partition(p, out, start);
    Browser* b = p ? page_browser(p) : NULL;
    u32 serial = b ? net_serial(browser_net(b)) : 0;
    if (serial && !str_eq(str_sub(buf_str(out), start, out->n), S("null")))
        buf_printf(out, "^^%u", serial);
}

/**
 * What storage, databases, locks and channels are kept by: see web_storage_key_at.
 * @param w (Web*)
 * @param out (Buf*)
 * @return (void)
 */
void web_storage_key(Web* w, Buf* out) {
    if (w->worker) {
        buf_puts(out, web_worker_key(w->worker));
        return;
    }
    Buf o = {0};
    web_origin(w, &o);
    web_storage_key_at(w->page, buf_str(&o), out);
    buf_free(&o);
}

/**
 * The jar as this page's script sees it: reading (out), or writing one Set-Cookie line.
 * @param me (Web*)
 * @param out (Buf*)
 * @param line (Str)
 * @return (bool)
 */
bool web_cookies(Web* me, Buf* out, Str line) {
    Page* p = me->page;
    if (!p || !me->doc || !page_browser(p) || !web_active(me))
        return false;
    Url u;
    if (page_sandboxed_origin(p) ||
        !url_parse(str_starts(me->doc->url, S("about:")) ? page_origin(p) : me->doc->url, NULL, &u))
        return false;
    bool ok = str_starts(u.scheme, S("http"));
    if (ok) {
        bool cross  = cross_site_ancestor(p, &u);
        Net* n      = browser_net(page_browser(p));
        bool barred = !page_may_ask_storage(p);
        if (out)
            cookies_frame_get(n, &u, page_top_origin(p), cross, barred, out);
        else
            cookies_frame_set(n, &u, page_top_origin(p), cross, barred, line);
        if (!out)
            web_kept(me);
    }
    url_free(&u);
    return ok;
}

WEB_GET(Document, cookie) {
    Buf b = {0};
    if (cookies_denied(w))
        return web_fail(w, "SecurityError",
                        "The document is sandboxed and lacks the 'allow-same-origin' flag.");
    if (PAGE_DOC)
        web_cookies(w->w, &b, (Str){0});
    JSValue v = web_str(w->w, b.n ? buf_str(&b) : S(""));
    buf_free(&b);
    return v;
}

WEB_SET(Document, cookie) {
    if (cookies_denied(w))
        return web_fail(w, "SecurityError",
                        "The document is sandboxed and lacks the 'allow-same-origin' flag.");
    if (PAGE_DOC && web_cookies(w->w, NULL, w->a[0].s))
        web_cookies_changed(w->w);
    return JS_UNDEFINED;
}

WEB_GET(Document, domain) {
    Document* d    = w->w->doc && !PAGE_DOC ? w->w->doc : DOC;
    const Str* set = web_domain(w->w);
    if (set && set->p)
        return web_str(w->w, *set);
    Url u;
    if (!w->w->page ||
        !url_parse(str_starts(d->url, S("about:")) && !page_sandboxed_origin(w->w->page)
                       ? page_origin(w->w->page)
                       : d->url,
                   NULL, &u))
        return js_string(w->cx, S(""));
    JSValue v = web_str(w->w, u.host);
    url_free(&u);
    return v;
}

WEB_SET(Document, domain) {
    Url u, v;
    if (!parse_doc_url(w, &u))
        return web_fail(w, "SecurityError", "A browsing context is required to set a domain.");
    if (w->w->page && (page_sandboxed_origin(w->w->page) || page_in_sandbox(w->w->page))) {
        url_free(&u);
        return web_fail(w, "SecurityError", "Assignment is forbidden for sandboxed iframes.");
    }
    Str given = w->a[0].s, now = u.host;
    Str* set = web_domain(w->w);
    if (set && set->p)
        now = *set;
    Buf b = {0};
    buf_puts(&b, u.scheme);
    buf_puts(&b, S("://"));
    buf_puts(&b, given);
    buf_puts(&b, S("/"));
    bool ok = given.n && url_parse(buf_str(&b), NULL, &v);
    if (ok) {
        ok = str_eq(v.host, now) ||
             (str_ends(now, v.host) && now.n > v.host.n && now.p[now.n - v.host.n - 1] == '.' &&
              !(ch_digit(now.p[now.n - 1])) && url_same_site(&u, &v));
        if (ok && !page_domain_relaxes(w->w->page))
            web_console_out(w->w, 2,
                            S("document.domain was not changed: it takes the header "
                              "Origin-Agent-Cluster: ?0. Use postMessage() between hosts."),
                            S(""), 0);
        else if (ok && set) {
            free((char*)set->p);
            *set = (Str){str_dupz(v.host), v.host.n};
        }
        url_free(&v);
    }
    buf_free(&b);
    url_free(&u);
    return ok ? JS_UNDEFINED
              : web_fail(w, "SecurityError",
                         "'" STR_FMT "' is not a suffix of the document's domain.", STR_ARG(given));
}

WEB_GET(Document, lastModified) {
    time_t t = (time_t)(wall_ms() / 1000);
    struct tm tm;
    os_local_time(t, &tm);
    return web_str(w->w,
                   arena_printf(&w->ar, "%02d/%02d/%04d %02d:%02d:%02d", tm.tm_mon + 1, tm.tm_mday,
                                tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec));
}

WEB_GET(Document, readyState) {
    WebDocData* x = web_doc(DOC);
    return web_str(w->w, x->ready.p ? x->ready
                         : PAGE_DOC ? page_ready_state(w->w->page)
                                    : S("complete"));
}

/**
 * Return the element that holds the document's title, or NULL.
 * @param d (Document*)
 * @return (Element*)
 */
static Element* title_el(Document* d) {
    Element* r = doc_element(d);
    if (r && el_is_svg(&r->n, T_svg)) {
        for (Node* n = r->n.first; n; n = n->next)
            if (el_is_svg(n, T_title))
                return (Element*)n;
        return NULL;
    }
    for (Node* n = d->n.first; n; n = node_next(n, &d->n))
        if (el_is(n, T_title))
            return (Element*)n;
    return NULL;
}

/**
 * Append the text of the direct Text children of n.
 * @param n (const Node*)
 * @param out (Buf*)
 * @return (void)
 */
void web_child_text(const Node* n, Buf* out) {
    for (Node* c = n->first; c; c = c->next)
        if (is_text(c))
            buf_puts(out, buf_str(&((Text*)c)->data));
}

WEB_GET(Document, title) {
    Element* t = title_el(DOC);
    Buf b = {0}, o = {0};
    if (t)
        web_child_text(&t->n, &b);
    for (size_t i = 0; i < b.n; i++) {
        if (!ch_ws((u8)b.p[i]))
            buf_putc(&o, b.p[i]);
        else if (o.n && o.p[o.n - 1] != ' ')
            buf_putc(&o, ' ');
    }
    if (o.n && o.p[o.n - 1] == ' ')
        o.n--;
    JSValue v = web_str(w->w, o.n ? buf_str(&o) : S(""));
    buf_free(&b);
    buf_free(&o);
    return v;
}

WEB_SET(Document, title) {
    Document* d = DOC;
    Element *r = doc_element(d), *t = title_el(d);
    if (!r)
        return JS_UNDEFINED;
    if (el_is_svg(&r->n, T_svg)) {
        if (!t) {
            t = el_new(d, NS_SVG, T_title);
            web_insert_node(w->w, &r->n, &t->n, r->n.first);
        }
    } else if (r->ns == NS_HTML) {
        if (!t) {
            Element* h = doc_head(d);
            if (!h)
                return JS_UNDEFINED;
            t = el_new(d, NS_HTML, T_title);
            web_insert_node(w->w, &h->n, &t->n, NULL);
        }
    } else
        return JS_UNDEFINED;
    web_set_text_content(w->w, &t->n, w->a[0].s);
    return JS_UNDEFINED;
}

WEB_GET(Document, dir) {
    Element* r                    = doc_element(DOC);
    Str v                         = r && el_is(&r->n, T_html) ? el_get(r, A_dir) : (Str){0};
    static const char* const ok[] = {"ltr", "rtl", "auto"};
    for (size_t i = 0; i < 3; i++)
        if (str_ieq(v, str_c(ok[i])))
            return web_str(w->w, str_c(ok[i]));
    return js_string(w->cx, S(""));
}

WEB_SET(Document, dir) {
    Element* r = doc_element(DOC);
    if (r && el_is(&r->n, T_html))
        el_set_ns(r, 0, A_dir, w->a[0].s);
    return JS_UNDEFINED;
}

WEB_GET(Document, body) { return web_wrap_node(w->w, (Node*)doc_body(DOC)); }

WEB_SET(Document, body) {
    Node* n = w->a[0].p;
    if (!n || (!el_is(n, T_body) && !el_is(n, T_frameset)))
        return web_fail(w, "HierarchyRequestError",
                        "The new body element is of type '" STR_FMT
                        "'. It must be either a 'BODY' or 'FRAMESET' element.",
                        STR_ARG(n ? atom_str(((Element*)n)->tag) : S("null")));
    Element *old = doc_body(DOC), *r = doc_element(DOC);
    if ((Node*)old == n)
        return JS_UNDEFINED;
    if (old) {
        Node *p = old->n.parent, *next = old->n.next;
        node_remove(&old->n);
        web_insert_node(w->w, p, n, next == n ? n->next : next);
        return JS_UNDEFINED;
    }
    if (!r)
        return web_fail(w, "HierarchyRequestError", "No document element exists.");
    web_insert_node(w->w, &r->n, n, NULL);
    return JS_UNDEFINED;
}

WEB_GET(Document, head) { return web_wrap_node(w->w, (Node*)doc_head(DOC)); }

/**
 * Collection filter for document.images.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_img(Element* e, Node* r, void* ud) { return el_is(&e->n, T_img); }

/**
 * Collection filter for document.embeds.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_embed(Element* e, Node* r, void* ud) { return el_is(&e->n, T_embed); }

/**
 * Collection filter for document.links: <a> and <area> with an href.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_link(Element* e, Node* r, void* ud) {
    return (el_is(&e->n, T_a) || el_is(&e->n, T_area)) && el_has(e, A_href);
}

/**
 * Collection filter for document.forms.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_form(Element* e, Node* r, void* ud) { return el_is(&e->n, T_form); }

/**
 * Collection filter for document.scripts.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_script(Element* e, Node* r, void* ud) { return el_is(&e->n, T_script); }

/**
 * Collection filter for document.anchors: <a> with a name.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_anchor(Element* e, Node* r, void* ud) {
    return el_is(&e->n, T_a) && el_has(e, A_name);
}

/**
 * Collection filter that matches nothing, for document.applets.
 * @param e (Element*)
 * @param r (Node*)
 * @param ud (void*)
 * @return (bool)
 */
static bool m_none(Element* e, Node* r, void* ud) { return false; }

#define LIST(name, m)                                                                              \
    WEB_GET(Document, name) {                                                                      \
        return web_collection_filter(w->w, WI_HTMLCollection, NODE, m, NULL);                      \
    }

LIST(images, m_img)

LIST(embeds, m_embed)

LIST(links, m_link)

LIST(forms, m_form)

LIST(scripts, m_script) LIST(anchors, m_anchor) LIST(applets, m_none) WEB_GET(Document, plugins) {
    return js_get(w->cx, w->this_val, S("embeds"));
}

WEB_GET(Document, currentScript) {
    Element* e = PAGE_DOC ? w->w->current_script : NULL;
    return e && !e->n.in_shadow ? web_wrap_node(w->w, &e->n) : JS_NULL;
}

WEB_GET(Document, defaultView) { return PAGE_DOC ? web_window(w->w) : JS_NULL; }

WEB_OP(Document, hasFocus) { return js_bool(PAGE_DOC); }

WEB_GET(Document, hidden) { return js_bool(!PAGE_DOC || page_hidden(w->w->page)); }

WEB_GET(Document, visibilityState) {
    return web_str(w->w, PAGE_DOC && !page_hidden(w->w->page) ? S("visible") : S("hidden"));
}

WEB_GET(Document, designMode) {
    return web_str(w->w, web_doc(DOC)->design_mode ? S("on") : S("off"));
}

WEB_SET(Document, designMode) {
    if (str_ieq(w->a[0].s, S("on")))
        web_doc(DOC)->design_mode = true;
    else if (str_ieq(w->a[0].s, S("off")))
        web_doc(DOC)->design_mode = false;
    return JS_UNDEFINED;
}

/**
 * Editing commands belong to the engine, which knows the caret and the undo history.
 * @param w (WCall*)
 * @return (Page*)
 */
static Page* edit_page(WCall* w) {
    Web* me = web_of_node(NODE);
    return me && !me->dead && me->doc == DOC ? me->page : NULL;
}

/**
 * Check that the document is HTML, as editing commands need; false: threw.
 * @param w (WCall*)
 * @return (bool)
 */
static bool edit_ok(WCall* w) {
    if (DOC->is_html)
        return true;
    web_fail(w, "InvalidStateError", "execCommand is only supported on HTML documents.");
    return false;
}

WEB_OP(Document, execCommand) {
    Str value = w->a[2].s;
    if (!edit_ok(w) ||
        (str_ieq(w->a[0].s, S("insertHTML")) && !web_unwrap(w->a[2].v, WI_TrustedHTML) &&
         !web_trust(w, TRUST_HTML, S("Document execCommand"), &value)))
        return JS_EXCEPTION;
    return js_bool(edit_page(w) && page_exec_command(edit_page(w), w->a[0].s, value));
}

/**
 * Run query what (0 supported, 1 enabled, 2 state, 3 indeterminate) on a command.
 * @param w (WCall*)
 * @param what (int)
 * @return (JSValue)
 */
static JSValue edit_query(WCall* w, int what) {
    return edit_ok(w)
               ? js_bool(edit_page(w) && page_query_command(edit_page(w), w->a[0].s, what, NULL))
               : JS_EXCEPTION;
}

WEB_OP(Document, queryCommandSupported) { return edit_query(w, 0); }

WEB_OP(Document, queryCommandEnabled) { return edit_query(w, 1); }

WEB_OP(Document, queryCommandState) { return edit_query(w, 2); }

WEB_OP(Document, queryCommandIndeterm) { return edit_query(w, 3); }

WEB_OP(Document, queryCommandValue) {
    if (!edit_ok(w))
        return JS_EXCEPTION;
    Buf b = {0};
    if (edit_page(w))
        page_query_command(edit_page(w), w->a[0].s, 4, &b);
    JSValue v = web_str(w->w, b.n ? buf_str(&b) : S(""));
    buf_free(&b);
    return v;
}

WEB_OP(Document, clear) { return JS_UNDEFINED; }

WEB_OP(Document, captureEvents) { return JS_UNDEFINED; }

WEB_OP(Document, releaseEvents) { return JS_UNDEFINED; }

#define BODY_ATTR(prop, name)                                                                      \
    WEB_GET(Document, prop) {                                                                      \
        Element* b = doc_body(DOC);                                                                \
        return web_str(w->w, b && el_has(b, name) ? el_get(b, name) : S(""));                      \
    }                                                                                              \
    WEB_SET(Document, prop) {                                                                      \
        Element* b = doc_body(DOC);                                                                \
        if (b)                                                                                     \
            el_set_ns(b, 0, name, w->a[0].s);                                                      \
        return JS_UNDEFINED;                                                                       \
    }

BODY_ATTR(fgColor, T_text)

BODY_ATTR(linkColor, T_link)

BODY_ATTR(vlinkColor, ATOM("vlink"))

BODY_ATTR(alinkColor, ATOM("alink"))

BODY_ATTR(bgColor, A_bgcolor) WEB_GET(DocumentOrShadowRoot, activeElement) {
    Node* me   = NODE;
    Web* dw    = web_of_node(me);
    bool shown = dw && dw->page && dw->doc == me->doc;
    Element* f = shown ? page_focused(dw->page) : NULL;
    for (Node* n = f ? &f->n : NULL; n;) {
        Node* r = node_root(n);
        if (r == me)
            return web_wrap_node(w->w, n);
        n = r->is_shadow_root ? &node_host(r)->n : NULL;
    }
    if (me->type != NODE_DOCUMENT)
        return JS_NULL;
    Element* b = doc_body(DOC);
    return web_wrap_node(w->w, b ? &b->n : (Node*)doc_element(DOC));
}

/**
 * Document open steps. false = threw.
 * @param w (WCall*)
 * @return (bool)
 */
static bool open_doc(WCall* w) {
    Document* d   = DOC;
    WebDocData* x = web_doc(d);
    Web *me = w->w, *from = web_caller(w);
    if (from != me && !(from->page && me->page && page_same_origin(from->page, me->page))) {
        web_fail(w, "SecurityError", "Can only call open() on same-origin documents.");
        return false;
    }
    if (PAGE_DOC && me->rt->no_write)
        return true;
    JSValue old = js_array(w->cx, NULL, 0);
    for (Node* n = &d->n; n; n = node_walk(n, &d->n, false))
        if (n->wrapper)
            js_array_push(w->cx, old, (JSValue)(uintptr_t)n->wrapper);
    Node* first = d->n.first;
    if (PAGE_DOC) {
        HtmlParser* hp = page_parser(me->page);
        page_document_open(me->page);
        if (first ? first->parent == &d->n : hp && page_parser(me->page) == hp)
            return true;
    } else {
        if (x->parser) {
            html_parser_finish(x->parser);
            html_parser_free(x->parser);
        }
        while (d->n.first)
            node_remove(d->n.first);
        d->quirks = QUIRKS_NO;
        x->parser = html_parser_new(d, NULL, false);
    }
    for (u32 i = 0, n = (u32)js_length(w->cx, old); i < n; i++) {
        Node* k = web_unwrap_node(js_get_index(w->cx, old, i));
        if (k)
            web_erase_listeners(me, k, web_node_iface(k));
    }
    if (PAGE_DOC) {
        web_erase_listeners(me, me, WI_Window);
        if (from != me && from->doc && web_active(me)) {
            ptrdiff_t h = str_find_ch(from->doc->url, '#');
            put_url(&d->url, h < 0 ? from->doc->url : str_sub(from->doc->url, 0, (size_t)h));
            web_update_base(d);
        }
    }
    return true;
}

/**
 * Implement write() and writeln(), which open the document when no parser is running.
 * @param w (WCall*)
 * @param ln (bool)
 * @return (JSValue)
 */
static JSValue write_text(WCall* w, bool ln) {
    Document* d = DOC;
    Buf b       = {0};
    bool plain  = false;
    for (int i = 0; i < w->argc; i++) {
        buf_puts(&b, w->a[i].s);
        plain |= !w->a[i].trusted;
    }
    if (plain) {
        Str all = b.n ? buf_str(&b) : S(""), checked = all;
        bool ok =
            web_trust(w, TRUST_HTML, ln ? S("Document writeln") : S("Document write"), &checked);
        if (checked.p != all.p) {
            b.n = 0;
            buf_puts(&b, checked);
        }
        if (!ok) {
            buf_free(&b);
            return JS_EXCEPTION;
        }
    }
    if (!d->is_html) {
        buf_free(&b);
        return web_fail(w, "InvalidStateError", "Only HTML documents support write().");
    }
    if (ln)
        buf_putc(&b, '\n');
    Str s = b.n ? buf_str(&b) : S("");
    if (PAGE_DOC) {
        Page* p        = w->w->page;
        HtmlParser* hp = page_parser(p);
        if (!hp && !open_doc(w)) {
            buf_free(&b);
            return JS_EXCEPTION;
        }
        if (!hp)
            hp = page_parser(p);
        if (hp)
            html_parser_write(hp, s);
    } else {
        WebDocData* x = web_doc(d);
        if (!x->parser)
            open_doc(w);
        html_parser_write(x->parser, s);
    }
    buf_free(&b);
    return JS_UNDEFINED;
}

WEB_OP(Document, write) { return write_text(w, false); }

WEB_OP(Document, writeln) { return write_text(w, true); }

WEB_OP(Document, open) {
    if (w->overload == 1) {
        if (!PAGE_DOC)
            return web_fail(w, "InvalidAccessError", "The document has no window associated.");
        return web_window_open(w->w, w->a[0].s, w->a[1].s, w->a[2].s);
    }
    if (!DOC->is_html)
        return web_fail(w, "InvalidStateError", "Only HTML documents support open().");
    return open_doc(w) ? w->this_val : JS_EXCEPTION;
}

WEB_OP(Document, close) {
    if (!DOC->is_html)
        return web_fail(w, "InvalidStateError", "Only HTML documents support close().");
    if (PAGE_DOC) {
        page_document_close(w->w->page);
        return JS_UNDEFINED;
    }
    WebDocData* x = web_doc(DOC);
    if (x->parser) {
        html_parser_finish(x->parser);
        html_parser_free(x->parser);
        x->parser = NULL;
    }
    return JS_UNDEFINED;
}

typedef struct NamedEnt {
    u32 n, cap;

    struct {
        Element* e;
        u8 where;
    }* v;
} NamedEnt;

/**
 * Free the table of named elements.
 * @param x (WebDocData*)
 * @return (void)
 */
void web_names_free(WebDocData* x) {
    for (size_t i = 0; i < x->names.cap; i++)
        if (x->names.ents[i].used) {
            NamedEnt* n = x->names.ents[i].val;
            free(n->v);
            free(n);
        }
    map_free(&x->names);
}

/**
 * Add an element under a name, or merge where when it was the last one added.
 * @param m (Map*)
 * @param s (Str)
 * @param e (Element*)
 * @param where (u8)
 * @return (void)
 */
static void add_name(Map* m, Str s, Element* e, u8 where) {
    if (!s.n)
        return;
    NamedEnt* n = map_get(m, s);
    if (!n) {
        n = xcalloc(1, sizeof *n);
        map_set(m, s, n);
    }
    if (n->n && n->v[n->n - 1].e == e) {
        n->v[n->n - 1].where |= where;
        return;
    }
    if (n->n == n->cap) {
        n->cap = n->cap ? n->cap * 2 : 1;
        n->v   = xreallocarray(n->v, n->cap, sizeof *n->v);
    }
    n->v[n->n].e       = e;
    n->v[n->n++].where = where;
}

/**
 * Return the table of named elements, rebuilt when the document changed.
 * @param d (Document*)
 * @return (Map*)
 */
static Map* names(Document* d) {
    WebDocData* x = web_doc(d);
    if (!x->names_dirty)
        return &x->names;
    web_names_free(x);
    x->names_dirty = false;
    for (Node* n = d->n.first; n; n = node_next(n, &d->n)) {
        if (!is_el(n) || !web_names_relevant((Element*)n))
            continue;
        Element* e = (Element*)n;
        Str name = el_get(e, A_name), id = e->id ? atom_str(e->id) : (Str){0};
        add_name(&x->names, name, e, 1 | (e->tag != T_iframe ? 2 : 0));
        if (e->tag == T_object || (e->tag == T_img && name.n))
            add_name(&x->names, id, e, 1);
    }
    return &x->names;
}

/**
 * Return document[name]: the element, frame window or collection; JS_EMPTY for none.
 * @param w (Web*)
 * @param self (void*)
 * @param name (Str)
 * @return (JSValue)
 */
static JSValue doc_named(Web* w, void* self, Str name) {
    Document* d = self;
    if (!d->is_html && !d->is_xhtml)
        return JS_EMPTY;
    NamedEnt* n = map_get(names(d), name);
    if (!n)
        return JS_EMPTY;
    u32 k        = 0;
    Element* one = NULL;
    for (u32 i = 0; i < n->n; i++)
        if (n->v[i].where & 1) {
            k++;
            if (!one)
                one = n->v[i].e;
        }
    if (!k)
        return JS_EMPTY;
    if (k == 1) {
        Page* f = one->tag == T_iframe && w->page ? page_of_frame(one) : NULL;
        return f ? web_window_for(w, f) : web_wrap_node(w, &one->n);
    }
    return web_collection(w, WI_HTMLCollection, &d->n, COLL_DOC_NAMED, atom(name), 0);
}

/**
 * Members of the collections above.
 * @param d (Document*)
 * @param name (Atom)
 * @param e (const Element*)
 * @param window (bool)
 * @return (bool)
 */
bool web_doc_names(Document* d, Atom name, const Element* e, bool window) {
    if (window && e->id == name)
        return true;
    NamedEnt* n = map_get(names(d), atom_str(name));
    if (n)
        for (u32 i = 0; i < n->n; i++)
            if (n->v[i].e == e)
                return n->v[i].where & (window ? 2 : 1);
    return false;
}

/**
 * Return the first element of a table entry; p points to a MapEnt*.
 * @param p (const void*)
 * @return (const Node*)
 */
static const Node* first_of(const void* p) {
    return &((NamedEnt*)(*(MapEnt* const*)p)->val)->v[0].e->n;
}

/**
 * Order names for qsort by their first element; of one element the id comes first.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_position(const void* a, const void* b) {
    const Node *x = first_of(a), *y = first_of(b);
    if (x != y)
        return node_compare_position(x, y) & 4 ? -1 : 1;
    if (a == b)
        return 0;
    return str_eq((*(MapEnt* const*)a)->key, el_get((const Element*)x, A_id)) ? -1 : 1;
}

/**
 * Pass the supported property names of a document to add, in tree order.
 * @param w (Web*)
 * @param self (void*)
 * @param add (WebNameSink)
 * @param ud (void*)
 * @return (void)
 */
static void doc_names(Web* w, void* self, WebNameSink add, void* ud) {
    Document* d = self;
    if (!d->is_html && !d->is_xhtml)
        return;
    VEC(MapEnt*) v = {0};
    Map* m         = names(d);
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used) {
            NamedEnt* n = m->ents[i].val;
            if (n->v[0].where & 1)
                vec_push(&v, &m->ents[i]);
        }
    if (v.n)
        qsort(v.p, v.n, sizeof *v.p, by_position);
    for (size_t i = 0; i < v.n; i++)
        add(ud, v.p[i]->key);
    vec_free(&v);
}

static const WebLegacy doc_legacy = {.named = doc_named, .names = doc_names};
WEB_CLASS(Document, .legacy = &doc_legacy);

/**
 * window[name]: frames first, then named elements and ids.
 * @param w (Web*)
 * @param name (Str)
 * @return (JSValue)
 */
JSValue web_window_named(Web* w, Str name) {
    Document* d = w->doc;
    if (!d || !name.n)
        return JS_EMPTY;
    Page* frame = w->page ? web_frame_named(w->page, name) : NULL;
    if (frame && page_same_origin(w->page, frame))
        return web_window_for(w, frame);
    if (!d->is_html && !d->is_xhtml)
        return JS_EMPTY;
    NamedEnt* n    = map_get(names(d), name);
    Atom id        = atom_find(name);
    Element *first = id ? doc_by_id(d, id) : NULL, *one = NULL;
    u32 k = 0;
    if (n)
        for (u32 i = 0; i < n->n; i++)
            if (n->v[i].where & 2) {
                k++;
                if (!one)
                    one = n->v[i].e;
            }
    if (!first && !k)
        return JS_EMPTY;
    if (first && (!one || one == first)) {
        if (k <= 1 && doc_id_count(d, id) <= 1)
            return web_wrap_node(w, &first->n);
    } else if (!first && k == 1)
        return web_wrap_node(w, &one->n);
    return web_collection(w, WI_HTMLCollection, &d->n, COLL_WIN_NAMED, atom(name), 0);
}
