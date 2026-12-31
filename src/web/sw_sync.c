#include "sw.h"
#include "event.h"
#include <stdlib.h>

enum { SYNCS_MAX = 32, TAG_MAX = 10240, TRIES_MAX = 3 };

#define RETRY_MS 30000.0

typedef struct Manager {
    WebObj o;
    u64 reg;
} Manager;

WEB_CLASS(SyncManager, .trace = NULL);

WEB_GET(ServiceWorkerRegistration, sync) {
    Manager* m = web_obj_new(w->w, WI_SyncManager, sizeof *m);
    m->reg     = sw_reg_id(w->this_val);
    return SELF(m);
}

/**
 * Ask the host about the syncs of a registration.
 * @param w (WCall*) on a SyncManager
 * @param kind (SwCmdKind)
 * @param tag (Str)
 * @return (JSValue) a promise
 */
static JSValue ask(WCall* w, SwCmdKind kind, Str tag) {
    SwCmd* c = sw_cmd(kind);
    c->reg   = ((Manager*)w->self)->reg;
    c->a     = sw_own(tag);
    return sw_ask(w->w, c);
}

WEB_OP(SyncManager, register) { return ask(w, SWC_SYNC, w->a[0].s); }

WEB_OP(SyncManager, getTags) { return ask(w, SWC_SYNC_TAGS, S("")); }

WEB_CTOR(SyncEvent) { return web_event_constructor(w); }

/**
 * Make the event for a sync.
 * @param w (Web*)
 * @param e (SwEvent*) action: the tag, has: no other try follows
 * @return (WebEvent*)
 */
WebEvent* sw_sync_event(Web* w, SwEvent* e) {
    WebEvent* v = web_event_new(w, WI_SyncEvent, S("sync"), (EventInit){0});
    web_event_set(v, "tag", web_str(w, e->action));
    web_event_set(v, "lastChance", js_bool(e->has));
    return v;
}

/**
 * Note that a site wants to be woken, once, with a tag.
 * @param r (SwReg*)
 * @param c (const SwCmd*)
 * @return (void)
 */
static void add(SwReg* r, const SwCmd* c) {
    if (!r->at[SW_ACTIVE] || r->gone) {
        sw_reply(c, "InvalidStateError", "Registration failed - no active Service Worker");
        return;
    }
    if (!sw_has_page(r, false)) {
        sw_reply(c, "InvalidAccessError", "No page of the site is open.");
        return;
    }
    size_t i = 0;
    while (i < r->syncs.n && !str_eq(r->syncs.p[i].tag, c->a))
        i++;
    if (i < r->syncs.n) {
        SwSync* s = &r->syncs.p[i];
        s->again  = s->event != 0;
        s->tries  = 0;
        s->due    = 0;
    } else if (r->syncs.n >= SYNCS_MAX || c->a.n > TAG_MAX) {
        sw_reply(c, "QuotaExceededError", "The site has asked for too many syncs.");
        return;
    } else
        vec_push(&r->syncs, (SwSync){.tag = sw_own(c->a)});
    sw_reply(c, NULL, NULL);
}

/**
 * Do what somebody asks about syncs.
 * @param r (SwReg*)
 * @param c (const SwCmd*)
 * @return (void)
 */
void sw_sync_cmd(SwReg* r, const SwCmd* c) {
    if (c->kind == SWC_SYNC) {
        add(r, c);
        return;
    }
    SwTell* t = sw_tell(SWT_REPLY);
    for (size_t i = 0; i < r->syncs.n; i++)
        vec_push(&t->tags, sw_own(r->syncs.p[i].tag));
    sw_reply_to(c->reply, c->ticket, t);
}

/**
 * Forget a sync.
 * @param r (SwReg*)
 * @param i (size_t)
 * @return (void)
 */
static void drop(SwReg* r, size_t i) {
    free((char*)r->syncs.p[i].tag.p);
    vec_remove(&r->syncs, i);
}

/**
 * A try has failed: wait longer each time, and give up after the last one.
 * @param r (SwReg*)
 * @param i (size_t)
 * @return (void)
 */
static void failed(SwReg* r, size_t i) {
    SwSync* s = &r->syncs.p[i];
    if (++s->tries >= TRIES_MAX && !s->again) {
        drop(r, i);
        return;
    }
    s->due   = now_ms() + RETRY_MS * (s->tries > 1 ? 10 : 1);
    s->tries = s->again ? 0 : s->tries;
    s->again = false;
    s->event = 0;
}

/**
 * A sync event is over.
 * @param p (const SwPending*)
 * @param ok (bool)
 * @return (void)
 */
void sw_sync_over(const SwPending* p, bool ok) {
    SwReg* r = p->v->reg;
    for (size_t i = 0; i < r->syncs.n; i++) {
        SwSync* s = &r->syncs.p[i];
        if (s->event != p->id)
            continue;
        if (!ok)
            failed(r, i);
        else if (s->again)
            *s = (SwSync){.tag = s->tag};
        else
            drop(r, i);
        return;
    }
}

/**
 * Tell whether a registration's syncs may run: active, with a page open and online.
 * @param r (const SwReg*)
 * @return (bool)
 */
static bool ready(const SwReg* r) {
    const SwVersion* v = r->at[SW_ACTIVE];
    return r->syncs.n && !r->gone && v && v->state == WE_ServiceWorkerState_activated &&
           sw_has_page(r, true);
}

/**
 * Send the sync events whose time has come. A page that comes back online need not wait.
 * @param h (SwHost*)
 * @param now (f64)
 * @return (void)
 */
void sw_sync_turn(SwHost* h, f64 now) {
    for (size_t k = 0; k < h->regs.n; k++) {
        SwReg* r = h->regs.p[k];
        if (r->syncs.n && !sw_has_page(r, true))
            for (size_t i = 0; i < r->syncs.n; i++)
                r->syncs.p[i].due = 0;
        if (!ready(r))
            continue;
        for (size_t i = r->syncs.n; i-- > 0;) {
            SwSync* s = &r->syncs.p[i];
            if (s->event || now < s->due)
                continue;
            SwEvent* e = sw_event_new(r->at[SW_ACTIVE], SWE_SYNC);
            e->action  = sw_own(s->tag);
            e->has     = s->tries + 1 >= TRIES_MAX;
            s->event   = e->id;
            if (!sw_send(r->at[SW_ACTIVE], e))
                failed(r, i);
        }
    }
}

/**
 * Return when sw_sync_turn has something to do, or INFINITY.
 * @param h (const SwHost*)
 * @return (f64)
 */
f64 sw_sync_wake(const SwHost* h) {
    f64 t = INFINITY;
    for (size_t k = 0; k < h->regs.n; k++) {
        const SwReg* r = h->regs.p[k];
        if (!ready(r))
            continue;
        for (size_t i = 0; i < r->syncs.n; i++)
            if (!r->syncs.p[i].event)
                t = MIN(t, r->syncs.p[i].due);
    }
    return t;
}

/**
 * Forget the syncs of a registration that goes away.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_sync_free(SwReg* r) {
    while (r->syncs.n)
        drop(r, r->syncs.n - 1);
    vec_free(&r->syncs);
}
