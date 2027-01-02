#include "internal.h"

/**
 * Set what the host does for service workers, and go on with push messages if sites have them.
 * @param b (Browser*)
 * @param h (const ServiceHooks*) copied
 * @return (void)
 */
void browser_set_service_hooks(Browser* b, const ServiceHooks* h) {
    b->service = *h;
    engine_enter(b);
    web_sw_start(b);
    engine_leave(b);
}

/**
 * The user has changed what sites may do: subscriptions to push messages may have to end.
 * @param b (Browser*)
 * @return (void)
 */
void browser_service_permits(Browser* b) {
    engine_enter(b);
    web_sw_permits(b);
    far_sw_permits(b);
    engine_leave(b);
}

/**
 * Return the origin of the service that brings push messages.
 * @param b (const Browser*)
 * @return (const char*) "" for none
 */
const char* browser_push_service(const Browser* b) { return b->push; }

/**
 * Tell whether the host refuses a request, as it would to a page of the site.
 * @param b (Browser*)
 * @param a (const ServiceAsk*)
 * @param f (const NetFetch*)
 * @return (bool)
 */
static bool refused(Browser* b, const ServiceAsk* a, const NetFetch* f) {
    for (size_t i = 0; i < b->pages.n; i++) {
        Page* p = b->pages.p[i];
        if (!p->parent && !p->dead && p->h.block && str_eq(p->v->site->ser, a->top))
            return p->h.block(p->h.ud, f->url, f->dest);
    }
    return b->service.block && b->service.block(b->service.ud, a->top, f->url, f->dest);
}

/**
 * Parse the policies that came with the script of a service worker.
 * @param a (const ServiceAsk*)
 * @return (Csp*) to unref; NULL for none
 */
static Csp* policy_of(const ServiceAsk* a) {
    Url self;
    if (!a->csp.n || !url_parse(a->url, NULL, &self))
        return NULL;
    Csp* c = csp_add(NULL, a->csp, &self, false, false);
    url_free(&self);
    return c;
}

/**
 * Tell whether a service worker may open a WebSocket or a WebTransport session.
 * @param b (Browser*)
 * @param a (const ServiceAsk*)
 * @param url (Str)
 * @param dest (Str) as in page_csp_socket
 * @return (bool)
 */
bool browser_service_socket(Browser* b, const ServiceAsk* a, Str url, Str dest) {
    Csp* c  = policy_of(a);
    bool ok = !b->get_only && csp_allows(c, S(""), url, false) &&
              !refused(b, a, &(NetFetch){.url = url, .dest = dest});
    csp_unref(c);
    return ok;
}

/**
 * Tell what a service worker is held to when strings become code.
 * @param a (const ServiceAsk*)
 * @return (CspWorker)
 */
CspWorker browser_service_csp(const ServiceAsk* a) { return csp_worker(policy_of(a)); }

/**
 * Send a request that a service worker makes, or that is made for one.
 * @param b (Browser*)
 * @param a (const ServiceAsk*) who asks
 * @param in (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) as from net_fetch
 */
NetRequest* browser_service_fetch(Browser* b, const ServiceAsk* a, const NetFetch* in,
                                  const NetCallbacks* cb) {
    NetFetch f   = *in;
    Buf up       = {0};
    Csp* c       = policy_of(a);
    bool reads   = !f.method.n || str_eq(f.method, S("GET")) || str_eq(f.method, S("HEAD"));
    f.top_origin = a->top;
    f.barred     = true;
    f.aside      = true;
    f.outside    = browser_service_beyond(b, a);
    f.near_ask   = 0;
    f.discreet   = b->service.discreet && b->service.discreet(b->service.ud, a->top);
    if (web_is_sealed() && f.mode == MODE_NAVIGATE) {
        f.mode     = MODE_SAME_ORIGIN;
        f.redirect = REDIR_MANUAL;
        f.dest     = S("");
    }
    if (c && csp_upgrade(c, f.url, &up))
        f.url = buf_str(&up);
    if (!csp_allows(c, f.dest, f.url, false) || refused(b, a, &f) || (b->get_only && !reads) ||
        str_starts(f.url, S("file:")) || str_starts(f.url, S("blob:")))
        f = (NetFetch){.method = S("GET"), .url = S("about:refused"), .origin = in->origin};
    csp_unref(c);
    NetRequest* r = net_fetch(b->net, &f, cb);
    buf_free(&up);
    return r;
}

/**
 * Return the number that what is made up for scripts is drawn from, as in the pages of a site.
 * @param b (Browser*)
 * @param top (Str) origin of the top-level site
 * @return (u64) 0: nothing is made up
 */
u64 browser_service_mask(Browser* b, Str top) {
    Url u;
    if (b->leave)
        return b->service_mask;
    if (!b->service.discreet || !b->service.discreet(b->service.ud, top) ||
        !url_parse(top, NULL, &u))
        return 0;
    Str site = psl_registrable_domain(u.host);
    u64 mask = mask_of(b, site.n ? site : u.host);
    url_free(&u);
    return mask;
}

/**
 * Tell what the user said about a permission of an origin.
 * @param b (Browser*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
PermState browser_service_permission(Browser* b, Str origin, Permission what) {
    return b->service.permission ? b->service.permission(b->service.ud, origin, what) : PERM_BLOCK;
}

/**
 * Show a notification of a service worker.
 * @param b (Browser*)
 * @param n (WebNotice*) gets its id
 * @return (u32) the id, or 0 when it is not shown
 */
u32 browser_service_notify(Browser* b, WebNotice* n) {
    n->id = MAX(1u, ++b->notices);
    return b->service.notify && b->service.notify(b->service.ud, n) ? n->id : 0;
}

/**
 * Take a notification of a service worker away.
 * @param b (Browser*)
 * @param id (u32)
 * @return (void)
 */
void browser_service_unnotify(Browser* b, u32 id) {
    if (b->service.unnotify)
        b->service.unnotify(b->service.ud, id);
}

/**
 * Tell service workers what became of one of their notifications.
 * @param b (Browser*)
 * @param id (u32)
 * @param e (NoticeEvent)
 * @return (bool) a service worker hears of it
 */
bool browser_service_noticed(Browser* b, u32 id, NoticeEvent e) {
    engine_enter(b);
    bool known = far_sw_noticed(b, id, e) || web_sw_noticed(b, id, e);
    engine_leave(b);
    return known;
}

/**
 * Open a tab for a service worker, or bring the one of a page to the front.
 * @param b (Browser*)
 * @param p (Page*) or NULL for a new one
 * @param url (Str) for a new one
 * @return (Page*) the page of the tab, or NULL
 */
Page* browser_service_open(Browser* b, Page* p, Str url) {
    if (p)
        return b->service.front && b->service.front(b->service.ud, root_of(p)) ? p : NULL;
    return b->service.open ? b->service.open(b->service.ud, url) : NULL;
}

/**
 * Let the service workers of a browser do what they wait for, when it may have no page that does.
 * @param b (Browser*)
 * @return (f64) when they want to go on without news from the network, or INFINITY
 */
f64 browser_service_step(Browser* b) {
    if (b->depth)
        return INFINITY;
    f64 next = INFINITY;
    if (b->sw_asks.n || b->sw_stays.n) {
        engine_enter(b);
        next = far_sw_turn(b);
        engine_leave(b);
    }
    if (web_sw_busy(b)) {
        engine_enter(b);
        net_poll(b->net);
        web_sw_turn(b);
        engine_leave(b);
    }
    return MIN(next, web_sw_wake(b));
}

/**
 * Tell whether service workers of sites run in renderers, and none may here.
 * @param b (const Browser*)
 * @return (bool)
 */
bool browser_service_apart(const Browser* b) { return b->processes; }

/**
 * Pass a push message on to the renderer of its site.
 * @param b (Browser*)
 * @param key (Str)
 * @param scope (Str)
 * @param has (bool) there are data
 * @param data (Str)
 * @return (void)
 */
void browser_service_pushed(Browser* b, Str key, Str scope, bool has, Str data) {
    far_sw_push(b, key, scope, has, data);
}
