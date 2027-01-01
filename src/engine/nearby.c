#include "internal.h"

/**
 * Return the permission that a place needs.
 * @param bit (u8) one of NEAR_
 * @return (Permission)
 */
static Permission needed(u8 bit) { return bit == NEAR_COMPUTER ? PERM_PROGRAMS : PERM_DEVICES; }

/**
 * Tell how near the host of an address is.
 * @param b (const Browser*)
 * @param url (Str)
 * @return (u8) NEAR_ bit; 0 for the internet, and for what has no host
 */
static u8 near_of(const Browser* b, Str url) {
    Url u;
    if (!url_parse(url, NULL, &u))
        return 0;
    const u8 near = net_host_near(b->net, u.host);
    url_free(&u);
    return near;
}

/**
 * Tell whether a document and all around it came securely, so that nobody on the way could have
 * put a request into it.
 * @param v (const View*)
 * @return (bool)
 */
static bool came_securely(const View* v) {
    for (const Page* p = v->p; p; p = p->parent) {
        Str origin = p->v->site->ser;
        if (!str_starts(origin, S("https://")) &&
            !(str_starts(origin, S("http://")) && near_of(v->p->b, origin) == NEAR_COMPUTER))
            return false;
    }
    return true;
}

/**
 * Fill in where a request may not go, and what of that the user can still decide.
 * @param v (const View*) whose permission counts
 * @param beyond (u8) NEAR_ bits that are nearer than whoever sends it
 * @param f (NetFetch*)
 * @return (void)
 */
void near_limits(const View* v, u8 beyond, NetFetch* f) {
    f->outside   = beyond;
    f->near_from = v->id;
    if (!beyond || !came_securely(v))
        return;
    for (u8 bit = NEAR_NETWORK; bit <= NEAR_COMPUTER; bit++) {
        PermState s = beyond & bit ? page_permission(v->p, needed(bit)) : PERM_BLOCK;
        if (s == PERM_BLOCK)
            continue;
        f->near_mixed = true;
        if (s == PERM_ALLOW)
            f->outside &= (u8)~bit;
        else
            f->near_ask |= bit;
    }
}

/**
 * The same for a WebSocket of a page.
 * @param p (Page*)
 * @return (WsReach)
 */
WsReach page_reach(Page* p) {
    NetFetch f = {0};
    near_limits(p->v, p->v->beyond, &f);
    return (WsReach){f.outside, f.near_ask, f.near_mixed, f.near_from, !page_may_ask_storage(p)};
}

/**
 * Return where a service worker may not go.
 * @param b (Browser*)
 * @param a (const ServiceAsk*)
 * @return (u8) NEAR_ bits
 */
u8 browser_service_beyond(Browser* b, const ServiceAsk* a) {
    u8 beyond = near_beyond(near_of(b, a->url));
    for (u8 bit = NEAR_NETWORK; bit <= NEAR_COMPUTER; bit++)
        if (browser_service_permission(b, a->top, needed(bit)) == PERM_ALLOW)
            beyond &= (u8)~bit;
    return beyond;
}

/**
 * Net: a request has come to a place that needs the user's word.
 * @param ud (void*) Browser*
 * @param q (const NetNear*)
 * @return (void)
 */
void near_ask(void* ud, const NetNear* q) {
    Browser* b = ud;
    View* v    = NULL;
    for (size_t i = 0; i < b->pages.n && !v; i++)
        if (b->pages.p[i]->v && b->pages.p[i]->v->id == q->from)
            v = b->pages.p[i]->v;
    u32 ticket  = 0;
    PermState s = v && live(v) ? page_permission(v->p, needed(q->what)) : PERM_BLOCK;
    if (s != PERM_ASK) {
        net_near_answer(b->net, q->id, s == PERM_ALLOW ? q->what : 0);
        return;
    }
    for (size_t i = 0; i < b->nears.n; i++)
        if (b->nears.p[i].view == v->id && b->nears.p[i].what == q->what)
            ticket = b->nears.p[i].ticket;
    if (!ticket)
        ticket = page_request(v->p, PERM_BIT(needed(q->what)));
    if (ticket)
        vec_push(&b->nears, (NearWait){q->id, ticket, v->id, q->what});
    else
        net_near_answer(b->net, q->id, 0);
}

/**
 * The user answered a question: let go on what waited for it.
 * @param b (Browser*)
 * @param ticket (u32)
 * @param granted (u32) bits of Permission
 * @return (void)
 */
void near_answered(Browser* b, u32 ticket, u32 granted) {
    for (size_t i = b->nears.n; i-- > 0;) {
        NearWait w = b->nears.p[i];
        if (w.ticket != ticket)
            continue;
        vec_remove(&b->nears, i);
        net_near_answer(b->net, w.id, granted & PERM_BIT(needed(w.what)) ? w.what : 0);
    }
}

/**
 * A document goes: what waits for its answer, and would outlive it, is refused.
 * @param b (Browser*)
 * @param view (u32)
 * @return (void)
 */
void near_forgo(Browser* b, u32 view) {
    for (size_t i = b->nears.n; i-- > 0;) {
        NearWait w = b->nears.p[i];
        if (w.view != view)
            continue;
        vec_remove(&b->nears, i);
        net_near_answer(b->net, w.id, 0);
    }
}
