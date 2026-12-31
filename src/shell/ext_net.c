#include "cosmetic.h"
#include "ext.h"
#include "window_priv.h"
#include "os.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct Alias {
    char id[33];
    Str site;
} Alias;

static struct {
    Map by_host;
    Arena a;
    char key[32];
} aliases;

/**
 * Return what counts as the site of a host.
 * @param host (Str)
 * @return (Str)
 */
static Str site_of(Str host) {
    Str site = psl_registrable_domain(host);
    return site.n ? site : host;
}

/**
 * Return the host by which a site knows an extension.
 * @param e (Ext*)
 * @param top_url (Str) of the tab
 * @param out (char[33])
 * @return (void)
 */
void ext_disguise(Ext* e, Str top_url, char out[33]) {
    Url u;
    Buf b = {0};
    memcpy(out, e->id, 33);
    if (!url_parse(top_url, NULL, &u))
        return;
    if (!url_is_extension(&u)) {
        Str site = site_of(u.host);
        if (!aliases.by_host.n)
            os_random(aliases.key, sizeof aliases.key);
        buf_puts(&b, str_n(aliases.key, sizeof aliases.key));
        buf_puts(&b, str_c(e->id));
        buf_puts(&b, site);
        ext_id_of(buf_str(&b), out);
        if (!map_has(&aliases.by_host, str_c(out))) {
            Alias* x = arena_alloc(&aliases.a, sizeof *x);
            memcpy(x->id, e->id, sizeof x->id);
            x->site = arena_str(&aliases.a, site);
            map_set(&aliases.by_host, arena_str(&aliases.a, str_c(out)), x);
        }
        buf_free(&b);
    }
    url_free(&u);
}

/**
 * Find the extension to which a host belongs.
 * @param host (Str)
 * @param disguised (bool*) it is the name of the extension for some site
 * @return (Ext*) or NULL
 */
Ext* ext_behind(Str host, bool* disguised) {
    const Alias* x = map_get(&aliases.by_host, host);
    *disguised     = x != NULL;
    return ext_find(x ? str_c(x->id) : host);
}

/**
 * Append an address with the identifier of the extension in place of its name for a site.
 * @param url (Str)
 * @param out (Buf*)
 * @return (void)
 */
void ext_real_url(Str url, Buf* out) {
    static const Str scheme = S("chrome-extension://");
    const bool own          = str_starts(url, scheme) && url.n >= scheme.n + 32;
    const Alias* x = own ? map_get(&aliases.by_host, str_sub(url, scheme.n, scheme.n + 32)) : NULL;
    if (x) {
        buf_puts(out, scheme);
        buf_puts(out, str_c(x->id));
        url = str_sub(url, scheme.n + 32, url.n);
    }
    buf_puts(out, url);
}

/**
 * Tell whether an extension lets pages of a site use a file.
 * @param m (const ExtManifest*)
 * @param file (Str)
 * @param asker (const Url*)
 * @return (bool)
 */
static bool shared_with(const ExtManifest* m, Str file, const Url* asker) {
    for (size_t i = 0; i < m->shares.n; i++) {
        const ExtShare* s = &m->shares.p[i];
        if (!patterns_fit(&s->matches, asker))
            continue;
        for (size_t k = 0; k < s->files.n; k++)
            if (glob_fits(rooted(s->files.p[k]), file, false))
                return true;
    }
    return false;
}

/**
 * Tell whether who asks may have a file.
 * @param e (const Ext*)
 * @param host (Str) by which it was asked for
 * @param alias (const Alias*) of that host, or NULL
 * @param file (Str)
 * @param origin (Str) who asks; empty: the user, or an extension that sends a request there
 * @param top (Str) origin of the tab
 * @return (bool)
 */
static bool may_have(const Ext* e, Str host, const Alias* alias, Str file, Str origin, Str top) {
    static const Str scheme = S("chrome-extension://");
    Str from                = !origin.n || str_eq(origin, S("null")) ? top : origin;
    Url u;
    if (!from.n)
        return !origin.n;
    if (str_starts(from, scheme))
        return str_eq(str_sub(from, scheme.n, from.n), host) ||
               str_eq(str_sub(from, scheme.n, from.n), str_c(e->id));
    if (!alias || !url_parse(from, NULL, &u))
        return false;
    bool may = shared_with(e->m, file, &u);
    if (may && !str_eq(site_of(u.host), alias->site)) {
        Url t;
        may = url_parse(top, NULL, &t);
        if (may) {
            may = str_eq(site_of(t.host), alias->site);
            url_free(&t);
        }
    }
    url_free(&u);
    return may;
}

/**
 * Append a sheet with its messages filled in.
 * @param m (const ExtManifest*)
 * @param s (Str)
 * @param host (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void fill_in(const ExtManifest* m, Str s, Str host, Buf* out) {
    for (;;) {
        const ptrdiff_t at = str_find(s, S("__MSG_"));
        Str rest           = at < 0 ? (Str){0} : str_sub(s, (size_t)at + 6, s.n);
        const ptrdiff_t to = str_find(rest, S("__"));
        if (at < 0 || to < 0)
            break;
        Str name = str_sub(rest, 0, (size_t)to);
        buf_puts(out, str_sub(s, 0, (size_t)at));
        if (str_eq(name, S("@@extension_id")))
            buf_puts(out, host);
        else
            manifest_message(&m->messages, name, NULL, 0, out);
        s = str_sub(rest, (size_t)to + 2, rest.n);
    }
    buf_puts(out, s);
}

/**
 * NetFiles: give out a file of an extension.
 * @param ud (void*)
 * @param u (const Url*)
 * @param origin (Str)
 * @param top (Str)
 * @param body (Buf*)
 * @param h (Headers*)
 * @return (bool)
 */
static bool give_file(void* ud, const Url* u, Str origin, Str top, Buf* body, Headers* h) {
    bool disguised;
    Ext* e   = ext_behind(u->host, &disguised);
    Buf name = {0}, raw = {0};
    UNUSED(ud);
    if (!e || !e->on)
        return false;
    url_percent_decode(rooted(u->path), &name);
    Str file        = buf_str(&name);
    const bool own  = !origin.n && !top.n;
    const bool made = str_eq(file, S("_generated_background_page.html"));
    bool ok = own || may_have(e, u->host, map_get(&aliases.by_host, u->host), file, origin, top);
    ok      = ok && ext_name_ok(file) && (made || pack_read(e->pack, file, &raw));
    if (ok) {
        const char* type = net_type_of(file);
        const bool page  = str_starts(str_c(type), S("text/html"));
        bool boxed       = false;
        for (size_t i = 0; i < e->m->sandboxed.n; i++)
            boxed |= str_eq(rooted(e->m->sandboxed.p[i]), file);
        if (str_eq(str_c(type), S("text/css")))
            fill_in(e->m, buf_str(&raw), u->host, body);
        else
            buf_puts(body, buf_str(&raw));
        headers_add(h, S("Content-Type"), type[0] ? str_c(type) : S("application/octet-stream"));
        if (page)
            headers_add(h, S("Content-Security-Policy"), boxed ? e->m->sandbox_csp : e->m->csp);
        if (page && !boxed && e->m->version > 2)
            headers_add(h, S("Content-Security-Policy"),
                        S("script-src 'self' 'wasm-unsafe-eval'; object-src 'self'"));
    }
    buf_free(&name);
    buf_free(&raw);
    return ok;
}

typedef struct Req {
    const Url* url;
    Str method, dest, origin;
    ExtKind kind;
    Page* page;
    Tab* tab;
    Url from;
    bool has_from, asked;
    Str top;
    RuleAsk ask;
    NetTap* q;
    bool cancel;
} Req;

typedef struct Umbrella {
    const Ext* e;
    u32 page;
    u64 url, rank;
    bool live;
} Umbrella;

static VEC(Umbrella) umbrellas;

/**
 * Return the kind of a request.
 * @param dest (Str)
 * @param p (Page*)
 * @return (ExtKind)
 */
static ExtKind kind_of(Str dest, Page* p) {
    static const struct {
        const char* dest;
        ExtKind kind;
    } all[] = {
        {"document", KIND_MAIN},
        {"iframe", KIND_SUB},
        {"frame", KIND_SUB},
        {"style", KIND_STYLE},
        {"script", KIND_SCRIPT},
        {"worker", KIND_SCRIPT},
        {"image", KIND_IMAGE},
        {"sharedworker", KIND_SCRIPT},
        {"font", KIND_FONT},
        {"object", KIND_OBJECT},
        {"embed", KIND_OBJECT},
        {"audio", KIND_MEDIA},
        {"video", KIND_MEDIA},
        {"track", KIND_MEDIA},
        {"beacon", KIND_PING},
        {"report", KIND_CSP},
        {"serviceworker", KIND_SCRIPT},
        {"websocket", KIND_SOCKET},
        {"manifest", KIND_OTHER},
        {"webtransport", KIND_TRANSPORT},
    };

    if (str_eq(dest, S("document")) && page_parent(p))
        return KIND_SUB;
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (str_eq(str_c(all[i].dest), dest))
            return all[i].kind;
    return dest.n ? KIND_OTHER : KIND_XHR;
}

/**
 * Prepare a request for the questions about it.
 * @param r (Req*) with url, method, dest and origin
 * @param page (Page*)
 * @return (void)
 */
static void req_open(Req* r, Page* page) {
    r->page     = page;
    r->tab      = tab_of_page(page);
    r->kind     = kind_of(r->dest, page);
    r->has_from = r->origin.n && url_parse(r->origin, NULL, &r->from);
    r->top      = r->kind == KIND_MAIN ? r->url->href : page_url(page_top(page))->href;
}

/**
 * Free what belongs to a request.
 * @param r (Req*)
 * @return (void)
 */
static void req_close(Req* r) {
    if (r->has_from)
        url_free(&r->from);
    if (r->asked)
        ask_free(&r->ask);
}

/**
 * Tell whether a request concerns an extension at all: one of a tab where the user lets it work,
 * or of its own pages; never one of the pages of another extension.
 * @param e (const Ext*)
 * @param r (const Req*)
 * @return (bool)
 */
static bool concerns(const Ext* e, const Req* r) {
    static const Str scheme = S("chrome-extension://");
    bool disguised;
    if (!e->on)
        return false;
    if (str_starts(r->top, scheme))
        return page_url(page_top(r->page))->host.n &&
               ext_behind(page_url(page_top(r->page))->host, &disguised) == e;
    return ext_allowed(e, r->top);
}

/**
 * Tell whether an extension has access to a request by its permissions.
 * @param e (const Ext*)
 * @param r (const Req*)
 * @return (bool)
 */
static bool has_access(const Ext* e, const Req* r) {
    bool disguised;
    return ext_may(e, r->url) &&
           (!r->has_from || r->kind == KIND_MAIN || ext_may(e, &r->from) ||
            (url_is_extension(&r->from) && ext_behind(r->from.host, &disguised) == e));
}

/**
 * Return the strongest allowAllRequests rule over a page and the pages around it.
 * @param e (const Ext*)
 * @param p (Page*) may be NULL
 * @return (u64) its rank, or 0
 */
static u64 sheltered(const Ext* e, Page* p) {
    u64 best = 0;
    for (; p; p = page_parent(p))
        for (size_t i = 0; i < umbrellas.n; i++) {
            const Umbrella* x = &umbrellas.p[i];
            if (x->e == e && x->live && x->page == page_serial(p))
                best = MAX(best, x->rank);
        }
    return best;
}

/**
 * Remember that all requests of a page that is about to load are allowed, or that they are not.
 * @param e (const Ext*)
 * @param r (const Req*)
 * @param rank (u64) 0: they are not
 * @return (void)
 */
static void shelter(const Ext* e, const Req* r, u64 rank) {
    const u32 page = page_serial(r->page);
    for (size_t i = umbrellas.n; i-- > 0;)
        if (umbrellas.p[i].e == e && umbrellas.p[i].page == page && !umbrellas.p[i].live)
            vec_remove(&umbrellas, i);
    if (rank)
        vec_push(&umbrellas, (Umbrella){e, page, str_hash(r->url->href), rank, false});
}

/**
 * Tell whether an extension may keep a page from being asked for.
 * @return (bool)
 */
bool ext_decides(void) {
    static const ExtPerm deciding[] = {EP_DNR, EP_DNR_HOSTS, EP_WEB_BLOCKING};
    for (size_t i = 0; i < exts.n; i++)
        for (size_t k = 0; exts.p[i]->on && k < ARRAY_LEN(deciding); k++)
            if (ext_has(exts.p[i], deciding[k]))
                return true;
    return false;
}

/**
 * Tell whether an extension has rules.
 * @param e (const Ext*)
 * @return (bool)
 */
static bool has_rules(const Ext* e) {
    bool any = e->dynamic.r || e->session.r;
    for (size_t i = 0; i < e->rules.n && !any; i++)
        any = e->rules.p[i].r != NULL;
    return any && (ext_has(e, EP_DNR) || ext_has(e, EP_DNR_HOSTS));
}

/**
 * Ask all rules of an extension about a request.
 * @param e (Ext*)
 * @param r (Req*)
 * @param out (RuleHits*) empty
 * @return (void)
 */
static void ask_rules(Ext* e, Req* r, RuleHits* out) {
    if (!r->asked) {
        const bool third = r->has_from && !url_near(r->url, &r->from);
        ask_start(&r->ask, r->url, r->has_from ? r->from.host : S(""), 1u << r->kind, r->method,
                  third, r->tab ? r->tab->id : -1);
        r->asked = true;
    }
    Page* around   = r->kind == KIND_MAIN  ? NULL
                     : r->kind == KIND_SUB ? page_parent(r->page)
                                           : r->page;
    out->best.rank = sheltered(e, around);
    if (out->best.rank)
        out->best.action = ACT_ALLOW_ALL;
    const u64 before = out->best.rank;
    for (size_t i = 0; i < e->rules.n; i++)
        if (e->rules.p[i].r)
            rules_ask(e->rules.p[i].r, &r->ask, out);
    if (e->dynamic.r)
        rules_ask(e->dynamic.r, &r->ask, out);
    if (e->session.r)
        rules_ask(e->session.r, &r->ask, out);
    if (r->kind == KIND_MAIN || r->kind == KIND_SUB)
        shelter(e, r,
                out->best.action == ACT_ALLOW_ALL && out->best.rank > before ? out->best.rank : 0);
}

/**
 * Tell whether extensions leave a header alone: it says what the user does not want.
 * @param name (Str)
 * @return (bool)
 */
static bool is_ours(Str name) { return str_ieq(name, S("sec-gpc")) || str_ieq(name, S("dnt")); }

/**
 * Compare two rules by rank, the higher first, for qsort.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_rank(const void* a, const void* b) {
    const u64 x = ((const RuleHit*)a)->rank, y = ((const RuleHit*)b)->rank;
    return x < y ? 1 : x > y ? -1 : 0;
}

/**
 * Take over the header changes of a rule, unless a stronger rule had its say about the header.
 * @param list (const Json*)
 * @param done (Map*) names, to the operation
 * @param out (HeaderEdits*)
 * @return (void)
 */
static void header_rule(const Json* list, Map* done, HeaderEdits* out) {
    for (const Json* x = list && list->type == JSON_ARRAY ? list->child : NULL; x; x = x->next) {
        char low[128];
        Str name = json_text(x, "header"), op = json_text(x, "operation");
        if (!name.n || name.n > sizeof low || is_ours(name))
            continue;
        for (size_t i = 0; i < name.n; i++)
            low[i] = (char)(name.p[i] >= 'A' && name.p[i] <= 'Z' ? name.p[i] + 32 : name.p[i]);
        const HeaderOp what = str_eq(op, S("append"))   ? HEADER_APPEND
                              : str_eq(op, S("remove")) ? HEADER_REMOVE
                                                        : HEADER_SET;
        const uintptr_t was = (uintptr_t)map_get(done, str_n(low, name.n));
        if (was && !(what == HEADER_APPEND && was != 1 + HEADER_REMOVE))
            continue;
        if (!was)
            map_set(done, str_n(low, name.n), (void*)(uintptr_t)(1 + what));
        header_edit(out, what, name, json_text(x, "value"));
    }
}

/**
 * Take over what the rules of an extension change in the headers.
 * @param hits (RuleHits*)
 * @param q (NetTap*)
 * @return (void)
 */
static void header_rules(RuleHits* hits, NetTap* q) {
    Map send = {0}, answer = {0};
    const bool let = hits->best.action == ACT_ALLOW || hits->best.action == ACT_ALLOW_ALL;
    sort_stable(hits->headers.p, hits->headers.n, sizeof *hits->headers.p, by_rank);
    for (size_t i = 0; i < hits->headers.n; i++) {
        Arena a = {0};
        if (let && hits->headers.p[i].rank >> 3 <= hits->best.rank >> 3)
            break;
        const Json* j = json_parse(&a, hits->headers.p[i].what);
        header_rule(json_get(j, "requestHeaders"), &send, &q->send);
        header_rule(json_get(j, "responseHeaders"), &answer, &q->answer);
        arena_free(&a);
    }
    map_free(&send);
    map_free(&answer);
}

/**
 * Send a request elsewhere, if that is an address to which an extension may send one: of the web,
 * data or a file of its own, never one of this computer.
 * @param e (const Ext*)
 * @param r (Req*)
 * @param to (Str)
 * @return (bool) false: the request stays as it is
 */
static bool send_to(const Ext* e, Req* r, Str to) {
    Buf url       = {0};
    const bool ok = ext_url(e, to, &url) && !str_eq(buf_str(&url), r->url->href);
    if (ok && r->tab && block_on(r->top) && block_wants(r->top, buf_str(&url), r->dest))
        r->cancel = true;
    else if (ok) {
        r->q->to.n = 0;
        buf_puts(&r->q->to, buf_str(&url));
    }
    buf_free(&url);
    return ok;
}

/**
 * Let the rules of all extensions decide about a request.
 * @param r (Req*)
 * @return (void)
 */
static void rules_decide(Req* r) {
    for (size_t i = 0; i < exts.n; i++) {
        Ext* e        = exts.p[i];
        RuleHits hits = {0};
        if (!has_rules(e) || !concerns(e, r))
            continue;
        const bool access = has_access(e, r);
        if (!access && !ext_has(e, EP_DNR))
            continue;
        ask_rules(e, r, &hits);
        const RuleAction act = hits.best.action;
        bool counts          = act == ACT_BLOCK;
        r->cancel |= act == ACT_BLOCK;
        if (r->q && ((act == ACT_REDIRECT && access) || act == ACT_UPGRADE)) {
            char files[64];
            Buf to = {0};
            snprintf(files, sizeof files, "chrome-extension://%s", e->id);
            if (rules_redirect(&hits.best, r->url, str_c(files), &to))
                counts = send_to(e, r, buf_str(&to)) && act == ACT_REDIRECT;
            buf_free(&to);
        }
        if (r->q && access && hits.headers.n)
            header_rules(&hits, r->q);
        vec_free(&hits.headers);
        if (counts && e->counts && r->tab && r->kind != KIND_MAIN) {
            ext_face(e, r->tab->id, true)->hits++;
            ext_changed();
        }
    }
}

/**
 * Append headers as extensions see them.
 * @param b (Buf*)
 * @param key (const char*)
 * @param h (const Headers*) may be NULL
 * @return (void)
 */
static void headers_json(Buf* b, const char* key, const Headers* h) {
    buf_printf(b, ",\"%s\":[", key);
    for (size_t i = 0; h && i < h->n; i++) {
        buf_puts(b, i ? S(",{") : S("{"));
        json_field(b, "name", h->p[i].name);
        json_field(b, "value", h->p[i].value);
        buf_putc(b, '}');
    }
    buf_putc(b, ']');
}

/**
 * Write what an event of webRequest tells.
 * @param r (const Req*)
 * @param event (Str)
 * @param with_headers (bool)
 * @param b (Buf*) gets a list with one object
 * @return (void)
 */
static void details(const Req* r, Str event, bool with_headers, Buf* b) {
    const NetTap* q = r->q;
    Page* parent    = page_parent(r->page);
    b->n            = 0;
    buf_printf(b,
               "[{\"requestId\":\"%llu\",\"tabId\":%d,\"frameId\":%d,\"parentFrameId\":%d,"
               "\"type\":\"%s\",\"timeStamp\":%.3f",
               (unsigned long long)q->id, r->tab ? r->tab->id : -1, frame_id(r->page),
               parent ? frame_id(parent) : -1, kind_names[r->kind], wall_ms());
    json_field(b, "url", r->url->href);
    json_field(b, "method", r->method);
    if (r->origin.n)
        json_field(b, "initiator", r->origin);
    if (r->kind != KIND_MAIN && r->kind != KIND_SUB)
        buf_printf(b, ",\"documentId\":\"%u\"", page_document_id(r->page));
    if (q->stage != TAP_SEND && !q->error) {
        buf_printf(b, ",\"statusCode\":%d,\"statusLine\":\"HTTP/1.1 %d\",\"fromCache\":%s",
                   q->status, q->status, q->cached ? "true" : "false");
        if (with_headers)
            headers_json(b, "responseHeaders", q->headers);
    } else if (with_headers)
        headers_json(b, "requestHeaders", q->headers);
    if (q->stage == TAP_REDIRECT)
        json_field(b, "redirectUrl", q->next);
    if (str_eq(event, S("webRequest.onErrorOccurred")))
        json_field(b, "error",
                   r->cancel || (q->error && str_starts(str_c(q->error), S("blocked")))
                       ? S("net::ERR_BLOCKED_BY_CLIENT")
                       : S("net::ERR_FAILED"));
    buf_puts(b, S("}]"));
}

/**
 * Turn the list of headers that a listener returned into changes.
 * @param old (const Headers*) may be NULL
 * @param list (const Json*)
 * @param out (HeaderEdits*)
 * @return (void)
 */
static void headers_diff(const Headers* old, const Json* list, HeaderEdits* out) {
    if (!list || list->type != JSON_ARRAY)
        return;
    for (size_t i = 0; old && i < old->n; i++) {
        bool same = false;
        for (const Json* x = list->child; x && !same; x = x->next)
            same = str_ieq(json_text(x, "name"), old->p[i].name) &&
                   str_eq(json_text(x, "value"), old->p[i].value);
        if (!same && !is_ours(old->p[i].name))
            header_edit(out, HEADER_REMOVE, old->p[i].name, S(""));
    }
    for (const Json* x = list->child; x; x = x->next) {
        Str name = json_text(x, "name");
        bool put = true;
        for (size_t i = 0; old && i < old->n; i++)
            put &=
                !(str_ieq(name, old->p[i].name) && str_eq(json_text(x, "value"), old->p[i].value));
        for (size_t i = 0; i < out->n && !put; i++)
            put = out->p[i].op == HEADER_REMOVE && str_ieq(out->p[i].name, name);
        if (put && !is_ours(name))
            header_edit(out, HEADER_APPEND, name, json_text(x, "value"));
    }
}

/**
 * Do what a blocking listener returned.
 * @param e (Ext*)
 * @param r (Req*)
 * @param json (Str)
 * @return (void)
 */
static void obey(Ext* e, Req* r, Str json) {
    Arena a       = {0};
    const Json* j = json_parse(&a, json);
    Str to        = json_text(j, "redirectUrl");
    r->cancel |= json_true(j, "cancel");
    if (r->q && to.n)
        send_to(e, r, to);
    if (r->q && r->q->stage == TAP_SEND)
        headers_diff(r->q->headers, json_get(j, "requestHeaders"), &r->q->send);
    if (r->q && r->q->stage == TAP_ANSWER)
        headers_diff(r->q->headers, json_get(j, "responseHeaders"), &r->q->answer);
    arena_free(&a);
}

/**
 * Tell whether a listener wants to hear of a request.
 * @param l (const ExtListener*)
 * @param event (Str)
 * @param r (const Req*)
 * @return (bool)
 */
static bool wants(const ExtListener* l, Str event, const Req* r) {
    return str_eq(l->event, event) && (!l->kinds || l->kinds & 1u << r->kind) &&
           (l->tab < 0 || (r->tab && r->tab->id == l->tab)) &&
           (!l->filtered || patterns_fit(&l->urls, r->url));
}

/**
 * Tell extensions about a request, and let those decide that may.
 * @param r (Req*)
 * @param event (Str)
 * @param decides (bool)
 * @return (bool) true when there is a listener
 */
static bool hear(Req* r, Str event, bool decides) {
    Buf text = {0}, said = {0};
    bool any = false;
    for (size_t i = 0; i < peers.n; i++) {
        ExtPeer* p   = peers.p[i];
        const u32 id = p->id;
        if (!p->listeners.n || p->role == ROLE_SCRIPT || !ext_has(p->e, EP_WEB_REQUEST))
            continue;
        for (size_t k = 0; i < peers.n && peers.p[i] == p && k < p->listeners.n; k++) {
            const ExtListener* l = p->listeners.p[k];
            if (!wants(l, event, r) || !concerns(p->e, r) || !has_access(p->e, r))
                continue;
            any = true;
            details(r, event, l->headers, &text);
            if (decides && l->blocking && p->ctx && ext_has(p->e, EP_WEB_BLOCKING)) {
                said.n = 0;
                Ext* e = p->e;
                PG(ctx_ask(id, l->n, buf_str(&text), &said));
                if (said.n)
                    obey(e, r, buf_str(&said));
                continue;
            }
            ExtWire* m = wire_new(WIRE_EVENT, id, 0, event, buf_str(&text));
            m->only    = l->n;
            peer_send(p, m);
        }
    }
    buf_free(&text);
    buf_free(&said);
    return any;
}

/**
 * Tell whether anything listens to an event, whatever the request.
 * @param event (Str)
 * @return (bool)
 */
static bool heard(Str event) {
    for (size_t i = 0; i < peers.n; i++)
        if (peers.p[i]->role != ROLE_SCRIPT && peer_listens(peers.p[i], event))
            return true;
    return false;
}

/**
 * Tell whether who asks is an extension that may read the answer by its permissions.
 * @param r (const Req*)
 * @return (bool)
 */
static bool is_granted(const Req* r) {
    bool disguised;
    const Ext* e =
        r->has_from && url_is_extension(&r->from) && r->kind != KIND_MAIN && r->kind != KIND_SUB
            ? ext_behind(r->from.host, &disguised)
            : NULL;
    return e && e->on && ext_may(e, r->url) && ext_allowed(e, r->url->href);
}

/**
 * NetTap: a request is on its way.
 * @param ud (void*)
 * @param q (NetTap*)
 * @return (void)
 */
static void on_request(void* ud, NetTap* q) {
    Page* page = browser_page(app.b, q->from);
    Req r      = {.q = q, .url = q->url, .method = q->method, .dest = q->dest, .origin = q->origin};
    UNUSED(ud);
    if (!page || !page_url(page_top(page)))
        return;
    req_open(&r, page);
    switch (q->stage) {
    case TAP_DATA:
        break;
    case TAP_SEND:
        rules_decide(&r);
        if (!r.cancel && !q->to.n)
            hear(&r, S("webRequest.onBeforeRequest"), true);
        if (!r.cancel && !q->to.n)
            hear(&r, S("webRequest.onBeforeSendHeaders"), true);
        if (!r.cancel && !q->to.n)
            hear(&r, S("webRequest.onSendHeaders"), false);
        q->granted    = is_granted(&r);
        q->ask_answer = heard(S("webRequest.onHeadersReceived"));
        q->ask_done = heard(S("webRequest.onResponseStarted")) ||
                      heard(S("webRequest.onCompleted")) || heard(S("webRequest.onErrorOccurred"));
        break;
    case TAP_REDIRECT:
        hear(&r, S("webRequest.onHeadersReceived"), false);
        hear(&r, S("webRequest.onBeforeRedirect"), false);
        break;
    case TAP_ANSWER:
        hear(&r, S("webRequest.onHeadersReceived"), true);
        break;
    case TAP_STARTED:
        hear(&r, S("webRequest.onResponseStarted"), false);
        break;
    case TAP_DONE:
        hear(&r, q->error ? S("webRequest.onErrorOccurred") : S("webRequest.onCompleted"), false);
        break;
    }
    q->cancel = r.cancel;
    req_close(&r);
}

/**
 * DocumentHooks: a page wants to open a socket or send a beacon.
 * @param ud (void*)
 * @param p (Page*)
 * @param url (Str)
 * @param dest (Str) "beacon", "webtransport", or empty for a WebSocket
 * @return (bool) true: it may not
 */
bool ext_refuses(void* ud, Page* p, Str url, Str dest) {
    Url u;
    Buf origin = {0};
    NetTap q   = {.stage = TAP_SEND};
    UNUSED(ud);
    if (!url_parse(url, NULL, &u))
        return false;
    const bool socket = !str_eq(dest, S("beacon"));
    url_origin(page_url(p), &origin);
    q.url = &u;
    Req r = {.url    = &u,
             .method = socket ? S("GET") : S("POST"),
             .dest   = !socket  ? dest
                       : dest.n ? dest
                                : S("websocket"),
             .origin = buf_str(&origin)};
    req_open(&r, p);
    rules_decide(&r);
    r.q = &q;
    if (!r.cancel && socket)
        hear(&r, S("webRequest.onBeforeRequest"), true);
    const bool refused = r.cancel || q.to.n;
    buf_free(&q.to);
    HeaderEdits* both[2] = {&q.send, &q.answer};
    for (int i = 0; i < 2; i++) {
        for (size_t k = 0; k < both[i]->n; k++) {
            free((void*)(uintptr_t)both[i]->p[k].name.p);
            free((void*)(uintptr_t)both[i]->p[k].value.p);
        }
        vec_free(both[i]);
    }
    req_close(&r);
    buf_free(&origin);
    url_free(&u);
    return refused;
}

/**
 * DocumentHooks: a page wants a connection to a server before it asks for anything there.
 * @param ud (void*)
 * @param p (Page*)
 * @param url (Str)
 * @return (bool) true: none is made
 */
bool ext_no_connect(void* ud, Page* p, Str url) {
    for (size_t i = 0; i < peers.n; i++) {
        const ExtPeer* x = peers.p[i];
        for (size_t k = 0; ext_has(x->e, EP_WEB_BLOCKING) && k < x->listeners.n; k++)
            if (x->listeners.p[k]->blocking)
                return true;
    }
    return ext_refuses(ud, p, url, str_starts(url, S("ws")) ? S("") : S("beacon"));
}

/**
 * A page shows a new document: what was allowed for it counts from now on, and rules are counted
 * anew.
 * @param p (Page*)
 * @return (void)
 */
void net_page_started(Page* p) {
    const u32 page = page_serial(p);
    const Url* u   = page_url(p);
    const u64 url  = str_hash(str_sub(u->href, 0, u->href.n - u->fragment.n - (u->fragment.n > 0)));
    const Tab* tab = page_parent(p) ? NULL : tab_of_page(p);
    for (size_t i = umbrellas.n; i-- > 0;) {
        Umbrella* x = &umbrellas.p[i];
        if (x->page != page)
            continue;
        if (!x->live && x->url == url)
            x->live = true;
        else
            vec_remove(&umbrellas, i);
    }
    if (tab)
        ext_faces_reset(tab->id);
}

/**
 * The document of a page is gone.
 * @param page (u32) page_serial
 * @return (void)
 */
void net_page_left(u32 page) {
    for (size_t i = umbrellas.n; i-- > 0;)
        if (umbrellas.p[i].page == page && umbrellas.p[i].live)
            vec_remove(&umbrellas, i);
}

/**
 * Listen to requests as long as there is an extension that is on.
 * @return (void)
 */
void net_start(void) {
    bool any = false;
    for (size_t i = 0; i < exts.n; i++)
        any |= exts.p[i]->on;
    for (size_t i = umbrellas.n; i-- > 0;) {
        bool there = false;
        for (size_t k = 0; k < exts.n; k++)
            there |= exts.p[k] == umbrellas.p[i].e && exts.p[k]->on;
        if (!there)
            vec_remove(&umbrellas, i);
    }
    block_ext_tap(any ? on_request : NULL);
    net_set_files(browser_net(app.b), any ? give_file : NULL, NULL);
}

/**
 * Forget everything at the end.
 * @return (void)
 */
void net_end(void) {
    vec_free(&umbrellas);
    map_free(&aliases.by_host);
    arena_free(&aliases.a);
}
