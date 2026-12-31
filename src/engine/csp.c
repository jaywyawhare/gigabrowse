#include "internal.h"
#include <stdatomic.h>

typedef struct Directive {
    Str name, value;
} Directive;

typedef struct Policy {
    Str text;
    bool report_only, meta;
    VEC(Directive) d;
} Policy;

struct Csp {
    atomic_int refs;
    CspTrust trust;
    VEC(Policy) p;
    Url self;
};

/**
 * Take one more reference to a policy list and return it; NULL is allowed.
 * @param c (Csp*)
 * @return (Csp*)
 */
Csp* csp_ref(Csp* c) {
    if (c)
        atomic_fetch_add(&c->refs, 1);
    return c;
}

/**
 * Release one reference to a policy list and free it with the last; NULL is allowed.
 * @param c (Csp*)
 * @return (void)
 */
void csp_unref(Csp* c) {
    if (!c || atomic_fetch_sub(&c->refs, 1) != 1)
        return;
    for (size_t i = 0; i < c->p.n; i++) {
        free((char*)c->p.p[i].text.p);
        vec_free(&c->p.p[i].d);
    }
    vec_free(&c->p);
    url_free(&c->self);
    free(c);
}

/**
 * Cut the next word separated by whitespace off *rest; false when there is none.
 * @param rest (Str*)
 * @param out (Str*)
 * @return (bool)
 */
static bool token(Str* rest, Str* out) {
    size_t i = 0, j;
    while (i < rest->n && ch_ws((u8)rest->p[i]))
        i++;
    for (j = i; j < rest->n && !ch_ws((u8)rest->p[j]); j++) {
    }
    *out  = str_sub(*rest, i, j);
    *rest = str_sub(*rest, j, rest->n);
    return out->n > 0;
}

/**
 * Return the directive of a policy with this very name, or NULL.
 * @param p (const Policy*)
 * @param name (Str)
 * @return (const Directive*)
 */
static const Directive* named(const Policy* p, Str name) {
    for (size_t i = 0; i < p->d.n; i++)
        if (str_ieq(p->d.p[i].name, name))
            return &p->d.p[i];
    return NULL;
}

/**
 * Tell whether a source list has the keyword want, given with its quotes.
 * @param list (Str)
 * @param want (Str)
 * @return (bool)
 */
static bool has_keyword(Str list, Str want) {
    Str t;
    while (token(&list, &t))
        if (str_ieq(t, want))
            return true;
    return false;
}

/**
 * Tell whether a policy wants Trusted Types where strings become code.
 * @param p (const Policy*)
 * @return (bool)
 */
static bool wants_types(const Policy* p) {
    const Directive* d = named(p, S("require-trusted-types-for"));
    return d && has_keyword(d->value, S("'script'"));
}

/**
 * Add one policy to a list.
 * @param c (Csp*) or NULL
 * @param one (Str)
 * @param self (const Url*)
 * @param report_only (bool)
 * @param meta (bool) it is from a <meta>, where some directives do not count
 * @return (Csp*)
 */
static Csp* add_one(Csp* c, Str one, const Url* self, bool report_only, bool meta) {
    if (!one.n || (c && c->p.n >= 64))
        return c;
    Policy p = {.text = own(one), .report_only = report_only, .meta = meta};
    for (Str rest = p.text; rest.n;) {
        ptrdiff_t semi = str_find_ch(rest, ';');
        Str d          = semi < 0 ? rest : str_sub(rest, 0, (size_t)semi), name;
        rest           = semi < 0 ? (Str){0} : str_sub(rest, (size_t)semi + 1, rest.n);
        if (!token(&d, &name))
            continue;
        if (meta && (str_ieq(name, S("frame-ancestors")) || str_ieq(name, S("sandbox")) ||
                     str_ieq(name, S("report-uri"))))
            continue;
        if (!named(&p, name))
            vec_push(&p.d, (Directive){name, str_trim(d)});
    }
    if (!p.d.n) {
        drop_own(&p.text);
        return c;
    }
    if (!c) {
        c       = xcalloc(1, sizeof *c);
        c->refs = 1;
        url_copy(self, &c->self);
    }
    vec_push(&c->p, p);
    if (wants_types(&p))
        c->trust = MAX(c->trust, p.report_only ? CSP_TRUST_REPORT : CSP_TRUST_ENFORCE);
    return c;
}

/**
 * text: a header value or a <meta>'s content; commas separate policies in a header only.
 * @param c (Csp*)
 * @param text (Str)
 * @param self (const Url*)
 * @param report_only (bool)
 * @param meta (bool)
 * @return (Csp*)
 */
Csp* csp_add(Csp* c, Str text, const Url* self, bool report_only, bool meta) {
    while (text.n) {
        ptrdiff_t comma = meta ? -1 : str_find_ch(text, ',');
        Str one         = str_trim(comma < 0 ? text : str_sub(text, 0, (size_t)comma));
        text            = comma < 0 ? (Str){0} : str_sub(text, (size_t)comma + 1, text.n);
        c               = add_one(c, one, self, report_only, meta);
    }
    return c;
}

/**
 * Read the policies that came with a response.
 * @param r (const NetResponse*)
 * @return (Csp*) to unref; NULL for none
 */
Csp* csp_of(const NetResponse* r) {
    static const char* const names[] = {"content-security-policy",
                                        "content-security-policy-report-only"};
    Buf b                            = {0};
    Csp* c                           = NULL;
    for (int i = 0; i < 2; i++) {
        b.n = 0;
        headers_get_all(&r->raw_headers, str_c(names[i]), &b);
        c = csp_add(c, buf_str(&b), &r->raw_url, i == 1, false);
    }
    buf_free(&b);
    return c;
}

/**
 * A document's own list, before it is added to: the one it has may belong to its creator too.
 * @param c (Csp*)
 * @return (Csp*)
 */
static Csp* split(Csp* c) {
    if (!c || c->refs == 1)
        return c;
    Csp* n = NULL;
    for (size_t i = 0; i < c->p.n; i++)
        n = add_one(n, c->p.p[i].text, &c->self, c->p.p[i].report_only, c->p.p[i].meta);
    csp_unref(c);
    return n;
}

/**
 * Add the policies of a <meta http-equiv> to those of the document.
 * @param v (View*)
 * @param content (Str)
 * @return (void)
 */
void csp_meta(View* v, Str content) {
    if (!page_acts(v->p)->no_csp)
        v->csp = csp_add(split(v->csp), content, &v->url, false, true);
}

static const char* const fall[][5] = {{"script-src-elem", "script-src", "default-src"},
                                      {"script-src-attr", "script-src", "default-src"},
                                      {"script-src", "default-src"},
                                      {"style-src-elem", "style-src", "default-src"},
                                      {"style-src-attr", "style-src", "default-src"},
                                      {"img-src", "default-src"},
                                      {"font-src", "default-src"},
                                      {"media-src", "default-src"},
                                      {"manifest-src", "default-src"},
                                      {"object-src", "default-src"},
                                      {"connect-src", "default-src"},
                                      {"frame-src", "child-src", "default-src"},
                                      {"worker-src", "child-src", "script-src", "default-src"},
                                      {"base-uri"},
                                      {"form-action"},
                                      {"frame-ancestors"}};

enum {
    F_SCRIPT,
    F_SCRIPT_ATTR,
    F_EVAL,
    F_STYLE,
    F_STYLE_ATTR,
    F_IMG,
    F_FONT,
    F_MEDIA,
    F_MANIFEST,
    F_OBJECT,
    F_CONNECT,
    F_FRAME,
    F_WORKER,
    F_BASE,
    F_FORM,
    F_ANCESTORS
};

/**
 * Return which row of `fall` governs a request destination; F_CONNECT for unknown ones.
 * @param dest (Str)
 * @return (int)
 */
static int kind_of(Str dest) {
    static const struct {
        const char* n;
        int k;
    } t[] = {{"script", F_SCRIPT},       {"xslt", F_SCRIPT},   {"style", F_STYLE},
             {"image", F_IMG},           {"font", F_FONT},     {"audio", F_MEDIA},
             {"video", F_MEDIA},         {"track", F_MEDIA},   {"manifest", F_MANIFEST},
             {"object", F_OBJECT},       {"embed", F_OBJECT},  {"iframe", F_FRAME},
             {"frame", F_FRAME},         {"worker", F_WORKER}, {"sharedworker", F_WORKER},
             {"serviceworker", F_WORKER}};

    for (size_t i = 0; i < ARRAY_LEN(t); i++)
        if (str_eq(dest, str_c(t[i].n)))
            return t[i].k;
    return F_CONNECT;
}

/**
 * Return the directive of a policy that speaks for kind k, fallbacks included, or NULL.
 * @param p (const Policy*)
 * @param k (int)
 * @return (const Directive*)
 */
static const Directive* find(const Policy* p, int k) {
    for (int f = 0; f < 5 && fall[k][f]; f++)
        for (size_t i = 0; i < p->d.n; i++)
            if (str_ieq(p->d.p[i].name, str_c(fall[k][f])))
                return &p->d.p[i];
    return NULL;
}

/**
 * Return the port of a URL, the default one of its scheme when none is given, 0 if unknown.
 * @param u (const Url*)
 * @return (int)
 */
static int port_of(const Url* u) {
    return u->port >= 0                                                   ? u->port
           : str_eq(u->scheme, S("https")) || str_eq(u->scheme, S("wss")) ? 443
           : str_eq(u->scheme, S("http")) || str_eq(u->scheme, S("ws"))   ? 80
                                                                          : 0;
}

/**
 * Match a scheme with the one of an expression; upgrades such as http to https pass.
 * @param want (Str)
 * @param have (Str)
 * @return (bool)
 */
static bool scheme_ok(Str want, Str have) {
    if (str_ieq(want, have))
        return true;
    if (str_ieq(want, S("http")))
        return str_eq(have, S("https"));
    if (str_ieq(want, S("ws")))
        return str_eq(have, S("wss")) || str_eq(have, S("http")) || str_eq(have, S("https"));
    return str_ieq(want, S("wss")) && str_eq(have, S("https"));
}

/**
 * Tell whether a scheme is one that `*` covers: http, https, ws or wss.
 * @param s (Str)
 * @return (bool)
 */
static bool network(Str s) {
    return str_eq(s, S("http")) || str_eq(s, S("https")) || str_eq(s, S("ws")) ||
           str_eq(s, S("wss"));
}

/**
 * Match a URL with 'self', allowing upgrades to https and wss on default ports.
 * @param self (const Url*)
 * @param u (const Url*)
 * @return (bool)
 */
static bool self_ok(const Url* self, const Url* u) {
    if (url_same_origin(self, u))
        return true;
    if (!self->has_host || !str_ieq(self->host, u->host))
        return false;
    bool ports =
        port_of(self) == port_of(u) ||
        (port_of(self) == (str_eq(self->scheme, S("https")) ? 443 : 80) &&
         port_of(u) == (str_eq(u->scheme, S("https")) || str_eq(u->scheme, S("wss")) ? 443 : 80));
    return ports && (str_eq(u->scheme, S("https")) || str_eq(u->scheme, S("wss")) ||
                     (str_eq(self->scheme, S("http")) && str_eq(u->scheme, S("ws"))));
}

/**
 * Tell whether a URL has the scheme of a source, or the page's own when the source names none.
 * @param t (Str*) the source; loses its scheme
 * @param self (const Url*)
 * @param u (const Url*)
 * @return (bool)
 */
static bool source_scheme_ok(Str* t, const Url* self, const Url* u) {
    ptrdiff_t at = str_find(*t, S("://"));
    if (at >= 0) {
        Str scheme = str_sub(*t, 0, (size_t)at);
        *t         = str_sub(*t, (size_t)at + 3, t->n);
        return scheme_ok(scheme, u->scheme);
    }
    return scheme_ok(self->scheme, u->scheme) ||
           (str_eq(self->scheme, S("https")) && str_eq(u->scheme, S("wss"))) ||
           (str_eq(self->scheme, S("http")) && str_eq(u->scheme, S("ws")));
}

/**
 * Match the host of a URL with that of a source, which can be "*" or begin with "*.".
 * @param host (Str)
 * @param have (Str)
 * @return (bool)
 */
static bool source_host_ok(Str host, Str have) {
    if (!str_starts(host, S("*.")))
        return str_eq(host, S("*")) || str_ieq(host, have);
    Str tail = str_sub(host, 1, host.n);
    return have.n > tail.n && str_ieq(str_sub(have, have.n - tail.n, have.n), tail);
}

/**
 * Match the port of a URL with that of a source; 443 will do for 80.
 * @param port (Str) empty when the source has none, which means the default ports
 * @param u (const Url*)
 * @return (bool)
 */
static bool source_port_ok(Str port, const Url* u) {
    int have = port_of(u), n = 0;
    if (!port.n)
        return u->port < 0 || have == 80 || have == 443;
    if (str_eq(port, S("*")))
        return true;
    for (size_t i = 0; i < port.n && i < 5; i++) {
        if (!ch_digit(port.p[i]))
            return false;
        n = n * 10 + port.p[i] - '0';
    }
    return n == have || (n == 80 && have == 443);
}

/**
 * Match the path of a URL with that of a source, which stands for all below it if it ends with /.
 * @param path (Str) not empty
 * @param have (Str)
 * @return (bool)
 */
static bool source_path_ok(Str path, Str have) {
    Buf a = {0}, b = {0};
    url_percent_decode(path, &a);
    url_percent_decode(have, &b);
    bool ok = path.p[path.n - 1] == '/' ? str_starts(buf_str(&b), buf_str(&a))
                                        : str_eq(buf_str(&a), buf_str(&b));
    buf_free(&a);
    buf_free(&b);
    return ok;
}

/**
 * Match a URL with a host-source expression; the path is not looked at after a redirect.
 * @param t (Str)
 * @param self (const Url*)
 * @param u (const Url*)
 * @param redirected (bool)
 * @return (bool)
 */
static bool host_ok(Str t, const Url* self, const Url* u, bool redirected) {
    if (!source_scheme_ok(&t, self, u) || !u->has_host)
        return false;
    ptrdiff_t slash = str_find_ch(t, '/');
    Str path        = slash < 0 ? (Str){0} : str_sub(t, (size_t)slash, t.n);
    Str host = slash < 0 ? t : str_sub(t, 0, (size_t)slash), port = {0};
    for (size_t i = host.n; i-- > 0 && host.p[i] != ']';)
        if (host.p[i] == ':') {
            port = str_sub(host, i + 1, host.n);
            host = str_sub(host, 0, i);
            break;
        }
    if (!source_host_ok(host, u->host) || !source_port_ok(port, u))
        return false;
    return !path.n || redirected || str_eq(path, S("/")) || source_path_ok(path, u->path);
}

/**
 * Match a URL with one source expression; nonces, hashes and other keywords never match.
 * @param t (Str)
 * @param self (const Url*)
 * @param u (const Url*)
 * @param redirected (bool)
 * @return (bool)
 */
static bool source_ok(Str t, const Url* self, const Url* u, bool redirected) {
    if (str_eq(t, S("*")))
        return network(u->scheme) || str_eq(u->scheme, self->scheme);
    if (t.p[0] == '\'')
        return str_ieq(t, S("'self'")) && self_ok(self, u);
    if (t.p[t.n - 1] == ':' && str_find_ch(t, '/') < 0)
        return scheme_ok(str_sub(t, 0, t.n - 1), u->scheme);
    return host_ok(t, self, u, redirected);
}

/**
 * Tell whether any expression of a source list matches a URL.
 * @param list (Str)
 * @param self (const Url*)
 * @param u (const Url*)
 * @param redirected (bool)
 * @return (bool)
 */
static bool list_ok(Str list, const Url* self, const Url* u, bool redirected) {
    Str t;
    while (token(&list, &t))
        if (source_ok(t, self, u, redirected))
            return true;
    return false;
}

/**
 * Tell whether an expression is a sha256, sha384 or sha512 hash.
 * @param t (Str)
 * @return (bool)
 */
static bool is_hash(Str t) {
    return t.n > 9 && t.p[0] == '\'' && t.p[t.n - 1] == '\'' &&
           (str_ieq(str_sub(t, 1, 8), S("sha256-")) || str_ieq(str_sub(t, 1, 8), S("sha384-")) ||
            str_ieq(str_sub(t, 1, 8), S("sha512-")));
}

/**
 * Tell whether an expression is a nonce.
 * @param t (Str)
 * @return (bool)
 */
static bool is_nonce(Str t) {
    return t.n > 8 && t.p[t.n - 1] == '\'' && str_ieq(str_sub(t, 0, 7), S("'nonce-"));
}

/**
 * Tell whether a list has a nonce, hash or 'strict-dynamic', which void 'unsafe-inline'.
 * @param list (Str)
 * @return (bool)
 */
static bool has_strict(Str list) {
    Str t;
    while (token(&list, &t))
        if (is_hash(t) || is_nonce(t) || str_ieq(t, S("'strict-dynamic'")))
            return true;
    return false;
}

/**
 * Tell whether a list has the nonce n; an empty n never matches.
 * @param list (Str)
 * @param n (Str)
 * @return (bool)
 */
static bool nonce_is(Str list, Str n) {
    Str t;
    while (n.n && token(&list, &t))
        if (is_nonce(t) && str_eq(str_sub(t, 7, t.n - 1), n))
            return true;
    return false;
}

/**
 * Tell whether a text has the beginning of a tag for a script or a sheet in it.
 * @param s (Str)
 * @return (bool)
 */
static bool has_tag(Str s) {
    for (ptrdiff_t at; (at = str_find_ch(s, '<')) >= 0;) {
        s = str_sub(s, (size_t)at + 1, s.n);
        if (str_ieq(str_sub(s, 0, 6), S("script")) || str_ieq(str_sub(s, 0, 5), S("style")))
            return true;
    }
    return false;
}

/**
 * Tell whether an element looks as if text that somebody has put before a tag had swallowed that:
 * then its nonce was meant for another one.
 * @param e (const Element*)
 * @return (bool)
 */
static bool has_swallowed(const Element* e) {
    bool found = false;
    for (size_t i = 0; i < e->attrs.n; i++)
        found |= has_tag(atom_str(e->attrs.p[i].name)) || has_tag(e->attrs.p[i].value);
    return found;
}

/**
 * Tell whether a list has the nonce of element e; false for NULL.
 * @param list (Str)
 * @param e (Element*)
 * @return (bool)
 */
static bool nonce_ok(Str list, Element* e) {
    if (!e || (e->tag == T_script && has_swallowed(e)))
        return false;
    Buf b   = {0};
    bool ok = nonce_is(
        list, control_hooks.nonce && control_hooks.nonce(e, &b) ? buf_str(&b) : el_get(e, A_nonce));
    buf_free(&b);
    return ok;
}

/**
 * Tell whether src has one of the hashes of a list, in base64 or base64url.
 * @param list (Str)
 * @param src (Str)
 * @return (bool)
 */
static bool hash_ok(Str list, Str src) {
    Str t;
    while (token(&list, &t)) {
        if (!is_hash(t))
            continue;
        char z[128];
        size_t n = MIN(t.n - 2, sizeof z);
        for (size_t i = 0; i < n; i++)
            z[i] = t.p[i + 1] == '-' && i > 6 ? '+'
                   : t.p[i + 1] == '_'        ? '/'
                   : i < 3                    ? (char)ch_lower(t.p[i + 1])
                                              : t.p[i + 1];
        if (net_digest_matches(str_n(z, n), src))
            return true;
    }
    return false;
}

/**
 * Every hash of integrity="" is one the policy lists.
 * @param list (Str)
 * @param integrity (Str)
 * @return (bool)
 */
static bool integrity_ok(Str list, Str integrity) {
    Str one;
    bool any = false;
    while (token(&integrity, &one)) {
        ptrdiff_t q = str_find_ch(one, '?');
        if (q >= 0)
            one.n = (size_t)q;
        Str l   = list, t;
        bool ok = false;
        while (!ok && token(&l, &t))
            ok = is_hash(t) && str_eq(str_sub(t, 1, t.n - 1), one);
        if (!ok)
            return false;
        any = true;
    }
    return any;
}

/**
 * Fire securitypolicyviolation from the strings that violated packed into the task, with a NUL
 * after each.
 * @param v (View*)
 * @param t (Task*)
 * @return (void)
 */
static void report_task(View* v, Task* t) {
    if (!v->web)
        return;
    JSContext* cx                    = web_context(v->web);
    JSValue o                        = js_object(cx);
    static const char* const names[] = {"effectiveDirective", "blockedURI", "disposition",
                                        "originalPolicy", "sample"};
    Str rest                         = t->s;
    for (size_t i = 0; i < ARRAY_LEN(names); i++) {
        ptrdiff_t nl = str_find_ch(rest, '\0');
        Str x        = nl < 0 ? rest : str_sub(rest, 0, (size_t)nl);
        rest         = nl < 0 ? S("") : str_sub(rest, (size_t)nl + 1, rest.n);
        js_set(cx, o, str_c(names[i]), js_string(cx, x));
        if (!i)
            js_set(cx, o, S("violatedDirective"), js_string(cx, x));
    }
    js_set(cx, o, S("documentURI"), js_string(cx, v->url.href));
    js_set(cx, o, S("referrer"), js_string(cx, page_referrer(v->p)));
    js_set(cx, o, S("statusCode"), js_number(200));
    web_report_violation(v->web, o);
    web_dispatch_custom(v->web, t->el && t->el->n.in_document ? &t->el->n : &v->doc->n,
                        S("SecurityPolicyViolationEvent"), S("securitypolicyviolation"),
                        (EventInit){.bubbles = true, .composed = true}, o);
}

/**
 * Return the first 40 characters of s, as much as a report shows.
 * @param s (Str)
 * @return (Str)
 */
static Str sample_of(Str s) {
    const char *p = s.p, *end = s.p + s.n;
    for (u32 units = 0; p < end;) {
        if (units >= 40)
            return str_n(s.p, (size_t)(p - s.p));
        units += utf8_next(&p, end) > 0xffff ? 2 : 1;
    }
    return s;
}

/**
 * Queue the violation event and write to the console that a policy refused `blocked`.
 * @param v (View*)
 * @param p (const Policy*)
 * @param name (const char*) of the directive
 * @param blocked (Str)
 * @param sample (Str)
 * @param e (Element*)
 * @return (void)
 */
static void violated(View* v, const Policy* p, const char* name, Str blocked, Str sample,
                     Element* e) {
    if (!live(v))
        return;
    Buf b             = {0};
    const Str parts[] = {str_c(name), str_sub(blocked, 0, 2048),
                         p->report_only ? S("report") : S("enforce"), p->text, sample};
    for (size_t i = 0; i < ARRAY_LEN(parts); i++) {
        buf_puts(&b, parts[i]);
        buf_putc(&b, '\0');
    }
    view_post(v, report_task, e, buf_str(&b), 0);
    b.n = 0;
    buf_printf(&b, "%s%s: refused \"" STR_FMT "\" because of the page's Content Security Policy",
               p->report_only ? "[report only] " : "", name,
               STR_ARG(sample.n ? sample : str_sub(blocked, 0, 200)));
    page_console(v->p, 3, buf_str(&b), v->url.href, 0);
    buf_free(&b);
}

/**
 * The url in a report: without a fragment, and only the scheme of what has no server.
 * @param u (const Url*)
 * @return (Str)
 */
static Str blocked_url(const Url* u) {
    if (!u->has_host)
        return u->scheme;
    ptrdiff_t h = str_find_ch(u->href, '#');
    return h < 0 ? u->href : str_sub(u->href, 0, (size_t)h);
}

/**
 * Tell whether a directive lets a URL be loaded.
 * @param c (const Csp*) that it is of
 * @param d (const Directive*)
 * @param k (int)
 * @param u (const Url*)
 * @param e (Element*) as for url_allowed
 * @param parser (bool)
 * @param redirected (bool)
 * @return (bool)
 */
static bool lets(const Csp* c, const Directive* d, int k, const Url* u, Element* e, bool parser,
                 bool redirected) {
    if ((k == F_SCRIPT || k == F_STYLE) && nonce_ok(d->value, e))
        return true;
    if (k == F_SCRIPT && e && integrity_ok(d->value, el_get(e, A_integrity)))
        return true;
    if ((k == F_SCRIPT || k == F_WORKER) && has_keyword(d->value, S("'strict-dynamic'")))
        return !parser;
    return list_ok(d->value, &c->self, u, redirected);
}

/**
 * c: usually v->csp. e: the script or style element, for its nonce; parser: the parser put it
 * there.
 * @param v (View*)
 * @param c (const Csp*)
 * @param k (int)
 * @param u (const Url*)
 * @param e (Element*)
 * @param parser (bool)
 * @param asked (Str) the address that led here by redirects, or empty
 * @return (bool)
 */
static bool url_allowed(View* v, const Csp* c, int k, const Url* u, Element* e, bool parser,
                        Str asked) {
    const bool redirected = asked.n > 0;
    bool ok               = true;
    for (size_t i = 0; c && i < c->p.n; i++) {
        const Policy* p    = &c->p.p[i];
        const Directive* d = find(p, k);
        if (!d || lets(c, d, k, u, e, parser, redirected))
            continue;
        Url from = {0};
        if (redirected)
            url_parse(asked, NULL, &from);
        violated(v, p, fall[k][0], blocked_url(redirected ? &from : u), S(""), e);
        url_free(&from);
        ok &= p->report_only;
    }
    return ok;
}

/**
 * Tell whether the policies let element e load url as dest, reporting every violation.
 * @param v (View*)
 * @param dest (Str)
 * @param url (Str)
 * @param e (Element*)
 * @param parser (bool)
 * @param asked (Str) what was asked for when url is where that led, else empty
 * @return (bool)
 */
bool csp_url(View* v, Str dest, Str url, Element* e, bool parser, Str asked) {
    Url u;
    if (!v->csp || str_starts(url, S("chrome-extension:")) || !url_parse(url, NULL, &u))
        return true;
    bool ok = url_allowed(v, v->csp, kind_of(dest), &u, e, parser, asked);
    url_free(&u);
    return ok;
}

/**
 * Take the next of the origins that redirects went through (NetResponse.raw_via).
 * @param rest (Str*) what is left of the list
 * @param one (Str*) set to the origin
 * @return (bool) false when there is none left
 */
bool csp_next_hop(Str* rest, Str* one) {
    if (!rest->n)
        return false;
    ptrdiff_t end = str_find_ch(*rest, '\n');
    *one          = end < 0 ? *rest : str_sub(*rest, 0, (size_t)end);
    *rest         = str_sub(*rest, one->n + 1, rest->n);
    return true;
}

/**
 * Tell whether policies let a worker load url as dest; nobody hears of a refusal.
 * @param c (const Csp*) or NULL
 * @param dest (Str)
 * @param url (Str)
 * @param redirected (bool)
 * @return (bool)
 */
bool csp_allows(const Csp* c, Str dest, Str url, bool redirected) {
    Url u;
    if (!c || !url_parse(url, NULL, &u))
        return true;
    const int k = kind_of(dest);
    bool ok     = true;
    for (size_t i = 0; i < c->p.n; i++) {
        const Directive* d = c->p.p[i].report_only ? NULL : find(&c->p.p[i], k);
        ok &= !d || lets(c, d, k, &u, NULL, false, redirected);
    }
    url_free(&u);
    return ok;
}

/**
 * Tell whether a directive lets strings be turned into code.
 * @param c (const Csp*) that it is from
 * @param d (const Directive*) or NULL
 * @return (bool)
 */
static bool lets_eval(const Csp* c, const Directive* d) {
    return !d || has_keyword(d->value, S("'unsafe-eval'")) ||
           (c->trust == CSP_TRUST_ENFORCE && has_keyword(d->value, S("'trusted-types-eval'")));
}

/**
 * Tell of every policy that came with a worker and that a request of it goes against.
 * @param who (const CspWorker*)
 * @param dest (Str) or "eval": it turns a string into code
 * @param url (Str) not used for "eval"
 * @param tell (void (*)(void* ud, const CspBreach* b))
 * @param ud (void*) for tell
 * @return (void)
 */
void csp_breaches(const CspWorker* who, Str dest, Str url,
                  void (*tell)(void* ud, const CspBreach* b), void* ud) {
    if (!who->own || !who->csp)
        return;
    if (str_eq(dest, S("eval"))) {
        for (size_t i = 0; i < who->csp->p.n; i++) {
            const Policy* p = &who->csp->p.p[i];
            if (!lets_eval(who->csp, find(p, F_EVAL)))
                tell(ud, &(CspBreach){fall[F_EVAL][0], dest, p->text, p->report_only});
        }
        return;
    }
    Url u;
    if (str_starts(url, S("chrome-extension:")) || !url_parse(url, NULL, &u))
        return;
    const int k = kind_of(dest);
    for (size_t i = 0; i < who->csp->p.n; i++) {
        const Policy* p    = &who->csp->p.p[i];
        const Directive* d = find(p, k);
        if (d && !lets(who->csp, d, k, &u, NULL, false, false))
            tell(ud, &(CspBreach){fall[k][0], str_sub(blocked_url(&u), 0, 2048), p->text,
                                  p->report_only});
    }
    url_free(&u);
}

/**
 * Tell whether a worker may load url as dest: by the policies that came with it, else by those of
 * its page.
 * @param v (View*) of the page
 * @param who (const CspWorker*)
 * @param dest (Str)
 * @param url (Str)
 * @param asked (Str) as for csp_url
 * @return (bool)
 */
bool csp_worker_url(View* v, const CspWorker* who, Str dest, Str url, Str asked) {
    if (!who->own)
        return csp_url(v, dest, url, NULL, false, asked);
    if (str_starts(url, S("chrome-extension:")) || csp_allows(who->csp, dest, url, asked.n > 0))
        return true;
    Buf b = {0};
    buf_puts(&b, S("Refused a request because of the worker's Content Security Policy"));
    if (!asked.n)
        buf_printf(&b, ": " STR_FMT, STR_ARG(str_sub(url, 0, 200)));
    page_console(v->p, 3, buf_str(&b), v->url.href, 0);
    buf_free(&b);
    return false;
}

/**
 * Tell whether policies let a worker turn strings into code.
 * @param c (const Csp*) or NULL
 * @return (bool)
 */
bool csp_evals(const Csp* c) {
    bool ok = true;
    for (size_t i = 0; c && i < c->p.n; i++)
        ok &= c->p.p[i].report_only || lets_eval(c, find(&c->p.p[i], F_EVAL));
    return ok;
}

/**
 * For a guess of the preload scanner: no reports.
 * @param v (View*)
 * @param dest (Str)
 * @param url (Str)
 * @param nonce (Str)
 * @param integrity (Str)
 * @return (int)
 */
int csp_peek(View* v, Str dest, Str url, Str nonce, Str integrity) {
    Url u;
    if (!v->csp || !url_parse(url, NULL, &u))
        return 1;
    int k   = kind_of(dest);
    bool ok = true, any = false;
    for (size_t i = 0; i < v->csp->p.n && ok; i++) {
        const Directive* d = v->csp->p.p[i].report_only ? NULL : find(&v->csp->p.p[i], k);
        if (!d || ((k == F_SCRIPT || k == F_STYLE) && nonce_is(d->value, nonce)) ||
            (k == F_SCRIPT && integrity_ok(d->value, integrity)))
            continue;
        ok  = !(k == F_SCRIPT && has_keyword(d->value, S("'strict-dynamic'"))) &&
              list_ok(d->value, &v->csp->self, &u, false);
        any = true;
    }
    url_free(&u);
    return !ok ? 0 : any ? 1 : 2;
}

/**
 * Tell whether the browser and its host let a page load url as dest, whatever its policies say.
 * @param p (Page*)
 * @param dest (Str)
 * @param url (Str)
 * @return (bool)
 */
static bool host_allows(Page* p, Str dest, Str url) {
    if (p && p->b->get_only &&
        (str_starts(url, S("ws")) || str_eq(dest, S("beacon")) || str_eq(dest, S("webtransport"))))
        return false;
    Page* top = p && !p->dead ? root_of(p) : NULL;
    if (top && top->h.block && top->h.block(top->h.ud, url, dest))
        return false;
    return !(top && p->b->hooks.socket && p->b->hooks.socket(p->b->hooks.ud, p, url, dest));
}

/**
 * Tell whether a page may load url as dest; read-only browsers refuse sockets and beacons.
 * @param p (Page*)
 * @param dest (Str)
 * @param url (Str)
 * @return (bool)
 */
bool page_csp_url(Page* p, Str dest, Str url) {
    return host_allows(p, dest, url) &&
           (!p || p->dead || csp_url(p->v, dest, url, NULL, false, S("")));
}

/**
 * Tell whether a page, or a worker by way of it, may open a WebSocket or a WebTransport session.
 * @param p (Page*)
 * @param who (const CspWorker*) the worker, or NULL
 * @param url (Str)
 * @param dest (Str) "webtransport", or empty for a WebSocket
 * @return (bool)
 */
bool page_csp_socket(Page* p, const CspWorker* who, Str url, Str dest) {
    if (!who || !p || p->dead)
        return page_csp_url(p, dest, url);
    return host_allows(p, dest, url) && csp_worker_url(p->v, who, dest, url, S(""));
}

/**
 * Ask the policies about a URL for a kind that has no element, reporting violations.
 * @param v (View*)
 * @param k (int)
 * @param url (Str)
 * @return (bool)
 */
static bool other(View* v, int k, Str url) {
    Url u;
    if (!v->csp || !url_parse(url, NULL, &u))
        return true;
    bool ok = url_allowed(v, v->csp, k, &u, NULL, false, S(""));
    url_free(&u);
    return ok;
}

/**
 * Tell whether base-uri allows a base URL.
 * @param v (View*)
 * @param url (Str)
 * @return (bool)
 */
bool csp_base(View* v, Str url) { return other(v, F_BASE, url); }

/**
 * Tell whether form-action allows submitting to a URL.
 * @param v (View*)
 * @param url (Str)
 * @return (bool)
 */
bool csp_form(View* v, Str url) { return other(v, F_FORM, url); }

/**
 * Tell whether an inline script, style or handler may be used, reporting violations.
 * @param p (Page*)
 * @param what (CspInline)
 * @param e (Element*)
 * @param src (Str)
 * @return (bool)
 */
bool page_csp_inline(Page* p, CspInline what, Element* e, Str src) {
    static const int kinds[] = {F_SCRIPT, F_SCRIPT_ATTR, F_STYLE, F_STYLE_ATTR, F_SCRIPT};
    if (!p || p->dead || !p->v->csp)
        return true;
    View* v = p->v;
    bool ok = true, el = what == CSP_INLINE_SCRIPT || what == CSP_INLINE_STYLE;
    for (size_t i = 0; i < v->csp->p.n; i++) {
        const Policy* q    = &v->csp->p.p[i];
        const Directive* d = find(q, kinds[what]);
        if (!d)
            continue;
        bool pass = (has_keyword(d->value, S("'unsafe-inline'")) && !has_strict(d->value)) ||
                    (el && nonce_ok(d->value, e)) ||
                    ((el || has_keyword(d->value, S("'unsafe-hashes'"))) && hash_ok(d->value, src));
        if (pass)
            continue;
        Str sample = has_keyword(d->value, S("'report-sample'")) ? sample_of(src) : S("");
        violated(v, q, fall[kinds[what]][0], S("inline"), sample, e);
        ok &= q->report_only;
    }
    return ok;
}

/**
 * Tell whether a page may turn a string into code, reporting violations.
 * @param p (Page*)
 * @param source (Str)
 * @return (bool)
 */
bool page_csp_eval(Page* p, Str source) {
    if (!p || p->dead || !p->v->csp)
        return true;
    bool ok = true;
    for (size_t i = 0; i < p->v->csp->p.n; i++) {
        const Policy* q    = &p->v->csp->p.p[i];
        const Directive* d = find(q, F_EVAL);
        if (lets_eval(p->v->csp, d))
            continue;
        Str sample = has_keyword(d->value, S("'report-sample'")) ? sample_of(source) : S("");
        violated(p->v, q, fall[F_EVAL][0], S("eval"), sample, NULL);
        ok &= q->report_only;
    }
    return ok;
}

/**
 * Tell what the policies of a page ask of strings that become code.
 * @param p (const Page*)
 * @return (CspTrust)
 */
CspTrust page_csp_trust(const Page* p) {
    return p && !p->dead && p->v->csp ? p->v->csp->trust : CSP_TRUST_FREE;
}

/**
 * Tell what a worker is held to whose script a document made itself.
 * @param p (const Page*)
 * @return (CspWorker)
 */
CspWorker page_csp_worker(const Page* p) {
    return (CspWorker){.evals = !p || p->dead || csp_evals(p->v->csp),
                       .trust = page_csp_trust(p),
                       .embed = p && !p->dead ? page_embeds(p) : EMBED_ALL};
}

/**
 * Tell what policies ask of a worker, and release them.
 * @param c (Csp*) may be NULL
 * @return (CspWorker)
 */
CspWorker csp_worker(Csp* c) {
    CspWorker w = {.evals = csp_evals(c), .trust = c ? c->trust : CSP_TRUST_FREE};
    csp_unref(c);
    return w;
}

/**
 * Tell what a worker is held to by the server that its script comes from.
 * @param r (const NetResponse*)
 * @param secure (bool) it is in a secure page: Cross-Origin-Embedder-Policy counts
 * @return (CspWorker) with a reference to its policies
 */
CspWorker csp_of_worker(const NetResponse* r, bool secure) {
    Csp* c = csp_of(r);
    return (CspWorker){.evals = csp_evals(c),
                       .trust = c ? c->trust : CSP_TRUST_FREE,
                       .own   = true,
                       .csp   = c,
                       .embed = secure ? headers_embed(&r->raw_headers) : EMBED_ALL};
}

/**
 * Report that a plain string was used where the policies want a Trusted Type.
 * @param p (Page*)
 * @param sink (Str) where, such as "Element innerHTML"
 * @param source (Str)
 * @return (void)
 */
void page_csp_untrusted(Page* p, Str sink, Str source) {
    if (page_csp_trust(p) == CSP_TRUST_FREE)
        return;
    Buf b = {0};
    buf_puts(&b, sink);
    buf_putc(&b, '|');
    buf_puts(&b, sample_of(source));
    for (size_t i = 0; i < p->v->csp->p.n; i++)
        if (wants_types(&p->v->csp->p.p[i]))
            violated(p->v, &p->v->csp->p.p[i], "require-trusted-types-for", S("trusted-types-sink"),
                     buf_str(&b), NULL);
    buf_free(&b);
}

/**
 * Tell whether a trusted-types directive lets a page make a policy of this name.
 * @param list (Str)
 * @param name (Str)
 * @param again (bool) there is one of that name
 * @return (bool)
 */
static bool names_policy(Str list, Str name, bool again) {
    Str t;
    bool listed = false, twice = false;
    while (token(&list, &t)) {
        size_t i = 0;
        while (i < t.n &&
               (ch_alpha((u8)t.p[i]) || ch_digit((u8)t.p[i]) || strchr("-#=_/@.%", t.p[i])))
            i++;
        listed |= str_eq(t, S("*")) || (i == t.n && str_eq(t, name));
        twice |= str_ieq(t, S("'allow-duplicates'"));
    }
    return listed && (!again || twice);
}

/**
 * Tell whether a page may make a Trusted Types policy, reporting violations.
 * @param p (Page*)
 * @param name (Str)
 * @param again (bool) there is one of that name
 * @return (bool)
 */
bool page_csp_type_policy(Page* p, Str name, bool again) {
    bool ok = true;
    for (size_t i = 0; p && !p->dead && p->v->csp && i < p->v->csp->p.n; i++) {
        const Policy* q    = &p->v->csp->p.p[i];
        const Directive* d = named(q, S("trusted-types"));
        if (!d || names_policy(d->value, name, again))
            continue;
        violated(p->v, q, "trusted-types", S("trusted-types-policy"), sample_of(name), NULL);
        ok &= q->report_only;
    }
    return ok;
}

/**
 * May a document with this policy be shown below `up`? *said: there is such a directive, which
 * makes X-Frame-Options void.
 * @param c (const Csp*)
 * @param up (Page*)
 * @param said (bool*)
 * @return (bool)
 */
bool csp_ancestors(const Csp* c, Page* up, bool* said) {
    bool ok = true;
    for (size_t i = 0; c && i < c->p.n; i++) {
        const Directive* d = find(&c->p.p[i], F_ANCESTORS);
        if (!d || c->p.p[i].report_only)
            continue;
        *said = true;
        for (Page* q = up; q && ok; q = q->parent) {
            Url u = {0};
            ok    = url_parse(q->v->site->ser, NULL, &u) && list_ok(d->value, &c->self, &u, true);
            url_free(&u);
        }
    }
    return ok;
}

/**
 * Find a directive among the enforced policies and store its value if value is given.
 * @param c (const Csp*)
 * @param name (Str)
 * @param value (Str*)
 * @return (bool)
 */
static bool has_directive(const Csp* c, Str name, Str* value) {
    for (size_t i = 0; c && i < c->p.n; i++)
        for (size_t k = 0; !c->p.p[i].report_only && k < c->p.p[i].d.n; k++)
            if (str_ieq(c->p.p[i].d.p[k].name, name)) {
                if (value)
                    *value = c->p.p[i].d.p[k].value;
                return true;
            }
    return false;
}

/**
 * Tell whether a policy has a sandbox directive and store its flags.
 * @param c (const Csp*)
 * @param flags (Str*)
 * @return (bool)
 */
bool csp_sandbox(const Csp* c, Str* flags) { return has_directive(c, S("sandbox"), flags); }

/**
 * treat-as-public-address: tell whether a page gives up what it may do as one of the local network.
 * @param c (const Csp*)
 * @return (bool)
 */
bool csp_public(const Csp* c) { return has_directive(c, S("treat-as-public-address"), NULL); }

/**
 * upgrade-insecure-requests. Machines of one's own are left alone, as they rarely have
 * certificates.
 * @param c (const Csp*)
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool csp_upgrade(const Csp* c, Str url, Buf* out) {
    if (!str_starts(url, S("http://")) || !has_directive(c, S("upgrade-insecure-requests"), NULL))
        return false;
    Str rest = str_sub(url, 7, url.n);
    if (str_starts(rest, S("localhost")) || str_starts(rest, S("127.")) ||
        str_starts(rest, S("[::1]")))
        return false;
    buf_puts(out, S("https://"));
    buf_puts(out, rest);
    return true;
}
