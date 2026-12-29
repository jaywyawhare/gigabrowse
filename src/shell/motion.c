#include "motion.h"
#include "kit.h"
#include "mirror.h"

const f32 motion_ms[MOTION__N] = {[MOTION_GLOW] = 110, [MOTION_LEAVE] = 110, [MOTION_ENTER] = 160,
                                  [MOTION_FOLD] = 180, [MOTION_SLIDE] = 200, [MOTION_LINE] = 300};
const f32 motion_spring_ms     = 170;

#define TAIL 3.912f
#define SPRING_TAIL 5.834f
#define NEAR_POINTS .3f
#define FRAME_FIRST 16.f
#define FRAME_MOST 50.f
#define RISE 6.f
#define SOLID 1.5f
#define REDUCED .6f

/**
 * Return the time since the last frame of what moves.
 * @param w (const Win*)
 * @param now (f64)
 * @return (f32) ms
 */
f32 motion_dt(const Win* w, f64 now) {
    return w->last_anim > 0 ? (f32)CLAMP(now - w->last_anim, 0, FRAME_MOST) : FRAME_FIRST;
}

/**
 * Return the share of what is left of a way that a frame covers.
 * @param kind (MotionKind)
 * @param dt (f32) ms
 * @return (f32) 0 to 1
 */
f32 motion_share(MotionKind kind, f32 dt) { return 1 - expf(-dt * TAIL / motion_ms[kind]); }

/**
 * Bring a value nearer to where it goes.
 * @param v (f32*)
 * @param to (f32)
 * @param k (f32) share of the way
 * @param near (f32) what is as good as there
 * @return (bool) false when it was there already
 */
bool motion_to(f32* v, f32 to, f32 k, f32 near) {
    if (*v == to)
        return false;
    *v += (to - *v) * k;
    if (fabsf(*v - to) < near)
        *v = to;
    return true;
}

/**
 * Move something; with Reduce Motion it is there at once.
 * @param v (f32*)
 * @param to (f32)
 * @param kind (MotionKind)
 * @param dt (f32) ms
 * @param near (f32) what is as good as there
 * @return (bool) false when it was there already
 */
bool motion_go(f32* v, f32 to, MotionKind kind, f32 dt, f32 near) {
    return motion_to(v, to, app.reduce_motion ? 1 : motion_share(kind, dt), near);
}

/**
 * Change an opacity.
 * @param v (f32*) 0 to 1
 * @param to (f32)
 * @param kind (MotionKind)
 * @param dt (f32) ms
 * @return (bool) false when it was there already
 */
bool motion_fade(f32* v, f32 to, MotionKind kind, f32 dt) {
    return motion_to(v, to, motion_share(kind, app.reduce_motion ? dt / REDUCED : dt), .02f);
}

/**
 * Move something on a spring that does not swing.
 * @param v (f32*) in points
 * @param speed (f32*) points a ms, from the frame before or from the hand
 * @param to (f32)
 * @param dt (f32) ms
 * @return (bool) false when it rests
 */
bool motion_spring(f32* v, f32* speed, f32 to, f32 dt) {
    f32 left = *v - to;
    if (app.reduce_motion || (fabsf(left) < NEAR_POINTS && fabsf(*speed) < .02f)) {
        bool was = *v != to;
        *v       = to;
        *speed   = 0;
        return was;
    }
    const f32 pace = SPRING_TAIL / motion_spring_ms, push = *speed + pace * left,
              fall = expf(-pace * dt);
    *v             = to + (left + push * dt) * fall;
    *speed         = (*speed - pace * push * dt) * fall;
    return true;
}

/**
 * Name a control so that the name stays when tabs before it go.
 * @param w (const Win*)
 * @param kind (u8)
 * @param i (int)
 * @return (int) -1 for none that is lit
 */
static int glow_name(const Win* w, u8 kind, int i) {
    if (kind == H_NONE || kind == H_PAGE || kind == H_CHROME || kind == H_TITLEBAR ||
        kind == H_SCRIM || i < 0)
        return -1;
    if (kind != H_TAB && kind != H_TAB_CLOSE)
        return i;
    return (size_t)i < w->tabs.n ? w->tabs.p[i]->id : -1;
}

/**
 * Find the light of a control.
 * @param w (const Win*)
 * @param kind (u8)
 * @param i (int)
 * @return (const Glow*) NULL when there is none
 */
static const Glow* glow_find(const Win* w, u8 kind, int i) {
    const int name = glow_name(w, kind, i);
    for (size_t k = 0; k < ARRAY_LEN(w->glow) && name >= 0; k++)
        if (w->glow[k].kind == kind && w->glow[k].name == name)
            return &w->glow[k];
    return NULL;
}

/**
 * Tell how much a control is lit because the pointer is on it, or was.
 * @param w (const Win*)
 * @param kind (u8)
 * @param i (int)
 * @return (f32) 0 to 1
 */
f32 glow_of(const Win* w, u8 kind, int i) {
    const Glow* g = glow_find(w, kind, i);
    return g ? g->a : 0;
}

/**
 * Tell how far a button is in: all the way as soon as it is pressed, and back softly.
 * @param w (const Win*)
 * @param kind (u8)
 * @param i (int)
 * @return (f32) 0 to 1
 */
f32 glow_pressed(const Win* w, u8 kind, int i) {
    if (w->press.kind == kind && w->press.i == i && w->hover.kind == kind && w->hover.i == i)
        return 1;
    const Glow* g = glow_find(w, kind, i);
    return g ? g->in : 0;
}

/**
 * Give what the pointer is on a light, in the place of the weakest one.
 * @param w (Win*)
 * @return (Glow*) NULL when it is on nothing that is lit
 */
static Glow* glow_here(Win* w) {
    const int name = glow_name(w, w->hover.kind, w->hover.i);
    Glow* weak     = &w->glow[0];
    for (size_t k = 0; k < ARRAY_LEN(w->glow) && name >= 0; k++) {
        if (w->glow[k].kind == w->hover.kind && w->glow[k].name == name)
            return &w->glow[k];
        if (w->glow[k].a < weak->a)
            weak = &w->glow[k];
    }
    if (name < 0)
        return NULL;
    *weak = (Glow){.kind = w->hover.kind, .name = name};
    return weak;
}

/**
 * Let the lights follow the pointer.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while one changes
 */
bool glow_animate(Win* w, f32 dt) {
    const Glow* here = glow_here(w);
    bool moving      = false;
    for (size_t k = 0; k < ARRAY_LEN(w->glow); k++) {
        Glow* g         = &w->glow[k];
        const bool held = g == here && w->press.kind == w->hover.kind && w->press.i == w->hover.i;
        moving |= motion_fade(&g->a, g == here, MOTION_GLOW, dt);
        if (held)
            g->in = 1;
        else
            moving |= motion_go(&g->in, 0, MOTION_GLOW, dt, .02f);
    }
    if (moving)
        win_dirty(w, DIRTY_UI);
    return moving;
}

/**
 * Light what the pointer is on, and nothing else, at once.
 * @param w (Win*)
 * @return (void)
 */
void glow_settle(Win* w) {
    memset(w->glow, 0, sizeof w->glow);
    Glow* here = glow_here(w);
    if (here)
        here->a = 1;
}

/**
 * Tell how a layer travels as it comes, in points: cards that hang from something come down, and
 * messages rise.
 * @param l (LayerId)
 * @param by (f32*)
 * @return (bool) false when it neither comes nor goes softly
 */
static bool floats(LayerId l, f32* by) {
    static const struct {
        u8 l;
        f32 by;
    } all[] = {{L_STATUS, 0},      {L_FIND, -RISE}, {L_BOOST, 0},   {L_LOGIN, -RISE},
               {L_PASSKEY, -RISE}, {L_PICTURE, 0},  {L_AGENT, 0},   {L_POPUP, -RISE},
               {L_TIP, 0},         {L_TOAST, RISE}, {L_STUCK, RISE}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (all[i].l == l) {
            *by = all[i].by;
            return true;
        }
    return false;
}

/**
 * Tell where a layer is drawn now and how much of it shows.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (LayerLook)
 */
LayerLook motion_look(Win* w, LayerId l) {
    LayerLook k = {.r = chrome_layer_rect(w, l), .a = 1};
    f32 by      = 0;
    if (floats(l, &by)) {
        const f32 a = w->floats[l].a;
        k.a         = MIN(1, a * SOLID);
        k.going     = rect_empty(k.r);
        if (k.going)
            k.r = k.a > 0 ? w->floats[l].at : (Rect){0};
        if (!app.reduce_motion)
            k.r.y += snap(by * (1 - a), w->dpr);
    } else if (l == L_CHROME) {
        k.a = 1 - w->chrome_away;
        if (w->side_away > 0 && side_docked(w))
            k.r.x -= (mirrored() ? -1 : 1) * snap(w->g.side.w * w->side_away, w->dpr);
    } else if (w->peek && (l == L_PEEK || l == L_PAGE))
        k.a = 1 - w->peek->pale;
    else if (chrome_opaque(l)) {
        const Tab* t = win_shown(w, l);
        k.a          = t ? 1 - t->pale : 1;
    }
    return k;
}

/**
 * Let layers come and go.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while one does
 */
bool layers_animate(Win* w, f32 dt) {
    bool moving = false;
    f32 by;
    for (int l = 0; l < L__N; l++) {
        if (!floats((LayerId)l, &by))
            continue;
        const Rect r    = chrome_layer_rect(w, (LayerId)l);
        const bool here = !rect_empty(r);
        if (here)
            w->floats[l].at = r;
        moving |= motion_fade(&w->floats[l].a, here, here ? MOTION_ENTER : MOTION_LEAVE, dt);
    }
    for (int l = L_PAGE6; l <= L_PAGE; l++) {
        Tab* t = win_shown(w, (LayerId)l);
        if (t)
            moving |= motion_fade(&t->pale, 0, MOTION_ENTER, dt);
    }
    moving |= motion_fade(&w->chrome_away, 0, MOTION_ENTER, dt);
    moving |= motion_go(&w->side_away, 0, MOTION_SLIDE, dt, .005f);
    return moving;
}

/**
 * Free the picture of a closed tab.
 * @param g (Ghost*)
 * @return (void)
 */
static void ghost_free(Ghost* g) {
    surface_free(g->pic);
    *g = (Ghost){0};
}

/**
 * Keep a picture of the row of a tab that is about to be closed, if it is in sight.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void ghost_leave(Win* w, int i) {
    const Tab* t = w->tabs.p[i];
    if (!(w->dpr > 0) || w->closing || t->space != w->space || t->fav || t->veil > 0 ||
        !(t->tw > 0) || (win_side(w) && !side_docked(w)) || w->swipe.state)
        return;
    const Rect in_ =
        win_side(w) ? w->g.list : (Rect){w->g.tabs_x, 0, w->g.tabs_end - w->g.tabs_x, w->g.strip_h};
    Rect r = rect_intersect(grow(chrome_rect(w, (HitId){H_TAB, i}), 3), in_);
    if (rect_empty(r))
        return;
    Ghost* g = &w->ghosts[0];
    for (size_t k = 1; k < ARRAY_LEN(w->ghosts); k++)
        g = w->ghosts[k].a < g->a ? &w->ghosts[k] : g;
    if (g->pic)
        ghost_free(g);
    r.x    = snap(r.x, w->dpr);
    r.y    = snap(r.y, w->dpr);
    g->pic = surface_new((int)ceilf(r.w * w->dpr), (int)ceilf(r.h * w->dpr));
    if (!g->pic)
        return;
    g->r      = r;
    g->a      = 1;
    Canvas* c = canvas_new(g->pic);
    canvas_set_transform(c, (Mat){w->dpr, 0, 0, w->dpr, -r.x * w->dpr, -r.y * w->dpr});
    mirror_canvas_in(c, r);
    tab_paint_alone(w, c, i);
    canvas_free(c);
}

/**
 * Draw what is left of closed tabs, below the others.
 * @param w (Win*)
 * @param c (Canvas*)
 * @return (void)
 */
void ghosts_paint(Win* w, Canvas* c) {
    for (size_t k = 0; k < ARRAY_LEN(w->ghosts); k++) {
        const Ghost* g = &w->ghosts[k];
        if (!g->pic)
            continue;
        canvas_save(c);
        canvas_set_alpha(c, g->a);
        mirror_image(c, g->pic, (Rect){0, 0, (f32)g->pic->w, (f32)g->pic->h},
                     (Rect){g->r.x, g->r.y, (f32)g->pic->w / w->dpr, (f32)g->pic->h / w->dpr},
                     false);
        canvas_restore(c);
    }
}

/**
 * Let closed tabs fade.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while one does
 */
bool ghosts_animate(Win* w, f32 dt) {
    bool moving = false;
    for (size_t k = 0; k < ARRAY_LEN(w->ghosts); k++) {
        Ghost* g = &w->ghosts[k];
        if (!g->pic)
            continue;
        motion_fade(&g->a, 0, MOTION_LEAVE, dt);
        if (g->a <= 0)
            ghost_free(g);
        moving = true;
    }
    return moving;
}

/**
 * Forget what is left of closed tabs: the list shows something else now.
 * @param w (Win*)
 * @return (void)
 */
void ghosts_drop(Win* w) {
    for (size_t k = 0; k < ARRAY_LEN(w->ghosts); k++)
        if (w->ghosts[k].pic)
            ghost_free(&w->ghosts[k]);
}
