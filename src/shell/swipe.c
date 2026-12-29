#include "kit.h"
#include "window_priv.h"
#include "motion.h"
#include "mirror.h"

#define LOOSE_MS 180
#define LOOSE_END_MS 90
#define LOOSE_GO 70
#define RESTED_MS 60
#define THROW .35f
#define SAME_MS 4
#define TURN 16
#define GIVE .35f

enum { SWIPE_NONE, SWIPE_HAND, SWIPE_GLIDE, SWIPE_THERE };

enum { ALONG_NONE, ALONG_LIST, ALONG_SPACES };

/**
 * Return the part of the sidebar that moves: the name of the space and the list below it.
 * @param w (const Win*)
 * @return (Rect)
 */
static Rect moving_part(const Win* w) {
    const Geom* g = &w->g;
    f32 y         = rect_empty(g->space_name) ? g->list.y : g->space_name.y;
    return (Rect){g->side.x, y, g->side.w, g->list.y + g->list.h - y};
}

/**
 * Draw the list of a space as it is when it is selected.
 * @param w (Win*)
 * @param space (int)
 * @return (Surface*)
 */
static Surface* draw_list(Win* w, int space) {
    int was = w->space, active = w->active, last = space_last(w, space);
    f32 scroll = w->tab_scroll;
    bool show  = w->show_active;
    HitId over = w->hover;
    Tab* cover = w->cover;
    w->hover   = (HitId){0, 0};
    if (space != was) {
        w->cover       = !space_shut(space) ? NULL : cover ? cover : win_behind(w);
        w->space       = space;
        w->active      = last >= 0 ? last : active;
        w->tab_scroll  = w->scrolls[space];
        w->show_active = last >= 0;
        side_layout(w, &w->g);
        chrome_settle(w);
    }
    Rect r     = moving_part(w);
    f32 k      = w->dpr;
    Surface* s = surface_new((int)ceilf(r.w * k), (int)ceilf(r.h * k));
    Canvas* c  = canvas_new(s);
    Theme t    = chrome_theme(w);
    canvas_set_transform(c, (Mat){k, 0, 0, k, -r.x * k, -r.y * k});
    mirror_canvas_in(c, r);
    side_paint_list(w, c, &t, now_ms());
    canvas_free(c);
    w->hover = over;
    if (space != was) {
        w->cover       = cover;
        w->space       = was;
        w->active      = active;
        w->tab_scroll  = scroll;
        w->show_active = show;
        chrome_layout(w);
        chrome_settle(w);
    }
    return s;
}

/**
 * Return the space that comes in from the side the lists have been moved from.
 * @param w (const Win*)
 * @return (int) -1 when there is none
 */
static int coming(const Win* w) {
    int to = w->swipe.from ? w->swipe.from - 1 : w->space + (w->swipe.x > 0 ? 1 : -1);
    return w->swipe.x == 0 || to < 0 || to >= space_count() ? -1 : to;
}

/**
 * Tell how far the way to another space is gone.
 * @param w (const Win*)
 * @param to (int*) that space; -1 when there is none
 * @return (f32) 0 to 1
 */
f32 swipe_share(const Win* w, int* to) {
    *to = w->swipe.state == SWIPE_NONE || w->swipe.drawing ? -1 : coming(w);
    return *to < 0 ? 0 : MIN(1, fabsf(w->swipe.x) / w->g.side.w);
}

/**
 * End a swipe where it began.
 * @param w (Win*)
 * @return (void)
 */
void swipe_drop(Win* w) {
    Swipe* s = &w->swipe;
    if (s->state == SWIPE_NONE)
        return;
    for (int i = 0; i < 3; i++)
        if (s->pic[i])
            surface_free(s->pic[i]);
    s->pic[0] = s->pic[1] = s->pic[2] = NULL;
    s->cut.from                       = s->state == SWIPE_GLIDE ? s->from : 0;
    s->cut.x                          = s->x;
    s->cut.v                          = s->v;
    s->cut.at                         = now_ms();
    s->state                          = SWIPE_NONE;
    s->x = s->v = 0;
    s->from     = 0;
    plat_backdrop(w);
    win_dirty(w, DIRTY(L_CHROME));
}

/**
 * Bring a swipe that glides to its end at once, before something else is done.
 * @param w (Win*)
 * @return (void)
 */
void swipe_finish(Win* w) {
    int to = w->swipe.state >= SWIPE_GLIDE && w->swipe.goal != 0
                 ? w->space + (w->swipe.goal > 0 ? 1 : -1)
                 : w->space;
    swipe_drop(w);
    if (to == w->space)
        return;
    space_select(w, to);
    if (w->closing || !w->tabs.n)
        return;
    chrome_layout(w);
    chrome_settle(w);
}

/**
 * Draw the list of a space unless that was done since the swipe began.
 * @param w (Win*)
 * @param space (int) the one on show or one beside it
 * @return (void)
 */
static void have_list(Win* w, int space) {
    Swipe* s = &w->swipe;
    int i    = 1 + space - w->space;
    if (s->pic[i])
        return;
    s->drawing = true;
    s->pic[i]  = draw_list(w, space);
    s->drawing = false;
}

/**
 * Put the lists where the fingers are, and draw those that come into sight.
 * @param w (Win*)
 * @param x (f32) points that the fingers have gone, to the left for the next space
 * @return (void)
 */
static void follow(Win* w, f32 x) {
    Swipe* s = &w->swipe;
    f32 wide = w->g.side.w;
    s->x     = CLAMP(x, -wide, wide);
    int to   = coming(w);
    if (to < 0)
        s->x = s->x * GIVE / (1 + fabsf(s->x) / wide);
    have_list(w, w->space);
    if (to >= 0)
        have_list(w, to);
    plat_backdrop(w);
    win_dirty(w, DIRTY(L_CHROME));
}

/**
 * Let go of the lists: they go on to a space beside this one, or back.
 * @param w (Win*)
 * @param way (int) 1 to the next space, -1 to the one before, 0 back
 * @return (void)
 */
static void let_go(Win* w, int way) {
    Swipe* s = &w->swipe;
    int to   = w->space + way;
    if (to < 0 || to >= space_count())
        way = 0;
    if (way)
        have_list(w, to);
    s->goal      = (f32)way * w->g.side.w;
    s->state     = app.reduce_motion ? SWIPE_THERE : SWIPE_GLIDE;
    w->last_anim = now_ms();
    win_dirty(w, DIRTY(L_CHROME));
    plat_wake();
}

/**
 * Let go as the fingers do: a fast swipe goes on in its direction, a slow one to what is nearer.
 * @param w (Win*)
 * @param now (f64)
 * @return (void)
 */
static void lift(Win* w, f64 now) {
    Swipe* s = &w->swipe;
    if (now - s->at > RESTED_MS)
        s->v = 0;
    if (fabsf(s->v) > THROW)
        let_go(w, (s->v > 0) != (s->gone > 0) ? 0 : s->v > 0 ? 1 : -1);
    else
        let_go(w, fabsf(s->x) <= w->g.side.w / 2 ? 0 : s->x > 0 ? 1 : -1);
}

/**
 * Begin a new swipe.
 * @param w (Win*) may be closed by that
 * @param now (f64)
 * @return (void)
 */
static void begin(Win* w, f64 now) {
    Swipe* s = &w->swipe;
    f32 left = s->state == SWIPE_GLIDE ? s->x - s->goal : 0;
    swipe_finish(w);
    s->along = ALONG_NONE;
    s->gone = s->down = s->v = s->base = 0;
    s->done                            = false;
    s->at                              = now - 8;
    if (w->closing || !w->tabs.n || fabsf(left) < 1)
        return;
    s->base  = left;
    s->state = SWIPE_HAND;
    s->loose = false;
    follow(w, left);
}

/**
 * Add a movement to what the fingers did so far: how far and how fast, and along what.
 * @param w (Win*)
 * @param dx (f32)
 * @param dy (f32)
 * @param loose (bool) it is a wheel
 * @param now (f64)
 * @return (void)
 */
static void feel(Win* w, f32 dx, f32 dy, bool loose, f64 now) {
    Swipe* s   = &w->swipe;
    f32 wide   = w->g.side.w;
    bool young = fabsf(s->gone) + fabsf(s->down) < TURN;
    s->gone    = CLAMP(s->gone + dx, -wide - s->base, wide - s->base);
    s->down += dy;
    if (s->along == ALONG_NONE || young || (loose && s->state == SWIPE_NONE && !s->done))
        s->along = fabsf(s->gone) > fabsf(s->down) ? ALONG_SPACES : ALONG_LIST;
    f32 dt = (f32)MAX(1, now - s->at);
    s->v   = dt > RESTED_MS ? 0 : s->v + (dx / dt - s->v) * MIN(1, dt / 24);
    s->at  = now;
}

/**
 * Take a movement of two fingers or a wheel over the sidebar that goes to the side.
 * @param w (Win*)
 * @param dx (f32)
 * @param dy (f32)
 * @param phase (WheelPhase)
 * @return (bool) false when the list should scroll
 */
bool swipe_wheel(Win* w, f32 dx, f32 dy, WheelPhase phase) {
    Swipe* s   = &w->swipe;
    f64 now    = now_ms();
    bool loose = phase == WHEEL_LOOSE;
    if (phase == WHEEL_END) {
        if (s->state == SWIPE_HAND)
            lift(w, now);
        return true;
    }
    if (phase == WHEEL_COAST)
        return s->along == ALONG_SPACES;
    if (phase == WHEEL_BEGIN || (loose && now - s->at > LOOSE_MS)) {
        begin(w, now);
        if (w->closing || !w->tabs.n)
            return true;
    }
    if (dx == 0 && dy == 0)
        return true;
    feel(w, dx, dy, loose, now);
    if (s->along != ALONG_SPACES) {
        if (s->state == SWIPE_HAND)
            let_go(w, 0);
        return false;
    }
    if (space_count() < 2 || w->drag.on || w->folders.lifted || s->done)
        return true;
    s->state = SWIPE_HAND;
    s->loose = loose;
    follow(w, s->base + s->gone);
    if (loose && fabsf(s->gone) > LOOSE_GO) {
        s->done = true;
        let_go(w, s->gone > 0 ? 1 : -1);
    }
    return true;
}

/**
 * Let the lists glide on, first as fast as the fingers were.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while they move
 */
bool swipe_animate(Win* w, f32 dt) {
    Swipe* s = &w->swipe;
    if (s->state != SWIPE_GLIDE)
        return false;
    const f32 left = s->x - s->goal;
    motion_spring(&s->x, &s->v, s->goal, dt);
    if (s->x == s->goal || (s->x > s->goal) != (left > 0)) {
        s->x     = s->goal;
        s->state = SWIPE_THERE;
        plat_wake();
    }
    plat_backdrop(w);
    w->dirty |= DIRTY(L_CHROME);
    return true;
}

/**
 * Select a space without fingers.
 * @param w (Win*) may be closed by that
 * @param to (int)
 * @return (void)
 */
void space_glide(Win* w, int to) {
    Swipe* s       = &w->swipe;
    const int from = w->space;
    if (app.reduce_motion || !side_docked(w) || to == from || to < 0 || to >= space_count() ||
        !(w->dpr > 0)) {
        space_select(w, to);
        return;
    }
    swipe_drop(w);
    const bool back    = s->cut.from == to + 1 && now_ms() - s->cut.at < SAME_MS;
    s->drawing         = true;
    Surface* const old = draw_list(w, from);
    s->drawing         = false;
    space_select(w, to);
    if (w->closing || w->space != to || !w->tabs.n) {
        surface_free(old);
        return;
    }
    chrome_layout(w);
    chrome_settle(w);
    const int way   = to > from ? 1 : -1;
    s->pic[1 - way] = old;
    have_list(w, to);
    s->from = from + 1;
    s->goal = 0;
    s->x    = -(f32)way * w->g.side.w;
    if (back) {
        s->x += s->cut.x;
        s->v = s->cut.v;
    }
    s->state = SWIPE_GLIDE;
    plat_backdrop(w);
    win_dirty(w, DIRTY(L_CHROME));
}

/**
 * Do what is due: select the space that the lists have come to, or let go of a wheel that rests.
 * @param w (Win*) may be closed by that
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 swipe_run(Win* w, f64 now) {
    Swipe* s = &w->swipe;
    if (s->state == SWIPE_THERE)
        swipe_finish(w);
    else if (s->state == SWIPE_HAND && s->loose) {
        if (now < s->at + LOOSE_END_MS)
            return s->at + LOOSE_END_MS;
        lift(w, now);
    }
    return INFINITY;
}

/**
 * Draw the lists where they are now, in place of the one of the space.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (bool) false when there is no swipe
 */
bool swipe_paint(Win* w, Canvas* c, const Theme* t) {
    const Swipe* s = &w->swipe;
    if (s->state == SWIPE_NONE || s->drawing || !s->pic[1])
        return false;
    Rect r = moving_part(w), l = w->g.list;
    canvas_save(c);
    canvas_clip_rect(c, r);
    for (int i = 0; i < 3; i++) {
        const Surface* p = s->pic[i];
        f32 x            = r.x + roundf(((f32)(i - 1) * r.w - s->x) * w->dpr) / w->dpr;
        if (p && x < r.x + r.w && x + r.w > r.x)
            mirror_image(c, p, (Rect){0, 0, (f32)p->w, (f32)p->h},
                         (Rect){x, r.y, (f32)p->w / w->dpr, (f32)p->h / w->dpr}, false);
    }
    paint_fade(c, t, (Rect){l.x, l.y, l.w, FADE}, (Point){0, 1}, w->tab_scroll);
    paint_fade(c, t, (Rect){l.x, l.y + l.h - FADE, l.w, FADE}, (Point){0, -1},
               w->g.list_h - l.h - w->tab_scroll);
    canvas_restore(c);
    return true;
}
