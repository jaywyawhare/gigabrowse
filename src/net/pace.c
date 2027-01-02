#include "http.h"

typedef struct Line {
    NetPace p;
    f64 down_at, up_at;
} Line;

typedef struct Held {
    Event* e;
    f64 due;
} Held;

struct Pace {
    VEC(Line) lines;
    VEC(Held) held;
};

static struct {
    f64 rate, at;
} g_saves;

/**
 * Limit what the requests that save files take together, in every Net of this process.
 * @param bytes_per_second (i64) 0: no limit
 * @return (void)
 */
void net_set_save_rate(i64 bytes_per_second) { g_saves.rate = (f64)bytes_per_second / 1000; }

/**
 * Have a request share the line of those that save files.
 * @param r (NetRequest*) before its body has come
 * @return (void)
 */
void pace_save(NetRequest* r) {
    r->save = true;
    if (g_saves.rate > 0)
        r->window = (size_t)CLAMP(g_saves.rate * 1000, 64 << 10, PAUSE_HIGH);
}

/**
 * Give the bytes of a saved file their turn behind those before them.
 * @param from (f64) the earliest they may come
 * @param n (size_t) how many there are
 * @return (f64) when they are due
 */
static f64 saves_due(f64 from, size_t n) {
    return g_saves.at = MAX(from, g_saves.at) + (f64)n / g_saves.rate;
}

/**
 * Find the line of a page.
 * @param n (const Net*) with a pace
 * @param from (u32) page_serial
 * @return (Line*) or NULL
 */
static Line* line_of(const Net* n, u32 from) {
    for (size_t i = 0; i < n->pace->lines.n; i++)
        if (n->pace->lines.p[i].p.from == from)
            return &n->pace->lines.p[i];
    return NULL;
}

/**
 * Return when the last event that is held for a request is due.
 * @param n (const Net*)
 * @param r (const NetRequest*)
 * @return (f64) -1: none is held
 */
static f64 last_due(const Net* n, const NetRequest* r) {
    for (size_t i = n->pace->held.n; i-- > 0;)
        if (n->pace->held.p[i].e->r == r)
            return n->pace->held.p[i].due;
    return -1;
}

/**
 * Hold an event back by the slow line of its page.
 * @param l (Line*)
 * @param e (const Event*)
 * @param due (f64) the earliest it may come
 * @return (f64) when it is due
 */
static f64 line_due(Line* l, const Event* e, f64 due) {
    const NetRequest* r = e->r;
    if (e->type == EV_SENT && l->p.up > 0 && e->a == e->b)
        due = l->up_at = MAX(due, l->up_at) + (f64)e->b / l->p.up;
    if ((e->type == EV_HEADERS || !r->resp))
        due = MAX(due, MAX(r->t_start, l->up_at) + l->p.delay);
    if (e->type == EV_DATA && l->p.down > 0)
        due = l->down_at = MAX(due, l->down_at) + (f64)e->data.n / l->p.down;
    return due;
}

/**
 * Hold an event back if its page has a slow line.
 * @param n (Net*) with a pace, or the request of the event saves a file
 * @param e (Event*) taken when true
 * @return (bool)
 */
bool pace_holds(Net* n, Event* e) {
    const NetRequest* r = e->r;
    if (e->w || !r || (!r->note && !r->save) || r->blocking || r->cancelled)
        return false;
    if (e->type != EV_HEADERS && e->type != EV_DATA && e->type != EV_DONE && e->type != EV_SENT)
        return false;
    const bool slow = r->save && g_saves.rate > 0 && e->type == EV_DATA;
    if (!n->pace) {
        if (!slow)
            return false;
        n->pace = xcalloc(1, sizeof *n->pace);
    }
    Line* l          = r->note ? line_of(n, tap_from(r)) : NULL;
    const f64 before = last_due(n, r), now = now_ms();
    f64 due = MAX(now, before);
    if (!l && !slow && before < 0)
        return false;
    if (slow)
        due = saves_due(due, e->data.n);
    if (l)
        due = line_due(l, e, due);
    if (due <= now)
        return false;
    vec_push(&n->pace->held, (Held){e, due});
    return true;
}

/**
 * Hand on what is due.
 * @param n (Net*)
 * @param only (const NetRequest*) all that is held for this one, whether due or not; or NULL
 * @return (f64) when there is something next, or INFINITY
 */
static f64 release(Net* n, const NetRequest* only) {
    f64 next = INFINITY;
    for (size_t i = 0; n->pace && i < n->pace->held.n;) {
        const Held h = n->pace->held.p[i];
        if (only ? h.e->r != only : h.due > now_ms()) {
            next = MIN(next, h.due);
            i++;
            continue;
        }
        vec_remove(&n->pace->held, i);
        net_event_run(h.e);
        i    = 0;
        next = INFINITY;
    }
    return next;
}

/**
 * Hand on what has waited long enough.
 * @param n (Net*)
 * @return (f64) when to call again, or INFINITY
 */
f64 net_pace_turn(Net* n) {
    if (!n->pace)
        return INFINITY;
    const f64 next = release(n, NULL);
    if (n->pace && !n->pace->lines.n && !n->pace->held.n)
        pace_free(n);
    return next;
}

/**
 * Somebody blocks until a request is over: it does not wait any more.
 * @param n (Net*) with a pace
 * @param r (const NetRequest*)
 * @return (void)
 */
void pace_hurry(Net* n, const NetRequest* r) { release(n, r); }

/**
 * Slow the requests of a page down, or let them go as fast as they can again.
 * @param n (Net*)
 * @param p (const NetPace*) all 0 but from: no more
 * @return (void)
 */
void net_set_pace(Net* n, const NetPace* p) {
    const bool on = p->delay > 0 || p->down > 0 || p->up > 0;
    if (!n->pace && !on)
        return;
    if (!n->pace)
        n->pace = xcalloc(1, sizeof *n->pace);
    Line* l = line_of(n, p->from);
    if (on && l) {
        l->p = *p;
    } else if (on) {
        vec_push(&n->pace->lines, (Line){.p = *p});
    } else if (l) {
        vec_remove(&n->pace->lines, (size_t)(l - n->pace->lines.p));
        for (size_t i = 0; i < n->pace->held.n; i++)
            if (n->pace->held.p[i].e->r->note && tap_from(n->pace->held.p[i].e->r) == p->from)
                n->pace->held.p[i].due = 0;
        net_nudge(n);
    }
}

/**
 * Forget all lines, and what is held.
 * @param n (Net*)
 * @return (void)
 */
void pace_free(Net* n) {
    if (!n->pace)
        return;
    for (size_t i = 0; i < n->pace->held.n; i++)
        net_event_free(n->pace->held.p[i].e);
    vec_free(&n->pace->held);
    vec_free(&n->pace->lines);
    free(n->pace);
    n->pace = NULL;
}
