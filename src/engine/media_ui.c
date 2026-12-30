#include "far.h"
#include "input.h"

#define BAR_H 44.f
#define BUTTON 34.f
#define PIP_W 40.f
#define PIP_H 32.f
#define PIP_MIN_W 200.f
#define PIP_MIN_H 112.f

typedef enum {
    PART_NONE,
    PART_PLAY,
    PART_TIME,
    PART_SEEK,
    PART_MUTE,
    PART_VOLUME,
    PART_CAPTIONS,
    PART_PIP,
    PART_FULL,
    PART_COUNT
} Part;

typedef struct Bar {
    Rect all, r[PART_COUNT];
    AvInfo in;
    char time[48];
} Bar;

/**
 * Make a grey with an opacity.
 * @param g (f32) 0 to 1
 * @param a (f32)
 * @return (Color)
 */
static Color grey(f32 g, f32 a) { return (Color){g, g, g, a}; }

/**
 * Tell whether an element plays audio or video.
 * @param e (const Element*) or NULL
 * @return (bool)
 */
static bool plays(const Element* e) {
    return e && e->ns == NS_HTML && (e->tag == T_video || e->tag == T_audio);
}

/**
 * Tell whether an element has our controls.
 * @param e (const Element*) or NULL
 * @return (bool)
 */
bool media_ui_controls(const Element* e) { return plays(e) && el_has(e, A_controls); }

/**
 * Return the computed style of an element, or NULL.
 * @param e (const Element*)
 * @return (const ComputedStyle*)
 */
static const ComputedStyle* style(const Element* e) { return e->style; }

/**
 * Write a time as 1:02 or 1:02:03.
 * @param t (f64) seconds
 * @param out (char*)
 * @param n (size_t)
 * @return (void)
 */
static void clock_text(f64 t, char* out, size_t n) {
    const u32 s = isfinite(t) && t > 0 ? (u32)MIN(t, 359999) : 0;
    if (s >= 3600)
        snprintf(out, n, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(out, n, "%u:%02u", s / 60, s % 60);
}

/**
 * Take a button from the right end of the free part of the bar.
 * @param b (Bar*)
 * @param p (Part)
 * @param right (f32*) end of the free part
 * @param w (f32)
 * @return (void)
 */
static void from_right(Bar* b, Part p, f32* right, f32 w) {
    *right -= w;
    b->r[p] = (Rect){*right, b->all.y, w, b->all.h};
}

/**
 * Lay out the controls of an element in its content box.
 * @param v (View*)
 * @param e (Element*)
 * @param r (Rect) content box
 * @return (Bar)
 */
static Bar bar_of(View* v, Element* e, Rect r) {
    Bar b = {.all = r};
    if (!web_av_info(e, &b.in))
        b.in = (AvInfo){.paused = true, .duration = NAN, .volume = 1, .rate = 1};
    if (e->tag == T_video && r.h > BAR_H) {
        b.all.y = r.y + r.h - BAR_H;
        b.all.h = BAR_H;
    }
    char now[20], full[20];
    clock_text(b.in.time, now, sizeof now);
    clock_text(b.in.duration, full, sizeof full);
    if (b.in.live)
        snprintf(b.time, sizeof b.time, "Live");
    else if (b.in.duration == INFINITY)
        snprintf(b.time, sizeof b.time, "%s", now);
    else
        snprintf(b.time, sizeof b.time, "%s / %s", now, full);
    f32 left = b.all.x + 6, right = b.all.x + b.all.w - 6;
    const f32 w    = b.all.w;
    b.r[PART_PLAY] = (Rect){left, b.all.y, BUTTON, b.all.h};
    left += BUTTON;
    if (e->tag == T_video && w >= 90)
        from_right(&b, PART_FULL, &right, BUTTON);
    if (b.in.may_pip && w >= 260)
        from_right(&b, PART_PIP, &right, BUTTON);
    if (b.in.captions && w >= 220)
        from_right(&b, PART_CAPTIONS, &right, BUTTON);
    if (w >= 420)
        from_right(&b, PART_VOLUME, &right, 68);
    if (w >= 130 && (b.in.audio || !b.in.video))
        from_right(&b, PART_MUTE, &right, BUTTON);
    if (w >= 230 && e->style) {
        const f32 tw   = ceilf(label_width(v, e->style, str_c(b.time), false)) + 14;
        b.r[PART_TIME] = (Rect){left + 4, b.all.y, tw, b.all.h};
        left += tw + 4;
    }
    if (right - left > 40)
        b.r[PART_SEEK] = (Rect){left + 8, b.all.y, right - left - 16, b.all.h};
    return b;
}

/**
 * Say which part of the controls is at a point.
 * @param b (const Bar*)
 * @param x (f32)
 * @param y (f32)
 * @return (Part)
 */
static Part part_at(const Bar* b, f32 x, f32 y) {
    if (y < b->all.y || y >= b->all.y + b->all.h)
        return PART_NONE;
    for (int i = PART_PLAY; i < PART_COUNT; i++) {
        const f32 slack = i == PART_SEEK || i == PART_VOLUME ? 7 : 0;
        const Rect r    = b->r[i];
        if (r.w > 0 && x >= r.x - slack && x < r.x + r.w + slack)
            return (Part)i;
    }
    return PART_NONE;
}

/**
 * Return the content box of an element in the coordinates of its document; false without a box.
 * @param e (Element*)
 * @param out (Rect*)
 * @return (bool)
 */
static bool content_on_page(Element* e, Rect* out) {
    Box* b = box_of(&e->n);
    if (!b || b->kind == BOX_TEXT)
        return false;
    const Rect in = box_content_rect(b), all = box_page_rect(b, true);
    const f32 k = b->w > 0 ? all.w / b->w : 1, q = b->h > 0 ? all.h / b->h : 1;
    *out = (Rect){all.x + in.x * k, all.y + in.y * q, in.w * k, in.h * q};
    return in.w > 0 && in.h > 0;
}

/**
 * Fill a rectangle with round corners.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param rad (f32)
 * @param col (Color)
 * @return (void)
 */
static void pill(Canvas* c, Rect r, f32 rad, Color col) {
    Path p    = {0};
    f32 k[8]  = {rad, rad, rad, rad, rad, rad, rad, rad};
    Paint ink = paint_color(col);
    path_rrect(&p, r, k);
    canvas_fill_path(c, &p, false, &ink);
    path_free(&p);
}

/**
 * Fill, or stroke, a polygon given in units of an icon of 20 x 20.
 * @param c (Canvas*)
 * @param o (Point) corner of the icon
 * @param xy (const f32*)
 * @param n (int) numbers
 * @param stroke (f32) width of the line; 0 fills
 * @param col (Color)
 * @return (void)
 */
static void poly(Canvas* c, Point o, const f32* xy, int n, f32 stroke, Color col) {
    Path p    = {0};
    Paint ink = paint_color(col);
    path_move(&p, o.x + xy[0], o.y + xy[1]);
    for (int i = 2; i + 1 < n; i += 2)
        path_line(&p, o.x + xy[i], o.y + xy[i + 1]);
    if (stroke > 0)
        canvas_stroke_path(
            c, &p, &(Stroke){.width = stroke, .miter = 4, .cap = CAP_ROUND, .join = JOIN_ROUND},
            &ink);
    else {
        path_close(&p);
        canvas_fill_path(c, &p, false, &ink);
    }
    path_free(&p);
}

#define POLY(stroke, ...)                                                                          \
    poly(c, o, (const f32[]){__VA_ARGS__},                                                         \
         (int)(sizeof((const f32[]){__VA_ARGS__}) / sizeof(f32)), stroke, col)

/**
 * Stroke a part of a circle, in units of an icon.
 * @param c (Canvas*)
 * @param x (f32)
 * @param y (f32)
 * @param rad (f32)
 * @param from (f32) angle
 * @param to (f32)
 * @param w (f32) of the line
 * @param col (Color)
 * @return (void)
 */
static void arc(Canvas* c, f32 x, f32 y, f32 rad, f32 from, f32 to, f32 w, Color col) {
    Path p    = {0};
    Paint ink = paint_color(col);
    path_arc(&p, x, y, rad, rad, 0, from, to, false);
    canvas_stroke_path(c, &p, &(Stroke){.width = w, .miter = 4, .cap = CAP_ROUND}, &ink);
    path_free(&p);
}

/**
 * Draw the sign of a button in the middle of its place.
 * @param c (Canvas*)
 * @param p (Part)
 * @param in (const AvInfo*)
 * @param r (Rect)
 * @param col (Color)
 * @return (void)
 */
static void sign(Canvas* c, Part p, const AvInfo* in, Rect r, Color col) {
    const Point o = {roundf(r.x + r.w / 2) - 10, roundf(r.y + r.h / 2) - 10};
    switch (p) {
    case PART_PLAY:
        if (in->paused)
            POLY(0, 5.5f, 3.5f, 16.5f, 10, 5.5f, 16.5f);
        else {
            pill(c, (Rect){o.x + 5, o.y + 4, 3.6f, 12}, 1, col);
            pill(c, (Rect){o.x + 11.4f, o.y + 4, 3.6f, 12}, 1, col);
        }
        break;
    case PART_MUTE:
        POLY(0, 3, 7.5f, 6, 7.5f, 10, 4, 10, 16, 6, 12.5f, 3, 12.5f);
        if (in->muted || in->volume <= 0) {
            POLY(1.5f, 13, 8, 17, 12);
            POLY(1.5f, 17, 8, 13, 12);
        } else {
            arc(c, o.x + 10, o.y + 10, 3.6f, -.8f, .8f, 1.5f, col);
            if (in->volume > .5)
                arc(c, o.x + 10, o.y + 10, 6.6f, -.8f, .8f, 1.5f, col);
        }
        break;
    case PART_CAPTIONS:
        POLY(1.5f, 2.5f, 4.5f, 17.5f, 4.5f, 17.5f, 15.5f, 2.5f, 15.5f, 2.5f, 4.5f);
        POLY(1.5f, 5.5f, 9, 9, 9);
        POLY(1.5f, 11, 9, 14.5f, 9);
        POLY(1.5f, 5.5f, 12, 12, 12);
        if (in->captions == 2)
            pill(c, (Rect){o.x + 5, o.y + 18, 10, 2}, 1, col);
        break;
    case PART_PIP:
        POLY(1.5f, 9, 15.5f, 2.5f, 15.5f, 2.5f, 4.5f, 17.5f, 4.5f, 17.5f, 8);
        pill(c, (Rect){o.x + 11, o.y + 10.5f, 7.5f, 6}, 1, col);
        break;
    case PART_FULL:
        POLY(1.6f, 3.5f, 7.5f, 3.5f, 3.5f, 7.5f, 3.5f);
        POLY(1.6f, 12.5f, 3.5f, 16.5f, 3.5f, 16.5f, 7.5f);
        POLY(1.6f, 16.5f, 12.5f, 16.5f, 16.5f, 12.5f, 16.5f);
        POLY(1.6f, 7.5f, 16.5f, 3.5f, 16.5f, 3.5f, 12.5f);
        break;
    default:
        break;
    }
}

/**
 * Draw a slider: the track, what is loaded, what is behind, and the knob.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param at (f64) 0 to 1
 * @param have (f64) 0 to 1
 * @param col (Color)
 * @return (void)
 */
static void slider(Canvas* c, Rect r, f64 at, f64 have, Color col) {
    const f32 y = roundf(r.y + r.h / 2) - 2;
    const f32 k = (f32)CLAMP(at, 0, 1) * r.w, h = (f32)CLAMP(have, 0, 1) * r.w;
    Color faint = col, some = col;
    faint.a = .28f;
    some.a  = .3f;
    pill(c, (Rect){r.x, y, r.w, 4}, 2, faint);
    if (h > k)
        pill(c, (Rect){r.x, y, h, 4}, 2, some);
    if (k > 0)
        pill(c, (Rect){r.x, y, MAX(k, 4), 4}, 2, col);
    pill(c, (Rect){r.x + k - 6, y - 4, 12, 12}, 6, col);
}

/**
 * Draw the controls.
 * @param v (View*)
 * @param e (Element*)
 * @param c (Canvas*)
 * @param r (Rect) content box
 * @return (void)
 */
static void bar_paint(View* v, Element* e, Canvas* c, Rect r) {
    const Bar b      = bar_of(v, e, r);
    const bool video = e->tag == T_video, dark = style(e) && style(e)->dark;
    const Color ink = video || dark ? grey(1, 1) : grey(.13f, 1);
    if (video) {
        const f32 h  = MIN(r.h, BAR_H + 36);
        GradStop s[] = {{0, grey(0, 0)}, {1, grey(0, .72f)}};
        Paint k      = {.kind   = PAINT_LINEAR,
                        .p0     = {0, r.y + r.h - h},
                        .p1     = {0, r.y + r.h},
                        .stops  = s,
                        .nstops = 2,
                        .xf     = MAT_ID};
        canvas_fill_rect(c, (Rect){r.x, r.y + r.h - h, r.w, h}, &k);
    } else
        pill(c, r, MIN(r.h / 2, 27), dark ? grey(.2f, 1) : grey(.94f, 1));
    for (int i = PART_PLAY; i < PART_COUNT; i++)
        if (b.r[i].w > 0)
            sign(c, (Part)i, &b.in, b.r[i], ink);
    if (b.r[PART_TIME].w > 0)
        draw_label(v, c, e->style, str_c(b.time), b.r[PART_TIME], ink, 0, false);
    const f64 d = isfinite(b.in.duration) && b.in.duration > 0 ? b.in.duration : 0;
    if (b.r[PART_SEEK].w > 0)
        slider(c, b.r[PART_SEEK], d > 0 ? b.in.time / d : b.in.live, d > 0 ? b.in.buffered / d : 0,
               ink);
    if (b.r[PART_VOLUME].w > 0) {
        Rect k = b.r[PART_VOLUME];
        k.w -= 14;
        slider(c, k, b.in.muted ? 0 : b.in.volume, 0, ink);
    }
}

typedef struct Lines {
    View* v;
    Canvas* c;
    ComputedStyle* cs;
    Rect r;
    int n, all;
} Lines;

/**
 * Draw, or count, one line of the captions.
 * @param ud (void*) Lines
 * @param line (Str)
 * @return (void)
 */
static void caption_line(void* ud, Str line) {
    Lines* l = ud;
    if (!l->c) {
        l->all++;
        return;
    }
    const f32 h = l->cs->font_size * 1.35f, y = l->r.y + l->r.h - h * (f32)(l->all - l->n);
    l->n++;
    if (l->n > l->all || y < l->r.y || line.n == 0)
        return;
    const f32 w  = MIN(label_width(l->v, l->cs, line, false) + h * .6f, l->r.w);
    const Rect r = {l->r.x + (l->r.w - w) / 2, y, w, h};
    pill(l->c, r, 3, grey(0, .75f));
    draw_label(l->v, l->c, l->cs, line, r, grey(1, 1), 1, false);
}

/**
 * Draw the captions of now at the bottom of a video.
 * @param v (View*)
 * @param e (Element*)
 * @param c (Canvas*)
 * @param r (Rect) content box
 * @param bar (bool) the controls are there
 * @return (void)
 */
static void captions_paint(View* v, Element* e, Canvas* c, Rect r, bool bar) {
    if (!e->style || r.w < 80)
        return;
    ComputedStyle cs = *style(e);
    cs.font_size     = CLAMP(r.h * .055f, 11, 44);
    Lines l          = {.v = v, .cs = &cs};
    l.r              = (Rect){r.x + r.w * .05f, r.y, r.w * .9f, r.h - (bar ? BAR_H : r.h * .05f)};
    web_av_captions(e, caption_line, &l);
    l.c = c;
    if (l.all)
        web_av_captions(e, caption_line, &l);
}

/**
 * Say something in the middle of a dark video.
 * @param v (View*)
 * @param e (Element*)
 * @param c (Canvas*)
 * @param r (Rect)
 * @param title (Str)
 * @param more (Str)
 * @return (void)
 */
static void say(View* v, Element* e, Canvas* c, Rect r, Str title, Str more) {
    Paint k = paint_color(grey(.08f, 1));
    canvas_fill_rect(c, r, &k);
    if (!e->style || r.h < 40)
        return;
    ComputedStyle cs = *style(e);
    cs.font_size     = CLAMP(r.w / 28, 10, 17);
    const f32 h      = cs.font_size * 1.5f;
    const Rect at    = {r.x + 8, r.y + r.h / 2 - h, r.w - 16, h};
    draw_label(v, c, &cs, title, at, grey(1, 1), 1, true);
    cs.font_size *= .85f;
    draw_label(v, c, &cs, more, (Rect){at.x, at.y + h, at.w, h}, grey(.75f, 1), 1, false);
}

/**
 * Draw a large play button in the middle of a video that waits for the user.
 * @param c (Canvas*)
 * @param r (Rect)
 * @return (void)
 */
static void start_button(Canvas* c, Rect r) {
    const f32 k = MIN(28, MIN(r.w, r.h) / 4), x = r.x + r.w / 2, y = r.y + r.h / 2;
    const Color col = grey(1, 1);
    const Point o   = {x, y};
    if (k < 8)
        return;
    pill(c, (Rect){x - k, y - k, 2 * k, 2 * k}, k, grey(0, .55f));
    POLY(0, -k * .3f, -k * .45f, k * .5f, 0, -k * .3f, k * .45f);
}

/**
 * Tell whether the controls of a video are to be seen: the mouse has just moved on it, it stands
 * still, or the keyboard is on it.
 * @param v (View*)
 * @param e (Element*)
 * @param in (const AvInfo*)
 * @return (bool)
 */
static bool bar_shows(View* v, Element* e, const AvInfo* in) {
    const Pointer* q = root_of(v->p)->ptr;
    if (!media_ui_controls(e) || in->locked || (in->failed && e->tag == T_video))
        return false;
    if (e->tag == T_audio || in->paused || in->pip || (v->focus == e && v->focus_visible))
        return true;
    return q && ((q->drag == DRAG_PLAYER && q->drag_el == e) ||
                 (q->player == e && now_ms() - q->player_t < PLAYER_SHOW_MS));
}

/**
 * Paint all that lies over, or stands for, the picture of an audio or video element.
 * @param v (View*)
 * @param e (Element*)
 * @param c (Canvas*)
 * @param r (Rect) content box
 * @return (void)
 */
void media_ui_paint(View* v, Element* e, Canvas* c, Rect r) {
    AvInfo in     = {.paused = true, .duration = NAN};
    const bool on = web_av_info(e, &in);
    if (on && in.locked) {
        say(v, e, c, r, S("This video is protected"),
            S("It needs a licensed module (DRM) that this browser does not have."));
        return;
    }
    if (in.pip)
        say(v, e, c, r, S("Playing in the small window"), S(""));
    else if (in.again && e->tag == T_video && media_ui_controls(e) && isnan(in.duration))
        say(v, e, c, r, S("This video cannot be played"), S("Click to try again"));
    else if (in.again && e->tag == T_video && media_ui_controls(e)) {
        char at[48], time[24];
        clock_text(in.time, time, sizeof time);
        snprintf(at, sizeof at, "It stopped at %s", time);
        say(v, e, c, r, S("Click to try again"), str_c(at));
    } else if (in.failed && e->tag == T_video && media_ui_controls(e))
        say(v, e, c, r, S("This video cannot be played"), S(""));
    const bool bar = bar_shows(v, e, &in);
    if (e->tag == T_video)
        captions_paint(v, e, c, r, bar);
    if (bar)
        bar_paint(v, e, c, r);
    if (bar && e->tag == T_video && in.paused && !in.started && !in.failed && !in.pip)
        start_button(c, r);
}

/**
 * Return where the button is that puts the video under the mouse into the small window, in the
 * coordinates of the viewport; false when there is none.
 * @param v (View*)
 * @param q (const Pointer*)
 * @param out (Rect*)
 * @return (bool)
 */
static bool pip_button(View* v, const Pointer* q, Rect* out) {
    AvInfo in;
    Rect r;
    f32 w, h;
    Element* e = q ? q->player : NULL;
    if (!e || e->n.doc != v->doc || e->tag != T_video || now_ms() - q->player_t > PLAYER_SHOW_MS ||
        q->buttons || !web_av_info(e, &in) || !in.may_pip || in.pip || in.locked || in.paused ||
        !in.audio || media_ui_controls(e) || !content_on_page(e, &r))
        return false;
    page_view_size(v->p, &w, &h);
    r = rect_intersect((Rect){r.x - v->sx, r.y - v->sy, r.w, r.h}, (Rect){0, 0, w, h});
    if (r.w < PIP_MIN_W || r.h < PIP_MIN_H)
        return false;
    *out = (Rect){roundf(r.x + r.w - PIP_W - 10), roundf(r.y + (r.h - PIP_H) / 2), PIP_W, PIP_H};
    return true;
}

/**
 * Paint what lies over the whole document; the corner of the viewport is at 0, 0.
 * @param v (View*)
 * @param c (Canvas*)
 * @return (void)
 */
void media_ui_overlay(View* v, Canvas* c) {
    Rect r;
    Pointer* q = root_of(v->p)->ptr;
    if (!pip_button(v, q, &r))
        return;
    q->sign_due = q->player_t + PLAYER_SHOW_MS;
    pill(c, r, 8, grey(0, .62f));
    sign(c, PART_PIP, &(AvInfo){0}, r, grey(1, 1));
}

/**
 * Have a document painted again.
 * @param e (const Element*) in it
 * @return (void)
 */
static void repaint(const Element* e) {
    View* v = view_of(e->n.doc);
    if (v)
        v->force = true;
    if (v && !v->dead)
        page_mark_dirty(root_of(v->p));
}

typedef struct Under {
    Element* e;
} Under;

/**
 * Hit test callback: remember the topmost video.
 * @param ud (void*) Under
 * @param e (Element*)
 * @return (void)
 */
static void find_video(void* ud, Element* e) {
    Under* u = ud;
    if (!u->e && plays(e) && e->tag == T_video)
        u->e = e;
}

/**
 * Note which video or audio is under the mouse, also below other things of the page.
 * @param top (Page*)
 * @param s (const Spot*)
 * @param real (bool) the mouse has moved
 * @return (void)
 */
void media_ui_hover(Page* top, const Spot* s, bool real) {
    Pointer* q = pointer_of(top);
    Under u    = {0};
    if (s && plays(s->el))
        u.e = s->el;
    else if (s && real && s->v->web && web_av_any(s->v->web))
        hit_test_all(s->v->l, s->x + s->v->sx, s->y + s->v->sy, find_video, &u);
    else if (s && !real)
        return;
    if (q->player && q->player != u.e)
        repaint(q->player);
    q->player = u.e;
    if (!u.e || !real)
        return;
    if (now_ms() - q->player_t > 100)
        repaint(u.e);
    q->player_t = now_ms();
}

/**
 * Hide what is only there for a moment; returns when that will be, or INFINITY.
 * @param top (Page*)
 * @param now (f64)
 * @return (f64)
 */
f64 media_ui_wake(Page* top, f64 now) {
    Pointer* q = top->ptr;
    if (!q || !q->player || !q->player_t)
        return INFINITY;
    if (now < q->player_t + PLAYER_SHOW_MS)
        return q->player_t + PLAYER_SHOW_MS;
    q->player_t = 0;
    repaint(q->player);
    return INFINITY;
}

/**
 * Set the place or the volume that the held slider stands for.
 * @param e (Element*)
 * @param b (const Bar*)
 * @param p (Part)
 * @param x (f32)
 * @return (void)
 */
static void slide(Element* e, const Bar* b, Part p, f32 x) {
    const Rect r = b->r[p];
    const f64 at = CLAMP((x - r.x) / (p == PART_VOLUME ? r.w - 14 : r.w), 0, 1);
    if (p == PART_VOLUME)
        web_av_do(e, AV_VOLUME, at);
    else if (isfinite(b->in.duration))
        web_av_do(e, AV_SEEK, at * b->in.duration);
}

/**
 * Take a press on the controls or on the button of a video, of which the page learns nothing.
 * @param top (Page*)
 * @param s (const Spot*)
 * @return (bool) true: it was one
 */
bool media_ui_press(Page* top, const Spot* s) {
    Pointer* q = pointer_of(top);
    Element* e = s->el;
    View* v    = s->v;
    Rect r;
    AvInfo in     = {.paused = true};
    const int was = q->buttons;
    q->buttons    = 0;
    const bool pip =
        pip_button(v, q, &r) && s->x >= r.x && s->y >= r.y && s->x < r.x + r.w && s->y < r.y + r.h;
    q->buttons = was;
    if (pip) {
        q->drag        = DRAG_PLAYER;
        q->drag_v      = v;
        q->drag_el     = q->player;
        q->player_part = PART_NONE;
        web_av_do(q->player, AV_PIP, 1);
        return true;
    }
    if (!media_ui_controls(e) || !s->hit.box)
        return false;
    web_av_info(e, &in);
    if (!bar_shows(v, e, &in))
        return false;
    const Bar b  = bar_of(v, e, box_content_rect(s->hit.box));
    const Part p = part_at(&b, s->hit.x, s->hit.y);
    if (p == PART_NONE && (e->tag == T_video && s->hit.y < b.all.y))
        return false;
    static const AvDo does[PART_COUNT] = {[PART_PLAY]     = AV_TOGGLE,
                                          [PART_MUTE]     = AV_MUTE,
                                          [PART_CAPTIONS] = AV_CAPTIONS,
                                          [PART_PIP]      = AV_PIP,
                                          [PART_FULL]     = AV_FULLSCREEN};
    q->drag                            = DRAG_PLAYER;
    q->drag_v                          = v;
    q->drag_el                         = e;
    q->drag_off                        = s->hit.x - s->x;
    q->player_part                     = p;
    keep(e);
    focus_set(v, e, FOCUS_MOUSE);
    if (p == PART_SEEK || p == PART_VOLUME)
        slide(e, &b, p, s->hit.x);
    else if (p != PART_NONE && p != PART_TIME)
        web_av_do(e, does[p], -1);
    repaint(e);
    drop(e);
    return true;
}

/**
 * Go on with a slider that is held.
 * @param v (View*)
 * @param q (Pointer*)
 * @param x (f32) of the mouse in the viewport
 * @return (void)
 */
void media_ui_drag(View* v, Pointer* q, f32 x) {
    Element* e = q->drag_el;
    Box* b     = e ? box_of(&e->n) : NULL;
    if (!b || (q->player_part != PART_SEEK && q->player_part != PART_VOLUME))
        return;
    const Bar bar = bar_of(v, e, box_content_rect(b));
    slide(e, &bar, (Part)q->player_part, x + q->drag_off);
}

/**
 * What a click on the picture of a video with controls does: play or pause, twice: full screen.
 * @param e (Element*)
 * @param clicks (int)
 * @return (void)
 */
void media_ui_click(Element* e, int clicks) {
    if (!media_ui_controls(e) || e->tag != T_video)
        return;
    if (clicks == 2)
        web_av_do(e, AV_FULLSCREEN, 0);
    web_av_do(e, AV_TOGGLE, 0);
}

/**
 * A key for the controls that have the focus; false when it means nothing there.
 * @param e (Element*)
 * @param k (const KeyInfo*)
 * @return (bool)
 */
bool media_ui_key(Element* e, const KeyInfo* k) {
    AvInfo in;
    if (!media_ui_controls(e) || k->ctrl || k->meta || k->alt || !web_av_info(e, &in))
        return false;
    if (str_eq(k->key, S(" ")))
        web_av_do(e, AV_TOGGLE, 0);
    else if (str_eq(k->key, S("ArrowLeft")))
        web_av_do(e, AV_SKIP, -5);
    else if (str_eq(k->key, S("ArrowRight")))
        web_av_do(e, AV_SKIP, 5);
    else if (str_eq(k->key, S("ArrowUp")))
        web_av_do(e, AV_VOLUME, in.volume + .1);
    else if (str_eq(k->key, S("ArrowDown")))
        web_av_do(e, AV_VOLUME, in.volume - .1);
    else if (str_eq(k->key, S("Home")))
        web_av_do(e, AV_SEEK, 0);
    else if (str_eq(k->key, S("m")))
        web_av_do(e, AV_MUTE, -1);
    else if (str_eq(k->key, S("f")) && e->tag == T_video)
        web_av_do(e, AV_FULLSCREEN, 0);
    else
        return false;
    repaint(e);
    return true;
}

/**
 * Tell how large a video is shown, in device pixels.
 * @param p (Page*)
 * @param e (Element*)
 * @param w (int*)
 * @param h (int*)
 * @return (bool) false: none of it is to be seen
 */
bool page_video_box(Page* p, Element* e, int* w, int* h) {
    Page* top = root_of(p);
    View* v   = view_of(e->n.doc);
    Rect r;
    *w = *h = 0;
    if (!live(v) || top->hidden || !e->n.in_document || !content_on_page(e, &r))
        return false;
    const f32 k = top->dpr * top->zoom;
    *w          = (int)ceilf(MIN(r.w * k, 16384));
    *h          = (int)ceilf(MIN(r.h * k, 16384));
    if (style(e) && style(e)->visibility != 0)
        return false;
    for (int depth = 0; depth <= MAX_FRAME_DEPTH; depth++) {
        f32 vw, vh;
        Rect at;
        page_view_size(v->p, &vw, &vh);
        r = rect_intersect((Rect){r.x - v->sx, r.y - v->sy, r.w, r.h}, (Rect){0, 0, vw, vh});
        if (r.w <= 0 || r.h <= 0)
            return false;
        Element* f = v->p->frame_el;
        if (!is_inner(v->p))
            return true;
        v = v->p->parent->v;
        if (!live(v) || !f || !content_on_page(f, &at))
            return false;
        r.x += at.x;
        r.y += at.y;
    }
    return false;
}

/**
 * Something about what plays has changed: tell the host.
 * @param p (Page*)
 * @return (void)
 */
void page_media_changed(Page* p) {
    Page* top = root_of(p);
    if (!top->dead && top->h.media)
        top->h.media(top->h.ud);
}

/**
 * Tell the host that a page wants protected video.
 * @param p (Page*)
 * @return (void)
 */
void page_protected_media(Page* p) {
    Page* top = root_of(p);
    if (!top->dead && top->h.protected_media)
        top->h.protected_media(top->h.ud);
}

/**
 * Give the host a picture for the small window; NULL: that is over.
 * @param p (Page*)
 * @param e (Element*)
 * @param f (struct MediaFrame*)
 * @return (void)
 */
void page_pip(Page* p, Element* e, struct MediaFrame* f) {
    Page* top = root_of(p);
    if (top->h.pip)
        top->h.pip(top->h.ud, e, f);
}

/**
 * Return what plays in a tab, else what did last and could go on; NULL when nothing did.
 * @param p (Page*)
 * @param in (Page**) the page it is in, may be NULL
 * @return (Element*)
 */
Element* page_media(Page* p, Page** in) {
    Element* best = NULL;
    int rank      = 0;
    if (!p || p->dead)
        return NULL;
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++) {
        View* v    = vs.p[i];
        Element* e = live(v) && v->web ? web_av_current(v->web) : NULL;
        AvInfo a;
        if (!e || !web_av_info(e, &a))
            continue;
        const int r = a.pip ? 4 : !av_heard(&a) ? 1 : !a.paused ? 3 : 2;
        if (r <= rank)
            continue;
        rank = r;
        best = e;
        if (in)
            *in = v->p;
    }
    vec_free(&vs);
    return best;
}

/**
 * Return the window in a tab whose Web Audio is heard, or was until the user paused it.
 * @param p (Page*)
 * @param out (AvInfo*)
 * @return (Web*) or NULL
 */
static Web* audio_of(Page* p, AvInfo* out) {
    Web* best   = NULL;
    ViewList vs = {0};
    if (!p || p->dead)
        return NULL;
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n && !(best && !out->paused); i++)
        if (live(vs.p[i]) && vs.p[i]->web && web_audio_info(vs.p[i]->web, out))
            best = vs.p[i]->web;
    vec_free(&vs);
    return best;
}

/**
 * Say what a tab plays: an element, else Web Audio.
 * @param p (Page*)
 * @param out (AvInfo*)
 * @param e (Element**) the element or NULL; may be NULL
 * @return (bool) false: nothing
 */
bool page_media_info(Page* p, AvInfo* out, Element** e) {
    if (e)
        *e = NULL;
    if (p && !p->dead && p->far)
        return far_media_info(far_player(p), out);
    Element* found = page_media(p, NULL);
    if (found && !web_av_info(found, out))
        found = NULL;
    AvInfo sound;
    if ((!found || !av_heard(out)) && audio_of(p, &sound)) {
        *out = sound;
        return true;
    }
    if (e)
        *e = found;
    return found;
}

/**
 * Do what the user asked of what a tab plays.
 * @param p (Page*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void page_media_do(Page* p, AvDo what, f64 v) {
    if (p && !p->dead && p->far) {
        far_media_do(far_player(p), what, v);
        return;
    }
    const bool by_key = what & AV_BY_KEY;
    what              = (AvDo)(what & ~AV_BY_KEY);
    AvInfo in;
    Element* e = NULL;
    if (!page_media_info(p, &in, &e))
        return;
    Web* w = e ? web_av_owner(e) : audio_of(p, &in);
    if (by_key && w && web_session_key(w, &what, v, in.paused))
        return;
    if (e) {
        web_av_do(e, what, v);
        return;
    }
    if (w && (what == AV_TOGGLE || what == AV_PLAY || what == AV_PAUSE || what == AV_STOP))
        web_audio_hold(w, what == AV_PAUSE || what == AV_STOP || (what == AV_TOGGLE && !in.paused));
}

/**
 * Tell whether something plays in a tab that is heard, or seen above other windows.
 * @param p (Page*)
 * @return (bool)
 */
bool page_media_live(Page* p) {
    bool on     = false;
    ViewList vs = {0};
    if (!p || p->dead)
        return false;
    if (p->far)
        return far_media_live(far_player(p));
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n && !on; i++)
        on = live(vs.p[i]) && vs.p[i]->web && web_av_live(vs.p[i]->web);
    vec_free(&vs);
    return on;
}

/**
 * Tell whether an element of a tab has a player.
 * @param p (Page*)
 * @param e (const Element*) only compared: it may be gone
 * @return (bool)
 */
bool page_media_has(Page* p, const Element* e) {
    bool has    = false;
    ViewList vs = {0};
    if (!p || p->dead || !e)
        return false;
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n && !has; i++)
        has = live(vs.p[i]) && vs.p[i]->web && web_av_has(vs.p[i]->web, e);
    vec_free(&vs);
    return has;
}

/**
 * Say what a certain player of a tab does.
 * @param p (Page*) the tab
 * @param e (Element*) as PageHost.pip had it
 * @param out (AvInfo*)
 * @return (bool)
 */
bool page_player_info(Page* p, Element* e, AvInfo* out) {
    return p && p->far ? far_media_info(far_player(p), out) : e && web_av_info(e, out);
}

/**
 * Have a certain player of a tab do something.
 * @param p (Page*) the tab
 * @param e (Element*) as PageHost.pip had it
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void page_player_do(Page* p, Element* e, AvDo what, f64 v) {
    if (p && p->far)
        far_media_do(far_player(p), what, v);
    else if (e != (Element*)(void*)p)
        web_av_do(e, what, v);
}

/**
 * Tell a page how large the small window is that shows a player of it.
 * @param p (Page*) the tab
 * @param e (Element*) as PageHost.pip had it
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void page_pip_size(Page* p, Element* e, int w, int h) {
    if (p && p->far)
        far_post(far_player(p)->far, (FmCall){.what = FAR_PIP_SIZE, .a = (u32)w, .b = (u32)h});
    else if (e != (Element*)(void*)p)
        web_av_pip_size(e, w, h);
}
