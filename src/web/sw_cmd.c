#include "sw_push.h"

/**
 * Return the registration that a command is about: the one it names, or that of who asks.
 * @param h (SwHost*)
 * @param c (const SwCmd*)
 * @return (SwReg*) or NULL
 */
static SwReg* reg_of(SwHost* h, const SwCmd* c) {
    const SwVersion* v = c->version ? sw_version(h, c->version) : NULL;
    return c->reg ? sw_reg(h, c->reg) : v ? v->reg : NULL;
}

/**
 * Answer with registrations.
 * @param c (const SwCmd*)
 * @param r (SwReg* const*)
 * @param n (size_t)
 * @return (void)
 */
static void give(const SwCmd* c, SwReg* const* r, size_t n) {
    SwTell* t = sw_tell(SWT_REPLY);
    for (size_t i = 0; i < n; i++) {
        SwNews x;
        sw_news_of(r[i], &x);
        vec_push(&t->regs, x);
    }
    sw_reply_to(c->reply, c->ticket, t);
}

/**
 * Describe a client.
 * @param w (Web*)
 * @param out (SwClientInfo*) to free with sw_client_info_free
 * @return (void)
 */
void sw_client_info(Web* w, SwClientInfo* out) {
    Page* p = w->page;
    *out    = (SwClientInfo){.id      = sw_own(str_c(web_sw(w)->id)),
                             .url     = sw_own(w->doc->url),
                             .type    = WE_ClientType_window,
                             .frame   = page_parent(p)   ? WE_FrameType_nested
                                        : page_opener(p) ? WE_FrameType_auxiliary
                                                         : WE_FrameType_top_level,
                             .visible = !page_hidden(p),
                             .focused = !page_hidden(p) && !page_parent(p)};
}

/**
 * Answer with a client, or nothing.
 * @param to (WebInbox*)
 * @param ticket (u32)
 * @param w (Web*) or NULL
 * @return (void)
 */
void sw_give_client(WebInbox* to, u32 ticket, Web* w) {
    SwTell* t = sw_tell(SWT_REPLY);
    if (w) {
        SwClientInfo i;
        sw_client_info(w, &i);
        vec_push(&t->clients, i);
    }
    sw_reply_to(to, ticket, t);
}

/**
 * Tell whether a realm has the storage key of a registration.
 * @param r (const SwReg*)
 * @param w (Web*)
 * @return (bool)
 */
bool sw_same_key(const SwReg* r, Web* w) {
    Buf k = {0};
    web_storage_key(w, &k);
    bool same = str_eq(buf_str(&k), r->key);
    buf_free(&k);
    return same;
}

/**
 * clients.matchAll(): those the user sees first.
 * @param h (SwHost*)
 * @param c (const SwCmd*)
 * @param r (const SwReg*)
 * @return (void)
 */
static void clients(SwHost* h, const SwCmd* c, const SwReg* r) {
    SwTell* t       = sw_tell(SWT_REPLY);
    const WebRT* rt = web_rt(h->rt);
    bool active     = r->at[SW_ACTIVE] && r->at[SW_ACTIVE]->id == c->version;
    bool windows    = c->type == WE_ClientType_window || c->type == WE_ClientType_all;
    for (int seen = 1; seen >= 0 && windows; seen--)
        for (size_t i = 0; i < rt->webs.n; i++) {
            Web* w = rt->webs.p[i];
            if (!sw_is_client(h, w) || !sw_same_key(r, w) || page_hidden(w->page) == seen ||
                !(c->flag || (w->sw && w->sw->ctl == r->id && active)))
                continue;
            SwClientInfo x;
            sw_client_info(w, &x);
            vec_push(&t->clients, x);
        }
    sw_reply_to(c->reply, c->ticket, t);
}

/**
 * Deliver a message to a version, in whatever state it is.
 * @param h (SwHost*)
 * @param c (SwCmd*) loses its message
 * @return (void)
 */
static void post_worker(SwHost* h, SwCmd* c) {
    SwVersion* v = sw_version(h, c->version);
    if (!v || v->state == WE_ServiceWorkerState_redundant)
        return;
    SwEvent* e            = sw_event_new(v, SWE_MESSAGE);
    Web* from             = sw_client_of(h, c->client);
    const SwVersion* self = c->reg ? sw_version(h, c->reg) : NULL;
    if (from)
        sw_client_info(from, &e->client);
    else if (self)
        e->from = (SwSeen){self->id, self->state, sw_own(self->url)};
    e->msg = c->msg;
    c->msg = NULL;
    sw_send(v, e);
}

/**
 * Deliver a message of a service worker to a page.
 * @param h (SwHost*)
 * @param c (SwCmd*) loses its message
 * @return (void)
 */
static void post_client(SwHost* h, SwCmd* c) {
    const SwVersion* v = sw_version(h, c->version);
    Web* w             = sw_client_of(h, c->a);
    if (!v || !w || !sw_same_key(v->reg, w))
        return;
    SwTell* t = sw_tell(SWT_MESSAGE);
    t->msg    = c->msg;
    c->msg    = NULL;
    t->from   = (SwSeen){v->id, v->state, sw_own(v->url)};
    t->origin = sw_own(v->reg->origin);
    web_inbox_post(web_inbox(w), 0, sw_told, sw_tell_free, t);
}

/**
 * clients.claim() and skipWaiting().
 * @param c (const SwCmd*)
 * @param r (SwReg*) or NULL
 * @param v (SwVersion*) that asks, or NULL
 * @return (void)
 */
static void take_over(const SwCmd* c, SwReg* r, SwVersion* v) {
    if (c->kind == SWC_CLAIM) {
        bool active = r && v && r->at[SW_ACTIVE] == v;
        if (active)
            sw_claim(r);
        sw_reply(c, active ? NULL : "InvalidStateError",
                 active ? NULL : "Only the active worker can claim clients.");
        return;
    }
    if (v)
        v->skip = true;
    if (r && v && r->at[SW_WAITING] == v)
        sw_try(r);
    sw_reply(c, NULL, NULL);
}

/**
 * Navigation preload: change it, or tell what it is.
 * @param c (const SwCmd*)
 * @param r (SwReg*)
 * @return (void)
 */
static void preload(const SwCmd* c, SwReg* r) {
    if (c->kind == SWC_PRELOAD_STATE) {
        SwTell* t = sw_tell(SWT_REPLY);
        t->flag   = r->preload;
        t->text   = sw_own(r->preload_value.p ? r->preload_value : S("true"));
        sw_reply_to(c->reply, c->ticket, t);
        return;
    }
    if (!r->at[SW_ACTIVE]) {
        sw_reply(c, "InvalidStateError", "The registration does not have an active worker.");
        return;
    }
    if (c->has) {
        free((char*)r->preload_value.p);
        r->preload_value = sw_own(c->a);
    } else
        r->preload = c->flag;
    sw_save(r);
    sw_reply(c, NULL, NULL);
}

/**
 * addRoutes() keeps its rules with the version that asks; the rest is about syncs.
 * @param c (const SwCmd*)
 * @param r (SwReg*)
 * @param v (SwVersion*) or NULL
 * @return (void)
 */
static void newer(const SwCmd* c, SwReg* r, SwVersion* v) {
    if (c->kind != SWC_ROUTES) {
        sw_sync_cmd(r, c);
        return;
    }
    bool kept = v && sw_routes_add(v, c->a);
    sw_reply(c, kept ? NULL : "TypeError", kept ? NULL : "The routes cannot be added.");
}

/**
 * Find registrations for a page: the one for an address, all of its origin, or the one that it can
 * wait for.
 * @param h (SwHost*)
 * @param c (const SwCmd*)
 * @return (void)
 */
static void look_up(SwHost* h, const SwCmd* c) {
    if (c->kind == SWC_GET_ALL) {
        VEC(SwReg*) all = {0};
        for (size_t i = 0; i < h->regs.n; i++) {
            const SwReg* r = h->regs.p[i];
            if (!r->gone && str_eq(r->key, c->key) &&
                (r->at[SW_INSTALLING] || r->at[SW_WAITING] || r->at[SW_ACTIVE]))
                vec_push(&all, h->regs.p[i]);
        }
        give(c, all.p, all.n);
        vec_free(&all);
        return;
    }
    SwReg* r = sw_match(h, c->key, c->a);
    if (c->kind == SWC_READY && !(r && r->at[SW_ACTIVE]))
        return;
    give(c, &r, r && (r->at[SW_INSTALLING] || r->at[SW_WAITING] || r->at[SW_ACTIVE]) ? 1 : 0);
}

/**
 * Refuse a job when the site has too many that wait.
 * @param h (const SwHost*)
 * @param c (const SwCmd*)
 * @param r (const SwReg*) that it is about, or NULL
 * @return (bool)
 */
static bool crowded(const SwHost* h, const SwCmd* c, const SwReg* r) {
    if ((c->kind != SWC_REGISTER && c->kind != SWC_UPDATE && c->kind != SWC_UNREGISTER) ||
        sw_job_fits(h, r ? r->key : c->key))
        return false;
    sw_reply(c, "TypeError", "The site has asked for too much at once.");
    return true;
}

/**
 * Do what somebody asks.
 * @param h (SwHost*)
 * @param c (SwCmd*)
 * @return (void)
 */
static void command(SwHost* h, SwCmd* c) {
    SwReg* r     = reg_of(h, c);
    SwVersion* v = c->version ? sw_version(h, c->version) : NULL;
    if (crowded(h, c, r))
        return;
    switch (c->kind) {
    case SWC_REGISTER:
        sw_job_add(h, c, NULL);
        break;
    case SWC_GET:
    case SWC_GET_ALL:
    case SWC_READY:
        look_up(h, c);
        break;
    case SWC_POST_WORKER:
        post_worker(h, c);
        break;
    case SWC_POST_CLIENT:
        post_client(h, c);
        break;
    case SWC_SKIP:
    case SWC_CLAIM:
        take_over(c, r, v);
        break;
    case SWC_CLIENT: {
        Web* w = sw_client_of(h, c->a);
        sw_give_client(c->reply, c->ticket, w && r && sw_same_key(r, w) ? w : NULL);
        break;
    }
    case SWC_CLIENTS:
        if (r)
            clients(h, c, r);
        break;
    case SWC_UNREGISTER:
        if (r)
            sw_job_add(h, c, r);
        else
            sw_reply_to(c->reply, c->ticket, sw_tell(SWT_REPLY));
        break;
    default:
        if (!r)
            sw_reply(c, "InvalidStateError", "The registration is gone.");
        else if (c->kind == SWC_UPDATE)
            sw_job_add(h, c, r);
        else if (c->kind == SWC_PRELOAD || c->kind == SWC_PRELOAD_STATE)
            preload(c, r);
        else if (c->kind >= SWC_ROUTES)
            newer(c, r, v);
        else if (c->kind >= SWC_PUSH)
            sw_push_cmd(h, c, r);
        else
            sw_window_cmd(h, c, r);
        break;
    }
}

/**
 * Inbox message: a command from another thread.
 * @param w (Web*) NULL
 * @param p (void*) SwCmd*
 * @return (void)
 */
void sw_cmd_run(Web* w, void* p) {
    SwCmd* c  = p;
    SwHost* h = sw_host_in(c->host);
    if (h && !h->ending)
        command(h, c);
    sw_cmd_free(c);
}

/**
 * Do what a page asks.
 * @param h (SwHost*)
 * @param c (SwCmd*) taken over
 * @return (void)
 */
void sw_command(SwHost* h, SwCmd* c) {
    command(h, c);
    sw_cmd_free(c);
}
