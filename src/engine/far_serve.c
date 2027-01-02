#include "far.h"

enum { REQUESTS_MAX = 4000, BACKLOG = 4 << 20, ORIGIN_MAX = 4096 };

struct FarRequest {
    FarProcess* pr;
    NetRequest* r;
    u64 id;
    u32 page;
    Buf head;
    bool open;
    bool ended;
    bool said;
    bool guest;
    Buf about;
    Str referrer, policy, top;
    u32 frame;
    Buf data, error;
    NetResponse kept;
    bool judge;
    u64 unread;
};

/**
 * Free a request; the network is told when it goes on.
 * @param q (FarRequest*)
 * @return (void)
 */
static void request_free(FarRequest* q) {
    if (q->r)
        net_cancel(q->r);
    buf_free(&q->head);
    buf_free(&q->data);
    buf_free(&q->error);
    buf_free(&q->about);
    drop_own(&q->referrer);
    drop_own(&q->policy);
    drop_own(&q->top);
    net_response_clear(&q->kept);
    free(q);
}

/**
 * Free all requests of a renderer.
 * @param pr (FarProcess*)
 * @return (void)
 */
void far_requests_free(FarProcess* pr) {
    for (size_t i = 0; i < pr->requests.n; i++)
        request_free(pr->requests.p[i]);
    vec_free(&pr->requests);
}

/**
 * Find a request.
 * @param pr (FarProcess*)
 * @param page (u32) its number, which counts for the document of one
 * @param id (u64)
 * @return (FarRequest*) or NULL
 */
static FarRequest* find(FarProcess* pr, u32 page, u64 id) {
    for (size_t i = 0; i < pr->requests.n; i++)
        if (pr->requests.p[i]->id == id && (id != FAR_DOCUMENT || pr->requests.p[i]->page == page))
            return pr->requests.p[i];
    return NULL;
}

/**
 * Send what there is of an answer, as far as the channel has room.
 * @param q (FarRequest*)
 * @return (bool) true: some went
 */
static bool send_some(FarRequest* q) {
    IpcChannel* c = sandbox_channel(q->pr->process);
    bool went     = false;
    if (q->judge)
        return false;
    if (!q->open && q->head.n && ipc_unsent(c) < BACKLOG) {
        const Str left = far_send_parts(c, buf_str(&q->head));
        far_send_process(q->pr, FM_HEAD, q->page, &(FmBlock){q->id, left});
        buf_free(&q->head);
        q->open = went = true;
    }
    size_t at = 0;
    while (at < q->data.n && ipc_unsent(c) < BACKLOG) {
        const Str part = str_sub(buf_str(&q->data), at, at + FAR_BLOCK_MAX / 2);
        if (!far_send_process(q->pr, FM_DATA, q->page, &(FmBlock){q->id, part}))
            break;
        q->unread += part.n;
        at += part.n;
        went = true;
    }
    if (at) {
        memmove(q->data.p, q->data.p + at, q->data.n - at);
        q->data.n -= at;
    }
    if (q->ended && !q->data.n && !q->said) {
        q->said = true;
        far_send_process(q->pr, FM_DONE, q->page,
                         &(FmBlock){q->id, str_sub(buf_str(&q->error), 0, 4096)});
        return true;
    }
    return went;
}

/**
 * Tell whether a request is over that the renderer has not heard the end of.
 * @param pr (const FarProcess*)
 * @return (bool)
 */
bool far_owes(const FarProcess* pr) {
    for (size_t i = 0; i < pr->requests.n; i++)
        if (pr->requests.p[i]->ended)
            return true;
    return false;
}

/**
 * Send on what waits, and forget the requests that are over.
 * @param pr (FarProcess*)
 * @return (bool)
 */
bool far_flush(FarProcess* pr) {
    bool went = far_sockets_flush(pr);
    for (size_t i = 0; i < pr->requests.n;) {
        FarRequest* q = pr->requests.p[i];
        went |= send_some(q);
        if (q->ended && !q->data.n && !q->judge) {
            vec_remove(&pr->requests, i);
            request_free(q);
        } else {
            i++;
        }
    }
    return went;
}

/**
 * Judge an answer that is no business of the renderer unless it is something that pages show, now
 * that its first bytes are there or it has none.
 * @param q (FarRequest*)
 * @param first (Str)
 * @return (void)
 */
static void judge(FarRequest* q, Str first) {
    if (!q->judge)
        return;
    q->judge = false;
    if (broker_response_allowed(&q->pr->who, &q->kept, first)) {
        net_response_put(&q->kept, false, &q->head);
        return;
    }
    headers_free(&q->kept.headers);
    headers_free(&q->kept.raw_headers);
    net_response_put(&q->kept, false, &q->head);
    q->ended = true;
    net_cancel(q->r);
    q->r = NULL;
}

/**
 * NetCallbacks.headers of a request.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    FarRequest* q       = ud;
    const FarGuestAsk a = {.page     = q->page,
                           .frame    = q->frame,
                           .id       = q->id,
                           .referrer = q->referrer,
                           .policy   = q->policy,
                           .top      = q->top,
                           .about    = buf_str(&q->about)};
    if (q->guest && far_frame_takes(q->pr, &a, r, q->r, &q->error)) {
        q->r     = NULL;
        q->ended = true;
        return;
    }
    if (q->guest && !far_speaks_for(q->pr, r->raw_url.href))
        far_guest(q->pr, r->raw_url.href, false);
    if (r->type == RESP_OPAQUE && !q->guest) {
        q->judge = true;
        Buf copy = {0};
        net_response_put(r, true, &copy);
        net_response_get(buf_str(&copy), &q->kept);
        buf_free(&copy);
        return;
    }
    net_response_put(r, q->guest || r->type == RESP_BASIC, &q->head);
    send_some(q);
}

/**
 * NetCallbacks.data of a request: what the renderer has not read counts as unread.
 * @param ud (void*)
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(void* ud, Str chunk) {
    FarRequest* q = ud;
    judge(q, chunk);
    if (q->ended)
        return;
    buf_puts(&q->data, chunk);
    net_unread(q->r, (ptrdiff_t)chunk.n);
    send_some(q);
}

/**
 * NetCallbacks.sent of a request.
 * @param ud (void*)
 * @param sent (u64)
 * @param total (u64)
 * @return (void)
 */
static void on_sent(void* ud, u64 sent, u64 total) {
    FarRequest* q = ud;
    far_send_process(q->pr, FM_SENT, q->page, &(FmSent){q->id, sent, total});
}

/**
 * NetCallbacks.done of a request.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* error) {
    FarRequest* q = ud;
    q->r          = NULL;
    if (!error)
        judge(q, S(""));
    q->judge = false;
    if (error && !q->ended)
        buf_puts(&q->error, str_c(error));
    q->ended = true;
}

/**
 * Look for a site among those of a renderer.
 * @param pr (const FarProcess*)
 * @param of (Str) an origin, an address or a storage key
 * @param top (bool) one of a tab, not only of a frame
 * @return (bool)
 */
static bool has_site(const FarProcess* pr, Str of, bool top) {
    Buf site = {0};
    bool ok =
        sandbox_site(of, &site) && str_eq(buf_str(&site), pr->who.site) && (!top || pr->tabbed);
    for (size_t i = 0; i < pr->guests.n && !ok; i++)
        ok = (pr->guests.p[i].top || !top) && str_eq(buf_str(&site), pr->guests.p[i].site);
    buf_free(&site);
    return ok;
}

/**
 * Tell whether an origin, an address or a storage key belongs to a site of a renderer.
 * @param pr (const FarProcess*)
 * @param of (Str)
 * @return (bool)
 */
bool far_speaks_for(const FarProcess* pr, Str of) { return has_site(pr, of, false); }

/**
 * Tell whether a text is an origin that a renderer may speak as: "null", or one of its sites,
 * written as it goes into a header and with nothing after it.
 * @param pr (const FarProcess*)
 * @param origin (Str)
 * @return (bool)
 */
bool far_origin_of(const FarProcess* pr, Str origin) {
    Url u;
    Buf b = {0};
    if (str_eq(origin, S("null")))
        return true;
    if (!far_speaks_for(pr, origin) || !url_parse(origin, NULL, &u))
        return false;
    url_origin(&u, &b);
    const bool ok = str_eq(buf_str(&b), origin) || str_eq(origin, S("file://"));
    url_free(&u);
    buf_free(&b);
    return ok;
}

/**
 * Tell whether a site of a renderer is that of a tab.
 * @param pr (const FarProcess*)
 * @param of (Str)
 * @return (bool)
 */
bool far_is_top(const FarProcess* pr, Str of) { return has_site(pr, of, true); }

/**
 * Tell whether a renderer has a tab that the network knows by a name: that of a site, or one of a
 * document without an origin, which site_partition makes from its site or from two numbers.
 * @param pr (const FarProcess*)
 * @param top (Str)
 * @return (bool)
 */
bool far_has_tab(const FarProcess* pr, Str top) {
    if (far_in_tab_of(pr, top, false))
        return true;
    if (!str_starts(top, S("null ")))
        return far_is_top(pr, top);
    const Str rest = str_sub(top, 5, top.n);
    size_t i       = 0;
    while (i < rest.n && (rest.p[i] == ' ' || (rest.p[i] >= '0' && rest.p[i] <= '9')))
        i++;
    return i == rest.n || far_is_top(pr, rest);
}

/**
 * Append headers but for the one that the engine sets and no script may: it asks for video as it is
 * in the file.
 * @param lines (Str) "name: value\n" each
 * @param out (Buf*)
 * @return (void)
 */
static void headers_of_page(Str lines, Buf* out) {
    while (lines.n) {
        const ptrdiff_t end = str_find_ch(lines, '\n');
        const Str line      = str_sub(lines, 0, end < 0 ? lines.n : (size_t)end + 1);
        if (!str_eq(line, S("Accept-Encoding: identity;q=1, *;q=0\n")))
            buf_puts(out, line);
        lines = str_sub(lines, line.n, lines.n);
    }
}

/**
 * Tell whether a request that no server is asked about first has only what a page may give one: a
 * method of links and forms, and headers that the engine or a page may set.
 * @param q (const FmFetch*)
 * @return (bool)
 */
static bool is_simple(const FmFetch* q) {
    static const char* const names[] = {"accept",
                                        "accept-encoding",
                                        "accept-language",
                                        "cache-control",
                                        "content-language",
                                        "content-type",
                                        "ping-from",
                                        "ping-to",
                                        "pragma",
                                        "range",
                                        "upgrade-insecure-requests"};
    static const char* const types[] = {"application/x-www-form-urlencoded", "multipart/form-data",
                                        "text/plain", "text/ping", "application/csp-report"};
    if (q->method.n && !str_eq(q->method, S("GET")) && !str_eq(q->method, S("HEAD")) &&
        !str_eq(q->method, S("POST")))
        return false;
    for (Str lines = q->headers; lines.n;) {
        const ptrdiff_t end = str_find_ch(lines, '\n');
        const Str line      = str_sub(lines, 0, end < 0 ? lines.n : (size_t)end);
        const ptrdiff_t at  = str_find_ch(line, ':');
        const Str name      = str_sub(line, 0, at < 0 ? line.n : (size_t)at);
        const Str value     = str_sub(line, name.n + 1, line.n);
        const ptrdiff_t cut = str_find_ch(value, ';');
        const Str type      = http_trim(str_sub(value, 0, cut < 0 ? value.n : (size_t)cut));
        bool known = false, typed = !str_ieq(name, S("content-type"));
        for (size_t i = 0; i < ARRAY_LEN(names); i++)
            known |= str_ieq(name, str_c(names[i]));
        for (size_t i = 0; i < ARRAY_LEN(types); i++)
            typed |= str_ieq(type, str_c(types[i]));
        if (!known || !typed)
            return false;
        lines = str_sub(lines, line.n + 1, lines.n);
    }
    return true;
}

/**
 * Tell whether an address is of the origin that a request comes from.
 * @param url (Str)
 * @param origin (Str)
 * @return (bool)
 */
static bool same_origin(Str url, Str origin) {
    Url u;
    Buf b = {0};
    if (!url_parse(url, NULL, &u))
        return false;
    url_origin(&u, &b);
    const bool same = !str_eq(origin, S("null")) && str_eq(buf_str(&b), origin);
    url_free(&u);
    buf_free(&b);
    return same;
}

/**
 * Hold a request against what the renderer is, with the checks of the broker.
 * @param pr (const FarProcess*)
 * @param q (const FmFetch*)
 * @return (SbVerdict)
 */
static SbVerdict check(const FarProcess* pr, const FmFetch* q) {
    if (q->origin.n && !far_origin_of(pr, q->origin))
        return SB_END;
    if (!far_has_tab(pr, q->top))
        return SB_END;
    const bool plugin = str_eq(q->dest, S("object")) || str_eq(q->dest, S("embed"));
    const bool frame  = q->mode == MODE_NAVIGATE && (plugin || str_eq(q->dest, S("iframe")));
    if (q->mode == MODE_NAVIGATE && !frame)
        return SB_END;
    if ((q->mode == MODE_NO_CORS || frame) && str_starts(q->url, S("http")) &&
        !same_origin(q->url, q->origin) && !is_simple(q))
        return SB_REFUSE;
    if (str_starts(q->url, S("chrome-extension://")))
        return frame || (q->method.n && !str_eq(q->method, S("GET"))) ? SB_REFUSE : SB_ALLOW;
    Buf headers = {0};
    headers_of_page(q->headers, &headers);
    RmFetch m         = {.url     = q->url,
                         .origin  = S("null"),
                         .method  = q->method.n ? q->method : S("GET"),
                         .headers = buf_str(&headers),
                         .dest    = frame || plugin ? S("") : q->dest,
                         .mode    = frame ? MODE_NO_CORS : q->mode};
    IpcIncoming in    = {.id = RM_FETCH, .body = &m};
    const SbVerdict v = broker_check(&pr->who, &in);
    buf_free(&headers);
    if (v == SB_END)
        LOGW("engine",
             "no page asks this way: " STR_FMT " for " STR_FMT " as " STR_FMT " in " STR_FMT,
             STR_ARG(str_sub(q->url, 0, 200)), STR_ARG(q->dest), STR_ARG(q->origin),
             STR_ARG(q->top));
    return v;
}

/**
 * Take headers apart that came as lines.
 * @param s (Str)
 * @param out (Headers*)
 * @return (void)
 */
static void read_headers(Str s, Headers* out) {
    while (s.n) {
        const ptrdiff_t end = str_find_ch(s, '\n');
        const Str line      = str_sub(s, 0, end < 0 ? s.n : (size_t)end);
        const ptrdiff_t at  = str_find_ch(line, ':');
        if (at > 0)
            headers_add(out, str_sub(line, 0, (size_t)at),
                        http_trim(str_sub(line, (size_t)at + 1, line.n)));
        s = str_sub(s, line.n + 1, s.n);
    }
}

/**
 * Start a request of a renderer.
 * @param pr (FarProcess*)
 * @param number (u32) of the page
 * @param m (const FmFetch*)
 * @return (bool) false when only one that was taken over would ask for it
 */
bool far_fetch(FarProcess* pr, u32 number, const FmFetch* m) {
    const FarWay* way = m->mode == MODE_NAVIGATE ? far_way(pr, number, m->frame, m->url) : NULL;
    FmFetch real      = *m;
    if (way) {
        real.url    = way->url;
        real.origin = S("null");
        real.method = way->method;
    }
    const SbVerdict v = check(pr, &real);
    if (v == SB_END || pr->requests.n >= REQUESTS_MAX || !m->id || find(pr, number, m->id))
        return false;
    FarRequest* q = xcalloc(1, sizeof *q);
    *q            = (FarRequest){.pr    = pr,
                                 .id    = m->id,
                                 .page  = number,
                                 .guest = m->mode == MODE_NAVIGATE,
                                 .frame = m->frame};
    vec_push(&pr->requests, q);
    buf_puts(&pr->now, way ? way->body : m->body);
    buf_puts(&q->about, m->about);
    const Far* f = far_of(pr, number);
    if (!f && !q->guest && pr->pages.n)
        f = pr->pages.p[0];
    if (v == SB_REFUSE || !f ||
        (far_host(f)->block && far_host(f)->block(far_host(f)->ud, real.url, m->dest))) {
        buf_puts(&q->error, S("blocked: this address"));
        q->ended = true;
        return true;
    }
    Headers headers = {0};
    read_headers(m->headers, &headers);
    if (way && way->type.n)
        headers_add(&headers, S("Content-Type"), way->type);
    const Str referrer    = way                               ? way->referrer
                            : far_speaks_for(pr, m->referrer) ? m->referrer
                                                              : S("");
    q->referrer           = own(referrer);
    q->policy             = own(way ? way->policy : m->policy);
    q->top                = own(m->top);
    const bool discreet   = (m->flags >> 2 & 1) || page_discreet(f->p, real.url);
    const CacheMode cache = way && way->anew ? CACHE_NO_CACHE : (CacheMode)m->cache;
    NetFetch n            = {.method          = real.method,
                             .url             = real.url,
                             .headers         = &headers,
                             .body            = buf_str(&pr->now),
                             .origin          = way           ? way->origin
                                                : m->origin.n ? m->origin
                                                              : S("null"),
                             .referrer        = referrer,
                             .referrer_policy = q->policy,
                             .integrity       = m->integrity,
                             .top_origin      = m->top,
                             .mode            = (ReqMode)m->mode,
                             .cred            = (CredMode)m->cred,
                             .redirect        = (RedirMode)m->redirect,
                             .cache           = cache,
                             .dest            = m->dest,
                             .priority        = (int)m->priority - 1000,
                             .force_preflight = m->flags & 1,
                             .keepalive       = m->flags >> 1 & 1,
                             .discreet        = discreet,
                             .withheld        = m->flags >> 3 & 1,
                             .same_site       = m->flags >> 4 & 1,
                             .embed           = m->flags >> 5 & 3,
                             .barred          = m->flags >> 7 & 1,
                             .from            = f->p->serial};
    const NetCallbacks cb = {
        .ud = q, .headers = on_headers, .data = on_data, .done = on_done, .sent = on_sent};
    near_limits(f->p->v, f->p->v->beyond, &n);
    n.near_ask = 0;
    n.barred |= !page_may_ask_storage(f->p);
    far_asking = m->by;
    q->r       = net_fetch(pr->b->net, &n, &cb);
    far_asking = 0;
    headers_free(&headers);
    return true;
}

/**
 * Stop a request that the renderer does not want any more.
 * @param pr (FarProcess*)
 * @param number (u32) of the page
 * @param id (u64)
 * @return (void)
 */
void far_cancel(FarProcess* pr, u32 number, u64 id) {
    FarRequest* q = find(pr, number, id);
    for (size_t i = 0; q && i < pr->requests.n; i++)
        if (pr->requests.p[i] == q) {
            vec_remove(&pr->requests, i);
            request_free(q);
            break;
        }
    if (id != FAR_DOCUMENT)
        far_frame_unasked(pr, number, id);
}

/**
 * Note that the renderer has used some bytes of an answer, or holds more of them. It has used no
 * more than it was sent, whatever it says.
 * @param pr (FarProcess*)
 * @param number (u32) of the page
 * @param m (const FmRead*)
 * @return (void)
 */
void far_read(FarProcess* pr, u32 number, const FmRead* m) {
    FarRequest* q = find(pr, number, m->id);
    if (!q || !q->r)
        return;
    const u64 n = m->less ? m->n : MIN(m->n, q->unread);
    q->unread   = m->less ? q->unread + n : q->unread - n;
    net_unread(q->r, m->less ? (ptrdiff_t)n : -(ptrdiff_t)n);
}

/**
 * Give the renderer the answer that its document comes from, which this process has asked for.
 * @param f (Far*)
 * @param r (NetRequest*) or NULL when all of it is here
 * @param head (Str)
 * @param body (Str)
 * @param done (bool)
 * @param error (Str)
 * @return (void)
 */
void far_give_document(Far* f, NetRequest* r, Str head, Str body, bool done, Str error) {
    far_cancel(f->pr, f->number, FAR_DOCUMENT);
    FarRequest* q = xcalloc(1, sizeof *q);
    q->pr         = f->pr;
    q->r          = done ? NULL : r;
    q->id         = FAR_DOCUMENT;
    q->page       = f->number;
    q->ended      = done;
    vec_push(&f->pr->requests, q);
    buf_puts(&q->head, head);
    buf_puts(&q->data, body);
    buf_puts(&q->error, error);
    if (q->r) {
        net_unread(q->r, (ptrdiff_t)body.n);
        net_hand_over(q->r, &(NetCallbacks){.ud = q, .data = on_data, .done = on_done}, S(""));
    }
    send_some(q);
}

/**
 * Tell whether a renderer may have what is stored under a key: it is of a site that it speaks for,
 * also inside a page of one.
 * @param pr (const FarProcess*)
 * @param key (Str) "https://a.example" or "https://a.example^https://site.example"
 * @param out (Buf*)
 * @return (bool)
 */
bool far_own_key(const FarProcess* pr, Str key, Buf* out) {
    const ptrdiff_t top = str_find_ch(key, '^');
    const Str origin    = top < 0 ? key : str_sub(key, 0, (size_t)top);
    const Str around    = top < 0 ? origin : str_sub(key, (size_t)top + 1, key.n);
    const u32 serial    = net_serial(pr->b->net);
    if (key.n > ORIGIN_MAX || str_find(key, S("^^")) >= 0 || !far_speaks_for(pr, origin) ||
        !(far_in_tab_of(pr, around, true) || far_has_tab(pr, around)) ||
        (top < 0 && !far_is_top(pr, around)))
        return false;
    buf_puts(out, key);
    if (serial)
        buf_printf(out, "^^%u", serial);
    return true;
}

/**
 * Keep bytes under a key of a map; empty ones are the end of it.
 * @param m (Map*) of Buf*
 * @param key (Str)
 * @param bytes (Str)
 * @return (void)
 */
static void note(Map* m, Str key, Str bytes) {
    Buf* old = map_get(m, key);
    if (old) {
        map_del(m, key);
        buf_free(old);
        free(old);
    }
    if (!bytes.n)
        return;
    Buf* b = xcalloc(1, sizeof *b);
    buf_puts(b, bytes);
    map_set(m, key, b);
}

/**
 * Free a map of buffers.
 * @param m (Map*)
 * @return (void)
 */
void far_notes_free(Map* m) {
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used) {
            buf_free(m->ents[i].val);
            free(m->ents[i].val);
        }
    map_free(m);
}

/**
 * Write what pages have stored whose sites may keep things from now on.
 * @param b (Browser*)
 * @return (void)
 */
void far_keep_sites(Browser* b) {
    for (size_t i = 0; i < b->unkept.cap; i++) {
        const Str key = b->unkept.ents[i].key;
        if (!b->unkept.ents[i].used || !net_site_kept(b->net, key))
            continue;
        store_put(b->net, key, buf_str(b->unkept.ents[i].val));
        buf_free(b->unkept.ents[i].val);
    }
    far_dbs_keep(b);
    far_sw_keep(b);
}

/**
 * Read or write what is stored under a key, for the tab alone or for all that comes.
 * @param pr (FarProcess*)
 * @param number (u32) of the page
 * @param q (const FmAsk*)
 * @param out (Buf*) when it is read
 * @return (bool) false: only a renderer that was taken over asks for that
 */
static bool stored(FarProcess* pr, u32 number, const FmAsk* q, Buf* out) {
    Net* net = pr->b->net;
    Buf key  = {0};
    Far* f   = far_of(pr, number);
    if (!far_own_key(pr, q->a, &key))
        return false;
    buf_puts(&pr->now, q->b);
    Map* map       = q->n ? (f ? &f->p->session : NULL) : &pr->b->unkept;
    const Buf* was = map ? map_get(map, buf_str(&key)) : NULL;
    if (q->what == FAR_STORE && was && was->n)
        buf_puts(out, buf_str(was));
    else if (q->what == FAR_STORE && !q->n)
        store_bytes(net, buf_str(&key), out);
    else if (q->what == FAR_SET_STORE && !q->n && net_site_kept(net, buf_str(&key)))
        store_put(net, buf_str(&key), buf_str(&pr->now));
    else if (q->what == FAR_SET_STORE && map)
        note(map, buf_str(&key), buf_str(&pr->now));
    buf_free(&key);
    return true;
}

/**
 * Tell whether an address is of another site than the one in the address bar.
 * @param url (Str)
 * @param top (Str)
 * @return (bool)
 */
static bool is_across(Str url, Str top) {
    Buf a = {0}, b = {0};
    const bool same =
        sandbox_site(url, &a) && sandbox_site(top, &b) && str_eq(buf_str(&a), buf_str(&b));
    buf_free(&a);
    buf_free(&b);
    return !same;
}

/**
 * Tell whether no document of a renderer may use what the user granted with storage access: what
 * it says of itself is not taken alone, and what has no page of its own never may.
 * @param pr (const FarProcess*)
 * @return (bool)
 */
bool far_all_barred(const FarProcess* pr) {
    for (size_t i = 0; i < pr->pages.n; i++)
        if (page_may_ask_storage(pr->pages.p[i]->p))
            return false;
    return true;
}

/**
 * Do what a renderer asks about cookies and stored data.
 * @param pr (FarProcess*)
 * @param number (u32) of the page
 * @param q (const FmAsk*)
 * @return (bool) false when only one that was taken over would ask
 */
bool far_serve(FarProcess* pr, u32 number, const FmAsk* q) {
    Buf out = {0};
    bool ok = true;
    if (q->what == FAR_COOKIES || q->what == FAR_SET_COOKIE) {
        Url u;
        if (!far_speaks_for(pr, q->a) || !far_has_tab(pr, q->top) || !url_parse(q->a, NULL, &u))
            return false;
        const bool across = q->n & FAR_CROSS || is_across(q->a, q->top);
        const bool barred = q->n & FAR_BARRED || far_all_barred(pr);
        if (q->what == FAR_COOKIES)
            cookies_frame_get(pr->b->net, &u, q->top, across, barred, &out);
        else
            cookies_frame_set(pr->b->net, &u, q->top, across, barred, str_sub(q->b, 0, 8192));
        url_free(&u);
    } else if (q->what == FAR_DB_READ || q->what == FAR_DB_LIST || q->what == FAR_DB_WRITE ||
               q->what == FAR_DB_DROP) {
        ok = far_dbs(pr, q, &out);
    } else if (q->what >= FAR_SW_LIST && q->what <= FAR_SW_FRONT && q->what != FAR_STORE &&
               q->what != FAR_SET_STORE) {
        ok = far_sw_serve(pr, number, q, &out);
    } else {
        ok = stored(pr, number, q, &out);
    }
    if (ok && q->what < FAR_ASKS) {
        const Str left = far_send_parts(sandbox_channel(pr->process), buf_str(&out));
        far_send_process(pr, FM_ANSWER, number, &(FmAnswer){true, left});
    }
    buf_free(&out);
    return ok;
}

/**
 * Forget what pages of a site have stored, and have renderers look at the store again.
 * @param b (Browser*)
 * @param site (Str) empty: every site
 * @return (void)
 */
void far_forget(Browser* b, Str site) {
    for (int i = -1; i < (int)b->pages.n; i++) {
        Map* m = i < 0 ? &b->unkept : &b->pages.p[i]->session;
        for (size_t k = 0; k < m->cap; k++)
            if (m->ents[k].used && net_key_of_site(m->ents[k].key, site))
                buf_free(m->ents[k].val);
    }
    far_dbs_forget(b, site);
    far_sw_forget(b, site);
    for (FarProcess* pr = b->renderers; pr; pr = pr->next)
        far_send_process(pr, FM_FORGET, 0, &(FmForget){str_sub(site, 0, 255)});
}
