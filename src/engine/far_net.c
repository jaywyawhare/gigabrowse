#include "far.h"

/**
 * Send a message to the browser; without it there is nothing left to do.
 * @param v (const FarView*) the page that it is about, or NULL
 * @param id (u32)
 * @param body (const void*)
 * @return (bool)
 */
bool far_child_send(const FarView* v, u32 id, const void* body) {
    if (!ipc_send(far_child.c, id, v ? v->number : 0, body))
        far_child.over = true;
    return !far_child.over;
}

/**
 * Hand an answer of the network to the front half of net.
 * @param in (const IpcIncoming*)
 * @param parts (Str) what belongs before its block
 * @return (bool) false: the message is about other things
 */
bool far_child_feed(const IpcIncoming* in, Str parts) {
    const FmBlock* b = in->body;
    if (in->id == FM_SENT) {
        const FmSent* s = in->body;
        net_feed_sent(far_child.net, s->id, s->sent, s->total);
        return true;
    }
    if (in->id == FM_SOCKET_NEWS) {
        const FmSocketNews* s = in->body;
        Buf all               = {0};
        buf_puts(&all, parts);
        buf_puts(&all, s->data);
        net_feed_socket(far_child.net, &(NetSocketNews){.id         = s->id,
                                                        .n          = s->n,
                                                        .what       = (NetSocketWhat)s->what,
                                                        .data       = buf_str(&all),
                                                        .extensions = s->extensions,
                                                        .code       = (int)s->code,
                                                        .flag       = s->flag});
        buf_free(&all);
        return true;
    }
    if (in->id != FM_HEAD && in->id != FM_DATA && in->id != FM_DONE)
        return false;
    const FarView* v = b->id == FAR_DOCUMENT ? far_view_of(in->serial) : NULL;
    const u64 id     = v ? v->document : b->id;
    if (in->id == FM_DATA) {
        net_feed_data(far_child.net, id, b->bytes);
    } else if (in->id == FM_DONE) {
        net_feed_done(far_child.net, id, b->bytes);
    } else {
        NetResponse r;
        Buf all = {0};
        buf_puts(&all, parts);
        buf_puts(&all, b->bytes);
        if (net_response_get(buf_str(&all), &r))
            net_feed_headers(far_child.net, id, &r);
        buf_free(&all);
    }
    return true;
}

/**
 * Hand in what is for the network now.
 * @param in (const IpcIncoming*)
 * @return (bool) false: the message waits with the others
 */
static bool now(const IpcIncoming* in) {
    const bool block    = in->id == FM_HEAD || in->id == FM_DATA || in->id == FM_DONE;
    const bool document = block && ((const FmBlock*)in->body)->id == FAR_DOCUMENT;
    return !document && far_child_feed(in, buf_str(&far_child.parts));
}

/**
 * Keep a message, with the parts before it, until the page is not at work.
 * @param in (const IpcIncoming*)
 * @return (void)
 */
static void keep(const IpcIncoming* in) {
    vec_push(&far_child.waiting, ((FarWaiting){.in = ipc_keep(in), .parts = far_child.parts}));
    far_child.parts = (Buf){0};
}

/**
 * Take in all that has come, or wait for the first of it.
 * @param timeout_ms (int)
 * @return (bool) false: the browser is gone
 */
bool far_child_pump(int timeout_ms) {
    IpcIncoming in;
    IpcResult r;
    while ((r = ipc_recv(far_child.c, &in, timeout_ms)) == IPC_GOT) {
        timeout_ms = 0;
        if (in.id == FM_PART) {
            buf_puts(&far_child.parts, ((const FmBlock*)in.body)->bytes);
            continue;
        }
        if (!far_child_memory(&in) && !now(&in))
            keep(&in);
        far_child.parts.n = 0;
    }
    far_child.over |= r != IPC_NOTHING;
    return !far_child.over;
}

/**
 * Return a text without what a message may not have in it, such as the half of a character that was
 * cut off.
 * @param s (Str)
 * @param hold (Buf*) where a changed one lives
 * @return (Str)
 */
Str far_clean(Str s, Buf* hold) {
    const char* at = s.p;
    while (at < s.p + s.n) {
        const u32 c   = utf8_next(&at, s.p + s.n);
        const bool no = !c || (c >= 0xD800 && c < 0xE000);
        char out[4];
        buf_put(hold, out, (size_t)utf8_put(out, no ? 0xFFFD : c));
    }
    return buf_str(hold);
}

/**
 * Ask the browser something and wait, while nothing else of this process runs.
 * @param v (const FarView*) or NULL
 * @param q (FmAsk)
 * @param out (Buf*) or NULL
 * @return (bool) what it says
 */
bool far_child_ask(const FarView* v, FmAsk q, Buf* out) {
    Buf hold = {0};
    q.b      = far_send_parts(far_child.c, q.b);
    q.a      = far_clean(q.a, &hold);
    q.doc    = far_doc_now(v);
    far_child_send(v, FM_ASK, &q);
    buf_free(&hold);
    if (far_child.over)
        return false;
    for (;;) {
        IpcIncoming in;
        const IpcResult r = ipc_recv(far_child.c, &in, -1);
        if (r != IPC_GOT) {
            far_child.over = true;
            return false;
        }
        if (in.id == FM_PART) {
            buf_puts(&far_child.parts, ((const FmBlock*)in.body)->bytes);
            continue;
        }
        if (in.id == FM_ANSWER) {
            const FmAnswer* a = in.body;
            if (out) {
                buf_puts(out, buf_str(&far_child.parts));
                buf_puts(out, a->text);
            }
            far_child.parts.n = 0;
            return a->ok;
        }
        const FmCall* sheets = q.what == FAR_PRINTED && in.id == FM_CALL ? in.body : NULL;
        FarView* on          = sheets ? far_view_of(in.serial) : NULL;
        if (on && (sheets->what == FAR_PRINT || sheets->what == FAR_EVAL))
            far_child_call(on, sheets, buf_str(&far_child.parts));
        else if (!far_child_memory(&in) && !now(&in))
            keep(&in);
        far_child.parts.n = 0;
    }
}

/**
 * Tell the browser something.
 * @param v (const FarView*) or NULL
 * @param what (u32) FarTell
 * @param n (u32)
 * @param a (Str)
 * @param b (Str)
 * @return (void)
 */
void far_child_tell(const FarView* v, u32 what, u32 n, Str a, Str b) {
    Buf hold = {0};
    b        = far_send_parts(far_child.c, b);
    a        = far_clean(str_sub(a, 0, 64 << 10), &hold);
    far_child_send(v, FM_TELL,
                   &(FmAsk){.what = what, .n = n, .doc = far_doc_now(v), .a = a, .b = b});
    buf_free(&hold);
    ipc_flush(far_child.c, 5000);
}

/**
 * NetElsewhere.fetch.
 * @param ud (void*)
 * @param id (u64)
 * @param f (const NetFetch*)
 * @return (void)
 */
static void fetch(void* ud, u64 id, const NetFetch* f) {
    FarView* v = far_view_at(browser_page(far_child.b, f->from));
    Page* page = browser_page(far_child.b, f->from);
    if (f->mode == MODE_NAVIGATE && page && !is_inner(page)) {
        if (v)
            v->document = id;
        return;
    }
    if (f->mode == MODE_NAVIGATE && v && page && page->parent != v->p)
        away_report(v, true);
    Buf headers = {0};
    for (size_t i = 0; f->headers && i < f->headers->n; i++) {
        buf_puts(&headers, f->headers->p[i].name);
        buf_puts(&headers, S(": "));
        buf_puts(&headers, f->headers->p[i].value);
        buf_putc(&headers, '\n');
    }
    if (f->url.n > 128 << 10 || headers.n > 64 << 10) {
        net_feed_done(far_child.net, id, S("url: it is too long"));
        buf_free(&headers);
        return;
    }
    Buf about = {0};
    if (f->mode == MODE_NAVIGATE && page)
        away_about(page, &about);
    const u32 flags = f->force_preflight | f->keepalive << 1 | f->discreet << 2 | f->withheld << 3 |
                      f->same_site << 4 | (u32)f->embed << 5 | (u32)f->barred << 7;
    const Str body  = far_send_parts(far_child.c, f->body);
    const u32 by    = v && v->p->serial != f->from ? f->from : 0;
    far_child_send(v, FM_FETCH,
                   &(FmFetch){.id        = id,
                              .url       = f->url,
                              .frame     = f->mode == MODE_NAVIGATE && page ? page->serial : 0,
                              .origin    = f->origin,
                              .method    = f->method,
                              .referrer  = str_sub(f->referrer, 0, 64 << 10),
                              .policy    = f->referrer_policy,
                              .integrity = str_sub(f->integrity, 0, 4096),
                              .dest      = f->dest,
                              .mode      = f->mode,
                              .cred      = f->cred,
                              .redirect  = f->redirect,
                              .cache     = f->cache,
                              .priority  = (u32)(CLAMP(f->priority, -1000, 1000) + 1000),
                              .flags     = flags,
                              .top       = str_sub(f->top_origin, 0, 4096),
                              .about     = buf_str(&about),
                              .by        = by,
                              .headers   = buf_str(&headers),
                              .body      = body});
    buf_free(&about);
    buf_free(&headers);
}

/**
 * NetElsewhere.socket.
 * @param ud (void*)
 * @param s (const NetSocket*)
 * @return (void)
 */
static void do_socket(void* ud, const NetSocket* s) {
    const Str data = far_send_parts(far_child.c, s->data);
    far_child_send(NULL, FM_SOCKET,
                   &(FmSocket){.id        = s->id,
                               .what      = s->what,
                               .code      = (u32)CLAMP(s->code, 0, 65535),
                               .binary    = s->binary,
                               .transport = s->transport,
                               .barred    = s->barred,
                               .url       = s->what == NET_SOCKET_OPEN ? s->url : S(""),
                               .origin    = s->what == NET_SOCKET_OPEN ? s->origin : S(""),
                               .top       = s->what == NET_SOCKET_OPEN ? s->top : S(""),
                               .protocols = str_sub(s->protocols, 0, 16 << 10),
                               .data      = data});
}

/**
 * Find the page whose document a request brings.
 * @param id (u64)
 * @return (const FarView*) NULL: it brings something else
 */
static const FarView* document_of(u64 id) {
    for (size_t i = 0; i < far_child.views.n; i++)
        if (far_child.views.p[i]->document == id)
            return far_child.views.p[i];
    return NULL;
}

/**
 * NetElsewhere.cancel.
 * @param ud (void*)
 * @param id (u64)
 * @return (void)
 */
static void cancel(void* ud, u64 id) {
    const FarView* v = document_of(id);
    far_child_send(v, FM_CANCEL, &(FmId){v ? FAR_DOCUMENT : id});
}

/**
 * NetElsewhere.read.
 * @param ud (void*)
 * @param id (u64)
 * @param n (i64)
 * @return (void)
 */
static void used(void* ud, u64 id, i64 n) {
    const FarView* v = document_of(id);
    far_child_send(
        v, FM_READ,
        &(FmRead){.id = v ? FAR_DOCUMENT : id, .n = (u64)(n < 0 ? -n : n), .less = n < 0});
}

/**
 * NetElsewhere.pump.
 * @param ud (void*)
 * @param timeout_ms (int)
 * @return (bool)
 */
static bool pump(void* ud, int timeout_ms) { return far_child_pump(timeout_ms); }

/**
 * NetElsewhere.cookies_get.
 * @param ud (void*)
 * @param u (const Url*)
 * @param top (Str)
 * @param cross_site (bool)
 * @param barred (bool)
 * @param out (Buf*)
 * @return (void)
 */
static void cookies(void* ud, const Url* u, Str top, bool cross_site, bool barred, Buf* out) {
    const u32 n = (cross_site ? FAR_CROSS : 0) | (barred ? FAR_BARRED : 0);
    far_child_ask(NULL, (FmAsk){.what = FAR_COOKIES, .n = n, .a = u->href, .top = top}, out);
}

/**
 * NetElsewhere.cookies_set.
 * @param ud (void*)
 * @param u (const Url*)
 * @param top (Str)
 * @param cross_site (bool)
 * @param barred (bool)
 * @param line (Str)
 * @return (void)
 */
static void set_cookie(void* ud, const Url* u, Str top, bool cross_site, bool barred, Str line) {
    far_child_send(NULL, FM_TELL,
                   &(FmAsk){.what = FAR_SET_COOKIE,
                            .n    = (cross_site ? FAR_CROSS : 0) | (barred ? FAR_BARRED : 0),
                            .a    = u->href,
                            .top  = top,
                            .b    = str_sub(line, 0, 8192)});
}

/**
 * Tell whose the data under a key are: those of one tab have its serial number in front.
 * @param key (Str*) loses that
 * @return (const FarView*) NULL: they are for all tabs
 */
static const FarView* tab_of(Str* key) {
    const ptrdiff_t at = str_find_ch(*key, WEB_SESSION_MARK);
    if (at < 0)
        return NULL;
    const u32 serial = (u32)strtoul(key->p, NULL, 10);
    *key             = str_sub(*key, (size_t)at + 1, key->n);
    for (size_t i = 0; i < far_child.views.n; i++)
        if (far_child.views.p[i]->p && far_child.views.p[i]->p->serial == serial)
            return far_child.views.p[i];
    return NULL;
}

/**
 * NetElsewhere.store_load.
 * @param ud (void*)
 * @param key (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void load(void* ud, Str key, Buf* out) {
    const bool tab   = str_find_ch(key, WEB_SESSION_MARK) >= 0;
    const FarView* v = tab_of(&key);
    far_child_ask(v, (FmAsk){.what = FAR_STORE, .n = tab, .a = key}, out);
}

/**
 * NetElsewhere.store_save.
 * @param ud (void*)
 * @param key (Str)
 * @param bytes (Str)
 * @return (void)
 */
static void save(void* ud, Str key, Str bytes) {
    const bool tab   = str_find_ch(key, WEB_SESSION_MARK) >= 0;
    const FarView* v = tab_of(&key);
    if (v || !tab)
        far_child_tell(v, FAR_SET_STORE, tab, key, bytes);
}

/**
 * Return the network of a renderer.
 * @return (NetElsewhere)
 */
NetElsewhere far_net(void) {
    return (NetElsewhere){.fetch       = fetch,
                          .cancel      = cancel,
                          .read        = used,
                          .pump        = pump,
                          .cookies_get = cookies,
                          .cookies_set = set_cookie,
                          .store_load  = load,
                          .store_save  = save,
                          .socket      = do_socket};
}
