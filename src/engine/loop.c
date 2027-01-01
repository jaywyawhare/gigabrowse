#include "far.h"
#include "os.h"

#define SETTLE_NEAR 100.0
#define SETTLE_MAX 500.0
#define STILL_MS 1000.0
#define STILL_FRAME_MS 250.0
#define HIDDEN_FRAME_MS 500.0
#define FAST_MS 12.0
#define COST_SLOW 0.6
#define COST_FAST 0.35
#define COST_WEIGHT 0.15
#define BEAT_SLACK 0.3
#define TIDY_MS 1000.0
#define TIDY_BYTES ((size_t)8 << 20)
#define LEFT_MS 3000.0
#define LEFT_BYTES ((size_t)64 << 20)

/**
 * Run one turn of the event loop for a tab and its frames; true when anything was done.
 * @param top (Page*)
 * @return (bool)
 */
static bool turn(Page* top) {
    Browser* b = top->b;
    engine_task(b);
    prof_enter(PROF_NET);
    bool did = net_poll(b->net);
    prof_leave();
    did |= web_sw_turn(b);
    if (b->sw_asks.n || b->sw_stays.n)
        far_sw_turn(b);
    if (b->img_jobs.n)
        did |= img_jobs_finish(b);
    if (top->dead)
        return true;
    if (top->go_set) {
        history_run(top);
        did = true;
    }
    if (top->dead)
        return true;
    did |= navs_run(top);
    if (top->dead)
        return true;
    ViewList vs = {0};
    views_of(top, &vs);
    f64 now = now_ms();
#define EACH(...)                                                                                  \
    for (size_t i = 0; i < vs.n && !top->dead; i++) {                                              \
        View* v = vs.p[i];                                                                         \
        if (live(v)) {                                                                             \
            __VA_ARGS__                                                                            \
        }                                                                                          \
    }
    EACH(if (v->p->cut) page_cut_short(v->p);)
    EACH(did |= preloads_run(v);)
    EACH(did |= view_parse(v);)
    EACH(images_flush(v); objects_flush(v); sheets_flush(v);)
    EACH(did |= view_tasks(v);)
    EACH(did |= view_progress(v);)
    EACH(if (v->web && web_next_timer(v->web) <= now) {
        engine_task(b);
        prof_enter(PROF_SCRIPT);
        did |= web_run_timers(v->web, now);
        prof_leave();
    })
    EACH(v->next_anim = page_rests(top) ? INFINITY : images_frame(v, now);)
    EACH(if (v->web && did) {
        prof_enter(PROF_SCRIPT);
        web_microtasks(v->web);
        prof_leave();
    })
#undef EACH
    vec_free(&vs);
    if (!top->dead)
        did |= ui_tick(top, now);
    return did;
}

/**
 * Tell whether any document of a tab needs a new frame.
 * @param top (Page*)
 * @return (bool)
 */
static bool wants_frame(Page* top) {
    if (page_rests(top))
        return false;
    ViewList vs = {0};
    views_of(top, &vs);
    bool w = false;
    for (size_t i = 0; i < vs.n && !w; i++)
        w = view_wants_frame(vs.p[i]);
    vec_free(&vs);
    return w;
}

/**
 * Loaded, nothing on the network, no work queued. Timers are looked at by the caller.
 * @param top (Page*)
 * @return (bool)
 */
static bool quiet(Page* top) {
    if (top->go_set)
        return false;
    ViewList vs = {0};
    views_of(top, &vs);
    bool ok = true;
    for (size_t i = 0; i < vs.n && ok; i++) {
        View* v = vs.p[i];
        ok      = !v->p->nav && v->stage == ST_LOADED && !v->tasks.n && !v->reqs && !v->ndecode &&
             !view_dirty(v) && !v->async.n && !v->inorder.n && !v->resized && !v->doc_scrolled &&
             !v->scrolled.n && !v->scroll_ended.n && !v->smooth.on &&
             !(v->web && web_observers_waiting(v->web)) && !v->pictures;
    }
    vec_free(&vs);
    return ok;
}

/**
 * Return the time of the next timer, refresh or delayed task of a tab, or INFINITY.
 * @param top (Page*)
 * @return (f64)
 */
static f64 next_timer(Page* top) {
    ViewList vs = {0};
    views_of(top, &vs);
    f64 t = INFINITY;
    for (size_t i = 0; i < vs.n; i++) {
        View* v = vs.p[i];
        if (v->web)
            t = MIN(t, web_next_timer(v->web));
        if (v->refresh.on && v->stage == ST_LOADED)
            t = MIN(t, v->refresh.at);
        for (size_t k = 0; k < v->tasks.n; k++)
            t = MIN(t, v->tasks.p[k].due);
    }
    vec_free(&vs);
    return t;
}

/**
 * Return the now_ms time at which a tab next has work without network, or INFINITY.
 * @param p (Page*)
 * @return (f64)
 */
f64 page_next_wake(Page* p) {
    if (!p || p->dead || is_inner(p))
        return INFINITY;
    f64 now = now_ms(), t = next_timer(p);
    if (wants_frame(p))
        t = MIN(t, MAX(now, p->next_frame));
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++) {
        View* v    = vs.p[i];
        t          = MIN(t, v->next_anim);
        bool parse = v->stage == ST_PARSING && !v->blocking &&
                     (v->restart || (v->kind != DOC_XML && v->at < v->in.n) || v->eof);
        t = MIN(t, MAX(now, nav_due(v->p->nav)));
        if (parse || v->title_dirty || p->go_set)
            t = now;
        if (scripts_due(v) || v->preload_due)
            t = now;
        if (v->stage == ST_CONTENT && !v->nblock)
            t = MIN(t, now + 1);
    }
    vec_free(&vs);
    t = MIN(MIN(t, bfcache_wake(p)), web_sw_wake(p->b));
    t = MIN(t, MIN(parts_wake(p), MIN(paint_kept_wake(), surface_spares_wake())));
    if (p->b->sw_asks.n)
        t = MIN(t, now + 50);
    if (p->b->tidy_at)
        t = MIN(t, p->b->tidy_at);
    if (p->far)
        t = MIN(t, far_next_wake(p));
    return MIN(t, ui_wake(p));
}

/**
 * Collect garbage once nothing has run for a while: a page at rest does not allocate, so what its
 * start left behind would stay for as long as it is open.
 * @param b (Browser*)
 * @param now (f64)
 * @param worked (bool) something ran just now
 * @return (void)
 */
static void tidy(Browser* b, f64 now, bool worked) {
    if (b->left && !b->tidy_by && js_heap_used(b->rt) >= LEFT_BYTES) {
        b->tidy_by = now + LEFT_MS;
        worked     = true;
    }
    b->left = false;
    if (worked && b->tidy_by)
        b->tidy_at = MIN(now + TIDY_MS, b->tidy_by);
    else if (worked)
        b->tidy_at = js_heap_fresh(b->rt) >= TIDY_BYTES ? now + TIDY_MS : 0;
    if (!b->tidy_at || now < b->tidy_at)
        return;
    b->tidy_at = b->tidy_by = 0;
    js_gc(b->rt);
    paint_trim(now);
    mem_trim();
}

/**
 * Tell whether a tab has nothing to do now.
 * @param p (Page*)
 * @param now (f64)
 * @return (bool)
 */
static bool rests(Page* p, f64 now) {
    return p->dead || (quiet(p) && next_timer(p) > now && !(p->far && p->far->busy));
}

/**
 * Give the process that has the document of a tab its turn.
 * @param p (Page*)
 * @param max_ms (f64)
 * @return (f64) what is left for this one
 */
static f64 far_first(Page* p, f64 max_ms) {
    return p->far && !p->b->depth && !far_step(p, max_ms) ? MIN(max_ms, 1) : max_ms;
}

/**
 * Take note of when the screen of a tab shows pictures.
 * @param p (Page*)
 * @param at (f64)
 * @param every (f64) ms
 * @return (void)
 */
void page_set_beat(Page* p, f64 at, f64 every) {
    p->beat_at = at;
    p->beat    = every;
    if (p->far)
        far_scene_beat(p->far, at, every);
}

/**
 * Note that something in sight of a tab has changed, or that the user does something in it: frames
 * come at their usual pace from now on.
 * @param p (Page*) or a frame in it
 * @return (void)
 */
void page_stir(Page* p) {
    Page* top = top_of(p);
    if (top->still)
        top->next_frame = 0;
    top->still   = false;
    top->stirred = now_ms();
}

/**
 * Tell whether nothing of the document of a tab is still on its way.
 * @param p (const Page*)
 * @return (bool)
 */
static bool loaded_whole(const Page* p) { return !view_incomplete(p->v); }

/**
 * Work out when the next frame of a tab is due: with the beat of its screen, right after a picture
 * was taken, so that the next one shows it.
 * @param p (Page*)
 * @param start (f64) of the frame that is over
 * @param end (f64)
 * @return (void)
 */
static void next_frame(Page* p, f64 start, f64 end) {
    const f64 beat = p->beat > 0 ? p->beat : FRAME_MS;
    p->cost += (end - start + p->painting - p->cost) * COST_WEIGHT;
    p->painting = 0;
    p->slow     = beat < FAST_MS && p->cost > beat * (p->slow ? COST_FAST : COST_SLOW);
    f64 every = p->slow ? 2 * beat : beat, gap = every / (p->beat > 0 ? 4 : 2);
    if (!p->dead && p->v->stage == ST_PARSING)
        gap = MAX(gap, MIN(3 * (end - start), 1000));
    if (p->hidden)
        gap = MAX(gap, HIDDEN_FRAME_MS);
    p->still = p->b->sparing && !p->dead && loaded_whole(p) && end - p->stirred > STILL_MS;
    if (p->still)
        gap = MAX(gap, STILL_FRAME_MS);
    p->next_frame = MAX(p->next_frame + every, end + gap);
    if (p->beat > 0)
        p->next_frame = p->beat_at + ceil((p->next_frame - p->beat_at) / beat - BEAT_SLACK) * beat;
}

/**
 * Run the event loop of a tab for about max_ms; true when it is idle or dead.
 * @param p (Page*)
 * @param max_ms (f64)
 * @return (bool)
 */
bool page_step(Page* p, f64 max_ms) {
    if (!p || p->dead || is_inner(p))
        return true;
    Browser* b = p->b;
    max_ms     = far_first(p, max_ms);
    if (p->dead)
        return true;
    if (b->depth && !p->beside)
        return false;
    if (print_holds(p))
        return true;
    engine_enter(b);
    f64 start = now_ms(), now = start;
    bool worked = false;
    for (;;) {
        bool did = turn(p);
        now      = now_ms();
        if (p->dead)
            break;
        bool first = false;
        if (now >= p->next_frame && wants_frame(p)) {
            const View* v = p->v;
            const u8 seen = v->painted;
            render(p, now);
            first        = !p->dead && p->v == v && v->painted > seen && !b->dead_pages.n;
            const f64 t1 = now_ms();
            next_frame(p, now, t1);
            did = true;
            now = t1;
        }
        worked |= did;
        if (p->dead || !did || first || now - start >= max_ms)
            break;
    }
    if (!worked || b->memory_low)
        bfcache_trim(p, now);
    tidy(b, now, worked);
    if (!p->dead)
        parts_rest(p, now);
    if (paint_kept_trim(now))
        mem_trim();
    surface_spares_trim(now);
    const bool idle = rests(p, now);
    engine_leave(b);
    return idle;
}

/**
 * Run the event loop until a tab has settled or timeout_ms passed; true when it was idle.
 * @param p (Page*)
 * @param timeout_ms (f64)
 * @return (bool)
 */
bool page_run(Page* p, f64 timeout_ms) {
    if (!p || p->dead || is_inner(p))
        return true;
    Browser* b = p->b;
    if (b->depth)
        return false;
    f64 end = now_ms() + timeout_ms, first = 0;
    bool idle       = false;
    b->run_deadline = end;
    while (true) {
        idle    = page_step(p, 50);
        f64 now = now_ms(), wake = page_next_wake(p);
        if (idle) {
            if (!first)
                first = now;
            if (next_timer(p) > now + SETTLE_NEAR || now - first > SETTLE_MAX)
                break;
        }
        if (now >= end)
            break;
        f64 wait = MIN(MIN(wake, end) - now, 250);
        if (wait > 0) {
            prof_enter(PROF_WAIT);
            os_bell_wait(net_fd(b->net), wait);
            prof_leave();
        }
    }
    b->run_deadline = 0;
    return idle;
}
