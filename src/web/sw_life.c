#include "sw_push.h"
#include <stdlib.h>

/**
 * Tell whether a realm is a page that service workers know as a client.
 * @param h (const SwHost*)
 * @param w (Web*)
 * @return (bool)
 */
bool sw_is_client(const SwHost* h, Web* w) {
    return w->page && w->doc && !w->dead && !w->resting && !w->home && w->secure &&
           page_browser(w->page) == h->b && !page_sandboxed_origin(w->page) &&
           str_starts(page_origin(w->page), S("http"));
}

typedef struct Clients {
    const SwHost* h;
    size_t at;
    Str key;
} Clients;

/**
 * Return the next page with the storage key c->key, NULL after the last.
 * @param c (Clients*)
 * @return (Web*)
 */
static Web* next_client(Clients* c) {
    const WebRT* rt = web_rt(c->h->rt);
    while (c->at < rt->webs.n) {
        Web* w = rt->webs.p[c->at++];
        if (!sw_is_client(c->h, w))
            continue;
        Buf k = {0};
        web_storage_key(w, &k);
        bool same = str_eq(buf_str(&k), c->key);
        buf_free(&k);
        if (same)
            return w;
    }
    return NULL;
}

/**
 * Tell whether a page is controlled by a registration.
 * @param r (const SwReg*)
 * @return (bool)
 */
bool sw_in_use(const SwReg* r) {
    Clients c = {r->h, 0, r->key};
    for (Web* w; (w = next_client(&c));)
        if (w->sw && w->sw->ctl == r->id)
            return true;
    return false;
}

/**
 * Tell whether a page with the storage key of a registration is open.
 * @param r (const SwReg*)
 * @param online (bool) and one that does not believe it is offline
 * @return (bool)
 */
bool sw_has_page(const SwReg* r, bool online) {
    Clients c = {r->h, 0, r->key};
    for (Web* w; (w = next_client(&c));)
        if (!online || !page_acts(w->page)->offline)
            return true;
    return false;
}

/**
 * Find a client by its id.
 * @param h (SwHost*)
 * @param id (Str)
 * @return (Web*) or NULL
 */
Web* sw_client_of(SwHost* h, Str id) {
    const WebRT* rt = web_rt(h->rt);
    for (size_t i = 0; id.n && i < rt->webs.n; i++)
        if (rt->webs.p[i]->sw && str_eq(str_c(rt->webs.p[i]->sw->id), id) &&
            sw_is_client(h, rt->webs.p[i]))
            return rt->webs.p[i];
    return NULL;
}

/**
 * Copy what others may know of a version; NULL gives none.
 * @param v (const SwVersion*)
 * @return (SwSeen)
 */
static SwSeen seen(const SwVersion* v) {
    return v ? (SwSeen){v->id, v->state, sw_own(v->url)} : (SwSeen){0};
}

/**
 * Copy what others may know of a registration.
 * @param r (const SwReg*)
 * @param out (SwNews*) to free with sw_news_free
 * @return (void)
 */
void sw_news_of(const SwReg* r, SwNews* out) {
    *out = (SwNews){.reg = r->id, .seq = r->seq, .scope = sw_own(r->scope), .via = r->via};
    for (int i = 0; i < SW_GONE; i++)
        out->at[i] = seen(r->at[i]);
}

/**
 * Tell pages and the registration's own versions that something has changed.
 * @param r (SwReg*)
 * @param gone (SwVersion*) that is redundant now, or NULL
 * @param found (bool) a new version was found
 * @return (void)
 */
void sw_tell_news(SwReg* r, SwVersion* gone, bool found) {
    VEC(WebInbox*) to = {0};
    Clients c         = {r->h, 0, r->key};
    r->seq++;
    for (Web* w; (w = next_client(&c));)
        if (w->sw)
            vec_push(&to, web_inbox(w));
    for (int i = 0; i < SW_GONE; i++)
        if (r->at[i] && r->at[i]->th)
            vec_push(&to, sw_thread_inbox(r->at[i]->th));
    if (gone && gone->th)
        vec_push(&to, sw_thread_inbox(gone->th));
    for (size_t i = 0; i < to.n; i++) {
        SwTell* t = sw_tell(SWT_NEWS);
        SwNews n;
        sw_news_of(r, &n);
        n.at[SW_GONE] = seen(gone);
        n.found       = found;
        vec_push(&t->regs, n);
        web_inbox_post(to.p[i], 0, sw_told, sw_tell_free, t);
    }
    vec_free(&to);
}

/**
 * Answer a command.
 * @param to (WebInbox*) or NULL: nobody waits
 * @param ticket (u32)
 * @param t (SwTell*) taken over
 * @return (void)
 */
void sw_reply_to(WebInbox* to, u32 ticket, SwTell* t) {
    t->ticket = ticket;
    if (to && ticket)
        web_inbox_post(to, 0, sw_told, sw_tell_free, t);
    else
        sw_tell_free(t);
}

/**
 * Answer a command with an error or with nothing.
 * @param c (const SwCmd*)
 * @param error (const char*) static name, or NULL
 * @param text (const char*)
 * @return (void)
 */
void sw_reply(const SwCmd* c, const char* error, const char* text) {
    SwTell* t = sw_tell(SWT_REPLY);
    t->error  = error;
    t->text   = sw_own(str_c(text ? text : ""));
    sw_reply_to(c->reply, c->ticket, t);
}

/**
 * Set the registration that controls a page and let the page know.
 * @param w (Web*)
 * @param reg (u64) or 0
 * @return (void)
 */
void sw_control(Web* w, u64 reg) {
    web_sw(w)->ctl = reg;
    web_inbox_post(web_inbox(w), 0, sw_told, sw_tell_free, sw_tell(SWT_CONTROL));
}

/**
 * Make a registration without versions.
 * @param h (SwHost*)
 * @param key (Str)
 * @param scope (Str)
 * @return (SwReg*)
 */
SwReg* sw_reg_new(SwHost* h, Str key, Str scope) {
    SwReg* r     = xcalloc(1, sizeof *r);
    r->h         = h;
    r->id        = ++h->ids;
    r->key       = sw_own(key);
    r->scope     = sw_own(scope);
    ptrdiff_t up = str_find_ch(key, '^');
    r->origin    = sw_own(up < 0 ? key : str_sub(key, 0, (size_t)up));
    r->top       = sw_own(r->origin);
    vec_push(&h->regs, r);
    return r;
}

/**
 * A version is of no use any more: it ends when it is done with its events.
 * @param v (SwVersion*) a reference, already taken out of its place
 * @return (void)
 */
void sw_retire(SwVersion* v) {
    SwHost* h = v->reg->h;
    v->state  = WE_ServiceWorkerState_redundant;
    sw_tell_news(v->reg, v, false);
    bool at_work = false;
    for (size_t i = 0; i < h->pending.n; i++)
        at_work |= h->pending.p[i].v == v;
    if (!at_work) {
        sw_thread_stop(v->th);
        v->th = NULL;
    }
    sw_version_unref(v);
}

/**
 * Take a registration away at once.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_reg_drop(SwReg* r) {
    SwHost* h = r->h;
    for (size_t i = 0; i < h->regs.n; i++)
        if (h->regs.p[i] == r) {
            vec_remove(&h->regs, i);
            break;
        }
    sw_jobs_lost(h, r);
    sw_answers_lost(h, r);
    sw_notes_gone(h, r);
    sw_push_end(r);
    sw_sync_free(r);
    for (int i = 0; i < SW_GONE; i++) {
        SwVersion* v = r->at[i];
        r->at[i]     = NULL;
        if (v && !h->ending)
            sw_retire(v);
        else
            sw_version_unref(v);
    }
    for (size_t i = h->pending.n; i-- > 0;)
        if (i < h->pending.n && h->pending.p[i].v->reg == r) {
            SwPending p = h->pending.p[i];
            vec_remove(&h->pending, i);
            sw_version_unref(p.v);
            i = h->pending.n;
        }
    Str* all[] = {&r->key, &r->scope, &r->origin, &r->top, &r->preload_value};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        free((char*)all[i]->p);
    free(r);
}

/**
 * Unregister: pages find it no more, and those that it controls keep it until they go.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_unregister(SwReg* r) {
    sw_unsave(r);
    r->gone = true;
    sw_push_end(r);
    if (!sw_in_use(r) || r->h->ending)
        sw_reg_drop(r);
}

/**
 * The version that was being installed is installed.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_installed(SwReg* r) {
    SwVersion* old           = r->at[SW_WAITING];
    r->at[SW_WAITING]        = r->at[SW_INSTALLING];
    r->at[SW_INSTALLING]     = NULL;
    r->at[SW_WAITING]->state = WE_ServiceWorkerState_installed;
    sw_scripts_seal(r->at[SW_WAITING]->scripts);
    if (old)
        sw_retire(old);
    sw_tell_news(r, NULL, false);
    sw_save(r);
    sw_try(r);
}

/**
 * Answer the pages that wait for navigator.serviceWorker.ready.
 * @param r (SwReg*) with an active version
 * @return (void)
 */
static void tell_ready(SwReg* r) {
    Clients c = {r->h, 0, r->key};
    for (Web* w; (w = next_client(&c));)
        for (size_t i = 0; w->sw && i < w->sw->waits.n; i++) {
            const SwWait* t = &w->sw->waits.p[i];
            if (t->kind != SWC_READY || sw_match(r->h, r->key, w->doc->url) != r)
                continue;
            SwTell* say = sw_tell(SWT_REPLY);
            SwNews n;
            sw_news_of(r, &n);
            vec_push(&say->regs, n);
            sw_reply_to(web_inbox(w), t->ticket, say);
        }
}

/**
 * Let the waiting version take over, unless pages still use the one before it.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_try(SwReg* r) {
    SwVersion *v = r->at[SW_WAITING], *old = r->at[SW_ACTIVE];
    if (!v || r->gone || (old && old->state == WE_ServiceWorkerState_activating))
        return;
    if (old && ((!v->skip && sw_in_use(r)) || sw_busy(r->h, old)))
        return;
    r->at[SW_ACTIVE]  = v;
    r->at[SW_WAITING] = NULL;
    v->state          = WE_ServiceWorkerState_activating;
    if (old)
        sw_retire(old);
    sw_tell_news(r, NULL, false);
    Clients c = {r->h, 0, r->key};
    for (Web* w; (w = next_client(&c));)
        if (w->sw && w->sw->ctl == r->id)
            sw_control(w, r->id);
    tell_ready(r);
    if (!sw_send(v, sw_event_new(v, SWE_ACTIVATE)))
        sw_activated(r, v);
}

/**
 * The activate event of a version is over, however it went.
 * @param r (SwReg*)
 * @param v (SwVersion*)
 * @return (void)
 */
void sw_activated(SwReg* r, SwVersion* v) {
    if (v->state != WE_ServiceWorkerState_activating)
        return;
    v->state = WE_ServiceWorkerState_activated;
    sw_tell_news(r, NULL, false);
    sw_save(r);
    sw_answers_go(r->h, v);
}

/**
 * Let a registration control the open pages in its scope.
 * @param r (SwReg*) with an active version
 * @return (void)
 */
void sw_claim(SwReg* r) {
    Clients c = {r->h, 0, r->key};
    for (Web* w; (w = next_client(&c));)
        if (sw_match(r->h, r->key, w->doc->url) == r && web_sw(w)->ctl != r->id)
            sw_control(w, r->id);
}
