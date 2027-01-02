#include "http.h"

/**
 * Start a request that waits for the host's answer.
 * @param n (Net*)
 * @param cb (const NetCallbacks*)
 * @param s (const NetSource*) told when the caller leaves; must not call back into the request
 * @return (NetRequest*) as from net_fetch; the host uses it until it ends it or s->left is called
 */
NetRequest* net_outside(Net* n, const NetCallbacks* cb, const NetSource* s) {
    NetRequest* r = request_new(n, cb, 1);
    r->source     = xmalloc(sizeof *r->source);
    *r->source    = *s;
    return r;
}

/**
 * Tell the host that it need not go on, once.
 * @param r (NetRequest*)
 * @return (void)
 */
void outside_left(NetRequest* r) {
    NetSource s = r->source ? *r->source : (NetSource){0};
    free(r->source);
    r->source = NULL;
    if (s.left)
        s.left(s.ud);
}

/**
 * Tell the host that n more bytes have been read, or fewer when the caller keeps some.
 * @param r (NetRequest*)
 * @param n (ptrdiff_t)
 * @return (void)
 */
void outside_eased(NetRequest* r, ptrdiff_t n) {
    if (r->source && r->source->eased)
        r->source->eased(r->source->ud, n);
}

/**
 * Give the head of the answer, or end the request with an error when its type does not fit.
 * @param r (NetRequest*)
 * @param dest (Str) as in NetFetch
 * @param h (NetResponse*) malloc'd with all it holds; taken over
 * @return (bool) false: the request is over
 */
bool net_outside_head(NetRequest* r, Str dest, NetResponse* h) {
    if (nosniff_blocked(&h->raw_headers, dest)) {
        response_free(h);
        net_outside_end(r, "blocked: MIME type does not fit the destination");
        return false;
    }
    h->t_headers = now_ms();
    h->protocol  = "";
    Event* e     = xcalloc(1, sizeof *e);
    *e           = (Event){.type = EV_HEADERS, .r = r, .resp = h};
    post_event(r->net, e);
    return true;
}

/**
 * Give a piece of the body.
 * @param r (NetRequest*)
 * @param chunk (Str)
 * @return (void)
 */
void net_outside_data(NetRequest* r, Str chunk) {
    if (chunk.n)
        post_data(r, chunk);
}

/**
 * End the answer; the host does not use the request any more.
 * @param r (NetRequest*)
 * @param error (const char*) with its class as in NetCallbacks.done, NULL on success
 * @return (void)
 */
void net_outside_end(NetRequest* r, const char* error) {
    free(r->source);
    r->source = NULL;
    Event* e  = xcalloc(1, sizeof *e);
    e->type   = EV_DONE;
    e->r      = r;
    e->text   = error ? str_dupz(str_c(error)) : NULL;
    e->t      = now_ms();
    post_event(r->net, e);
}

/**
 * Let the network answer after all; nothing was given yet and the host is done with the request.
 * @param r (NetRequest*)
 * @param f (const NetFetch*) copied
 * @return (void)
 */
void net_outside_send(NetRequest* r, const NetFetch* f) {
    free(r->source);
    r->source = NULL;
    atomic_fetch_add(&r->refs, 1);
    request_send(r, f);
}

/**
 * Copy the head of a response, for net_outside_head to pass on.
 * @param r (const NetResponse*)
 * @return (NetResponse*)
 */
NetResponse* net_response_copy(const NetResponse* r) {
    NetResponse* c      = xmalloc(sizeof *c);
    *c                  = *r;
    c->status_text      = str_c(str_dupz(r->status_text));
    c->raw_via          = str_c(str_dupz(r->raw_via));
    c->raw_proxy        = r->raw_proxy ? str_dupz(str_c(r->raw_proxy)) : NULL;
    c->headers          = (Headers){0};
    c->raw_headers      = (Headers){0};
    c->raw_sent         = (Headers){0};
    const Headers* of[] = {&r->headers, &r->raw_headers, &r->raw_sent};
    Headers* to[]       = {&c->headers, &c->raw_headers, &c->raw_sent};
    for (size_t k = 0; k < ARRAY_LEN(of); k++)
        for (size_t i = 0; i < of[k]->n; i++)
            headers_add(to[k], of[k]->p[i].name, of[k]->p[i].value);
    c->url.port = c->raw_url.port = -1;
    if (!r->url.href.n || !url_parse(r->url.href, NULL, &c->url))
        c->url = (Url){.port = -1};
    if (!r->raw_url.href.n || !url_parse(r->raw_url.href, NULL, &c->raw_url))
        c->raw_url = (Url){.port = -1};
    return c;
}

/**
 * Free a copied head that was not passed on.
 * @param r (NetResponse*) may be NULL
 * @return (void)
 */
void net_response_free(NetResponse* r) { response_free(r); }

/**
 * Tell whether a request is still answered from outside the network, as by a service worker.
 * @param r (const NetRequest*)
 * @return (bool)
 */
bool net_outside_waits(const NetRequest* r) { return r->source != NULL; }

/**
 * Copy a request with all its strings.
 * @param a (Arena*) for the strings
 * @param f (const NetFetch*)
 * @param h (Headers*) empty; gets the headers, and the caller frees it
 * @return (NetFetch)
 */
NetFetch net_fetch_copy(Arena* a, const NetFetch* f, Headers* h) {
    NetFetch c = *f;
    Str* s[]   = {&c.method,          &c.url,       &c.body,       &c.origin, &c.referrer,
                  &c.referrer_policy, &c.integrity, &c.top_origin, &c.dest};
    for (size_t i = 0; i < ARRAY_LEN(s); i++)
        if (s[i]->p)
            *s[i] = arena_str(a, *s[i]);
    for (size_t i = 0; f->headers && i < f->headers->n; i++)
        headers_add(h, f->headers->p[i].name, f->headers->p[i].value);
    c.headers = f->headers ? h : NULL;
    return c;
}
