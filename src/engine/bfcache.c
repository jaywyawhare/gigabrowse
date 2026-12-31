#include "far.h"

#define MAX_PER_TAB 4
#define MAX_LATE 2
#define MAX_RESTING 8
#define MAX_REST_MS (10 * 60 * 1000.0)
#define MAX_HEAP ((size_t)512 << 20)

struct Rest {
    View* v;
    VEC(Page*) frames;
    u32 step, csp_sandbox, look_rev;
    f64 until;
    u64 mask;
    int w, hgt;
    f32 dpr, zoom;
    bool dark;
    Far* far;
};

/**
 * Remember that memory is short, and have the event loop turn; runs on a thread of the system.
 * @param ud (void*) the browser
 * @return (void)
 */
static void on_memory_short(void* ud) {
    Browser* b    = ud;
    b->memory_low = true;
    if (b->net)
        net_nudge(b->net);
}

/**
 * Tell whether the user stopped a document that did not respond: coming back loads it anew.
 * @param v (const View*)
 * @return (bool)
 */
static bool was_stopped(const View* v) {
    return layout_stopped(v->l) || (v->web && js_halted(web_context(v->web)));
}

/**
 * Tell whether a page and its frames are loaded, wait for nothing and hide nothing.
 * @param p (Page*)
 * @return (bool)
 */
static bool may_rest(Page* p) {
    View* v                = p->v;
    const DocumentHooks* h = &p->b->hooks;
    if (h->in_use && h->in_use(h->ud, p))
        return false;
    if (!live(v) || v->stage != ST_LOADED || v->completing || v->initial || v->internal ||
        v->is_error || v->no_store || v->secret || v->reqs || v->nav || v->ndecode ||
        v->refresh.on || view_engaged(v) || view_prints(v) || (v->web && !web_can_rest(v->web)) ||
        was_stopped(v))
        return false;
    for (size_t i = 0; i < p->frames.n; i++)
        if (p->frames.p[i]->away ? away_waits(p->frames.p[i])
                                 : p->frames.p[i]->nav || !may_rest(p->frames.p[i]))
            return false;
    return true;
}

/**
 * Tell whether the document of a tab, or in a renderer that of a frame which is there alone, may
 * rest once it is left.
 * @param p (Page*)
 * @return (bool)
 */
static bool tab_may_rest(Page* p) {
    if ((p->parent && !p->root) || p->opener || p->sandbox || js_heap_used(p->b->rt) > MAX_HEAP ||
        p->b->memory_low)
        return false;
    for (size_t i = 0; i < p->b->pages.n; i++)
        if (p->b->pages.p[i]->opener && root_of(p->b->pages.p[i]->opener) == p)
            return false;
    return may_rest(p);
}

/**
 * Tell whether the document of a tab may rest here once it is left.
 * @param p (Page*)
 * @return (bool)
 */
bool bfcache_may(Page* p) { return !p->b->leave && tab_may_rest(p); }

/**
 * Put a page's document and those of its frames to rest, or wake them.
 * @param p (Page*)
 * @param on (bool)
 * @return (void)
 */
static void set_resting(Page* p, bool on) {
    if (on)
        ui_rest(p->v);
    p->v->resting = on;
    if (p->v->web)
        web_rest(p->v->web, on);
    for (size_t i = 0; i < p->frames.n; i++)
        set_resting(p->frames.p[i], on);
}

/**
 * Take a resting document off the list of its tab.
 * @param p (Page*)
 * @param i (size_t) its place in the list
 * @return (Rest*)
 */
static Rest* detach(Page* p, size_t i) {
    Rest* r = p->resting.p[i];
    vec_remove(&p->resting, i);
    p->b->nresting--;
    return r;
}

/**
 * Take frames that rest out of their processes.
 * @param c (Page*) a frame
 * @return (void)
 */
static void leave_frames(Page* c) {
    for (size_t i = 0; i < c->frames.n; i++)
        leave_frames(c->frames.p[i]);
    if (c->far)
        far_leave(c->far);
}

/**
 * Tell whether the processes of frames that rest are all there still.
 * @param frames (Page* const*)
 * @param n (size_t)
 * @return (bool)
 */
static bool frames_sleep(Page* const* frames, size_t n) {
    for (size_t i = 0; i < n; i++)
        if ((frames[i]->far && !far_sleeps(frames[i]->far)) ||
            !frames_sleep(frames[i]->frames.p, frames[i]->frames.n))
            return false;
    return true;
}

/**
 * Drop a document that is off the list, with its frames.
 * @param r (Rest*)
 * @return (void)
 */
static void rest_free(Rest* r) {
    if (r->far)
        far_leave(r->far);
    while (r->frames.n) {
        Page* c = vec_pop(&r->frames);
        leave_frames(c);
        page_drop(c);
    }
    view_drop(r->v);
    vec_free(&r->frames);
    free(r);
}

/**
 * Drop all resting documents of a tab.
 * @param p (Page*)
 * @return (void)
 */
void bfcache_free(Page* p) {
    while (p->resting.n)
        rest_free(detach(p, p->resting.n - 1));
    vec_free(&p->resting);
}

/**
 * Tell whether an entry of the page's history shows a document.
 * @param p (const Page*)
 * @param doc (u32)
 * @return (bool)
 */
static bool in_history(const Page* p, u32 doc) {
    for (size_t i = 0; i < p->hist.n; i++)
        if (p->hist.p[i].doc == doc)
            return true;
    return false;
}

/**
 * Call fn for every frame of the resting documents that the history of a tab leads to.
 * @param p (Page*)
 * @param fn (void (*)(Page* frame, void* ud))
 * @param ud (void*)
 * @return (void)
 */
void bfcache_frames(Page* p, void (*fn)(Page* frame, void* ud), void* ud) {
    for (size_t i = 0; i < p->resting.n; i++) {
        const Rest* r = p->resting.p[i];
        for (size_t k = 0; k < r->frames.n && in_history(p, r->v->id); k++)
            fn(r->frames.p[k], ud);
    }
}

/**
 * Drop the resting document that was left first in the whole browser.
 * @param b (Browser*)
 * @return (void)
 */
static void drop_oldest(Browser* b) {
    Page* of = NULL;
    for (size_t i = 0; i < b->pages.n; i++) {
        Page* p = b->pages.p[i];
        if (p->resting.n && (!of || p->resting.p[0]->until < of->resting.p[0]->until))
            of = p;
    }
    if (of)
        rest_free(detach(of, 0));
}

/**
 * Drop all resting documents of all tabs, so that Back and Forward load anew.
 * @param b (Browser*)
 * @return (void)
 */
void browser_drop_resting(Browser* b) {
    engine_enter(b);
    while (b->nresting)
        drop_oldest(b);
    engine_leave(b);
}

/**
 * Drop what no history entry leads to, what rested too long or is too much, and everything when
 * memory is short.
 * @param p (Page*)
 * @param now (f64)
 * @return (void)
 */
void bfcache_trim(Page* p, f64 now) {
    if (p->b->memory_low) {
        browser_drop_resting(p->b);
        p->b->memory_low = false;
    }
    for (size_t i = p->resting.n; i-- > 0;)
        if (p->resting.p[i]->far &&
            (!far_sleeps(p->resting.p[i]->far) ||
             !frames_sleep(p->resting.p[i]->frames.p, p->resting.p[i]->frames.n)))
            rest_free(detach(p, i));
    if (page_blocks_load(p))
        return;
    for (size_t i = p->resting.n; i-- > 0;)
        if (p->resting.p[i]->until <= now || !in_history(p, p->resting.p[i]->v->id))
            rest_free(detach(p, i));
    while (p->resting.n > MAX_PER_TAB)
        rest_free(detach(p, 0));
    while (p->b->nresting > MAX_RESTING)
        drop_oldest(p->b);
}

/**
 * Return when bfcache_trim has something to do for a tab: the document that has rested longest is
 * due to go, or there are too many.
 * @param p (Page*)
 * @return (f64)
 */
f64 bfcache_wake(Page* p) {
    if (!p->resting.n || page_blocks_load(p))
        return INFINITY;
    const bool many = p->resting.n > MAX_PER_TAB || p->b->nresting > MAX_RESTING;
    return many ? 0 : p->resting.p[0]->until;
}

/**
 * Let the document of a tab rest instead of dropping it. The page has no document until the caller
 * gives it one.
 * @param p (Page*)
 * @param csp_sandbox (u32) that of the document: the page may have the next one's already
 * @return (void)
 */
void bfcache_put(Page* p, u32 csp_sandbox) {
    mem_watch(on_memory_short, p->b);
    View* v = p->v;
    paint_invalidate(v->l, NULL);
    set_resting(p, true);
    Rest* r = xcalloc(1, sizeof *r);
    *r      = (Rest){.v           = v,
                     .step        = page_entry(p)->step,
                     .csp_sandbox = csp_sandbox,
                     .look_rev    = p->look_rev,
                     .until       = now_ms() + MAX_REST_MS,
                     .mask        = p->mask,
                     .w           = p->w,
                     .hgt         = p->hgt,
                     .dpr         = p->dpr,
                     .zoom        = p->zoom,
                     .dark        = p->dark,
                     .far         = p->far};
    for (size_t i = 0; i < p->frames.n; i++)
        vec_push(&r->frames, p->frames.p[i]);
    p->frames.n = 0;
    vec_push(&p->resting, r);
    p->b->nresting++;
    p->far = NULL;
    if (p->resting.n > MAX_PER_TAB + MAX_LATE)
        rest_free(detach(p, 0));
    if (p->b->nresting > MAX_RESTING + MAX_LATE)
        drop_oldest(p->b);
}

/**
 * Take back what the documents of a page were told when it was left: it stays after all.
 * @param p (Page*)
 * @return (void)
 */
void bfcache_stay(Page* p) {
    p->v->hidden = p->v->may_rest = false;
    if (p->far)
        far_wake(p, false);
    for (size_t i = 0; i < p->frames.n; i++)
        bfcache_stay(p->frames.p[i]);
}

/**
 * Leave the document of a tab: tell it, then let it rest if it may, or drop it.
 * @param p (Page*)
 * @param rest (bool) whether there will be a way back to it
 * @return (bool) false when its scripts closed the tab
 */
bool bfcache_leave(Page* p, bool rest) {
    rest = rest && bfcache_may(p);
    view_unload_events(p->v, rest);
    swap_left(p->v);
    if (p->dead)
        return false;
    if (rest)
        for (Req* q = p->v->reqs; q; q = p->v->reqs)
            req_abort(q, false);
    p->v->may_rest = rest && bfcache_may(p) && (!p->far || far_rest(p));
    return true;
}

/**
 * Style a page and its frames anew: how the user wants to see it changed while they rested.
 * @param p (Page*)
 * @return (void)
 */
static void look_again(Page* p) {
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++) {
        view_env(vs.p[i]);
        page_sheets_changed(vs.p[i]->p, NULL);
    }
    vec_free(&vs);
}

/**
 * Make a document that rested the one the page shows; r is freed.
 * @param p (Page*)
 * @param r (Rest*)
 * @return (void)
 */
static void wake(Page* p, Rest* r) {
    p->v           = r->v;
    p->far         = r->far;
    p->csp_sandbox = r->csp_sandbox;
    p->mask        = r->mask;
    for (size_t i = 0; i < r->frames.n; i++)
        vec_push(&p->frames, r->frames.p[i]);
    set_resting(p, false);
    const MediaEnv* env = style_env(p->v->se);
    bool size           = p->w != r->w || p->hgt != r->hgt || p->zoom != r->zoom;
    if (size || p->dpr != r->dpr || p->dark != r->dark ||
        env->reduced_motion != p->b->less_motion || env->more_contrast != p->b->more_contrast)
        env_changed(p, size);
    if (!p->far && p->look_rev != r->look_rev)
        look_again(p);
    vec_free(&r->frames);
    free(r);
}

/**
 * Tell the frames of a page, then the page, that they are shown again.
 * @param p (Page*)
 * @return (void)
 */
static void tell_shown(Page* p) {
    for (size_t i = 0; i < p->frames.n; i++)
        tell_shown(p->frames.p[i]);
    View* v = p->v;
    if (!live(v))
        return;
    v->hidden = false;
    view_phase(v, DOC_BACK);
    if (!live(v) || !v->web)
        return;
    if (!root_of(p)->hidden)
        web_dispatch_simple(v->web, &v->doc->n, S("visibilitychange"),
                            (EventInit){.bubbles = true});
    if (live(v))
        view_transition_event(v, S("pageshow"), true);
}

/**
 * A document that rested is the one the page shows: tell everybody.
 * @param p (Page*)
 * @return (void)
 */
static void shown_again(Page* p) {
    p->v->revealed  = false;
    View* v         = p->v;
    v->title_dirty  = true;
    v->favicon_done = false;
    page_loading(p, true, 0.1f);
    page_url_changed(p);
    page_mark_dirty(p);
    tell_shown(p);
    page_loading(p, false, 1);
    ui_woken(p);
    if (live(v) && !p->far)
        favicon_load(v);
}

/**
 * Return the index of the history entry at a step, or -1.
 * @param p (const Page*)
 * @param step (u32)
 * @return (int)
 */
static int entry_at(const Page* p, u32 step) {
    for (size_t i = 0; i < p->hist.n; i++)
        if (p->hist.p[i].step == step)
            return (int)i;
    return -1;
}

/**
 * Tell whether a document or a frame of it missed something while it rested.
 * @param v (const View*)
 * @param frames (Page* const*)
 * @param n (size_t)
 * @return (bool)
 */
static bool missed(const View* v, Page* const* frames, size_t n) {
    if (v->web && web_missed(v->web))
        return true;
    for (size_t i = 0; i < n; i++)
        if (missed(frames[i]->v, frames[i]->frames.p, frames[i]->frames.n))
            return true;
    return false;
}

/**
 * Show a resting document again, at the history entry it was left at.
 * @param p (Page*)
 * @param doc (u32) which one
 * @param by_script (bool) a page asked for it, not the user
 * @return (bool) false when it does not rest here, or the page changed its mind on the way out
 */
bool bfcache_restore(Page* p, u32 doc, bool by_script) {
    size_t i = 0;
    while (i < p->resting.n && p->resting.p[i]->v->id != doc)
        i++;
    if (i == p->resting.n)
        return false;
    Rest* r = detach(p, i);
    if (missed(r->v, r->frames.p, r->frames.n) ||
        (r->far && !(far_rested(p, r->far) && far_frames_rested(r->frames.p, r->frames.n)))) {
        rest_free(r);
        return false;
    }
    history_save_scroll(p);
    formstate_save(p);
    const int to = entry_at(p, r->step);
    if (to >= 0)
        swap_out(p,
                 &(Swap){.type        = NAVIGATE_TRAVERSE,
                         .by_page     = true,
                         .same_origin = site_same(r->v->site, p->v->site),
                         .entry       = to,
                         .url         = r->v->url.href},
                 NULL, NULL);
    if (p->dead) {
        rest_free(r);
        return false;
    }
    const bool left = bfcache_leave(p, true);
    if (left && p->nav) {
        nav_drop(p->nav);
        p->nav = NULL;
    }
    if (!left || entry_at(p, r->step) < 0) {
        rest_free(r);
        if (left) {
            bfcache_stay(p);
            swap_stays(p);
        }
        return false;
    }
    if (!by_script)
        view_keep_site(p->v, true);
    page_leave_name(p, &r->v->url);
    if (p->v->may_rest)
        bfcache_put(p, p->csp_sandbox);
    else {
        far_drop(p);
        view_drop(p->v);
    }
    p->cur = entry_at(p, r->step);
    wake(p, r);
    swap_in(p);
    if (p->far)
        far_wake(p, true);
    shown_again(p);
    return !p->dead;
}

/**
 * Let a page rest if it may: its last events run first.
 * @param p (Page*)
 * @return (RestState)
 */
RestState bfcache_lie_down(Page* p) {
    if (!p->v->web)
        return REST_NOT;
    for (Req* q = p->v->reqs; q; q = p->v->reqs)
        req_abort(q, false);
    if (!tab_may_rest(p))
        return REST_NOT;
    view_unload_events(p->v, true);
    swap_left(p->v);
    if (p->dead)
        return REST_SPENT;
    for (Req* q = p->v->reqs; q; q = p->v->reqs)
        req_abort(q, false);
    if (!tab_may_rest(p))
        return REST_SPENT;
    web_storage_flush(p->v->web);
    paint_invalidate(p->v->l, NULL);
    set_resting(p, true);
    return REST_YES;
}

/**
 * Tell whether a page that rests can be shown again: nothing has happened that it should have
 * heard of.
 * @param p (Page*)
 * @return (bool)
 */
bool bfcache_rested(Page* p) { return p->v->resting && !missed(p->v, p->frames.p, p->frames.n); }

/**
 * Show a page that rested again, or one that was only told that it would.
 * @param p (Page*)
 * @return (void)
 */
void bfcache_rise(Page* p) {
    set_resting(p, false);
    look_again(p);
    shown_again(p);
}
