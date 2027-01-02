#include "css_int.h"
#include "m4.h"
#include "cssc.h"
#include <math.h>

/**
 * Append a C string.
 * @param b (Buf*)
 * @param z (const char*)
 * @return (void)
 */
static void put(Buf* b, const char* z) { buf_puts(b, str_c(z)); }

static _Thread_local f64 zoomed = 1;

/**
 * Append a length in px with the zoom of the current element taken out.
 * @param b (Buf*)
 * @param v (f64)
 * @return (void)
 */
static void put_px(Buf* b, f64 v) {
    css_put_num(b, zoomed != 1 ? (f64)(f32)(v / zoomed) : v);
    put(b, "px");
}

/**
 * Append the name of a keyword.
 * @param b (Buf*)
 * @param kw (u16)
 * @return (void)
 */
static void put_kw(Buf* b, u16 kw) { buf_puts(b, kw_str(kw)); }

/**
 * Append a computed length.
 * @param b (Buf*)
 * @param l (Len)
 * @return (void)
 */
void put_len(Buf* b, Len l) {
    if (len_sized(l)) {
        put(b, "calc-size(");
        const CalcNode* n = l.calc;
        l.calc            = NULL;
        if (l.kind == LEN_PX)
            put(b, "any");
        else
            put_len(b, l);
        put(b, ", ");
        calc_put_bare(b, n);
        buf_putc(b, ')');
        return;
    }
    switch (l.kind) {
    case LEN_AUTO:
        put(b, "auto");
        break;
    case LEN_PX:
        put_px(b, l.v);
        break;
    case LEN_PCT:
        css_put_num(b, l.pct);
        buf_putc(b, '%');
        break;
    case LEN_CALC:
        if (l.calc) {
            calc_put(b, l.calc, true);
            break;
        }
        put(b, "calc(");
        css_put_num(b, l.pct);
        put(b, l.v < 0 ? "% - " : "% + ");
        put_px(b, fabsf(l.v));
        buf_putc(b, ')');
        break;
    case LEN_NONE:
        put(b, "none");
        break;
    case LEN_NORMAL:
        put(b, "normal");
        break;
    case LEN_MIN_CONTENT:
        put(b, "min-content");
        break;
    case LEN_MAX_CONTENT:
        put(b, "max-content");
        break;
    case LEN_FIT_CONTENT:
    case LEN_STRETCH: {
        put(b, l.kind == LEN_STRETCH ? "stretch" : "fit-content");
        if (!len_has_arg(l) && !l.calc)
            break;
        buf_putc(b, '(');
        put_len(b, (Len){.kind = l.calc || (l.v != 0 && l.pct != 0) ? LEN_CALC
                                 : l.pct != 0                       ? LEN_PCT
                                                                    : LEN_PX,
                         .v    = l.v,
                         .pct  = l.pct,
                         .calc = l.calc});
        buf_putc(b, ')');
        break;
    }
    case LEN_CONTENT:
        put(b, "content");
        break;
    case LEN_FR:
        css_put_num(b, l.v);
        put(b, "fr");
        break;
    }
}

/**
 * Report whether two lengths are equal, comparing calculations by their text.
 * @param a (Len)
 * @param b (Len)
 * @return (bool)
 */
static bool len_same(Len a, Len b) {
    if (a.kind != b.kind || a.v != b.v || a.pct != b.pct || !a.calc != !b.calc)
        return false;
    if (!a.calc)
        return true;
    Buf x = {0}, y = {0};
    put_len(&x, a);
    put_len(&y, b);
    bool r = str_eq(buf_str(&x), buf_str(&y));
    buf_free(&x);
    buf_free(&y);
    return r;
}

/**
 * Report whether two styles have the same transform functions.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
bool style_transform_same(const ComputedStyle* a, const ComputedStyle* b) {
    if (a->ntransform != b->ntransform)
        return false;
    for (int i = 0; i < a->ntransform; i++) {
        const Transform *x = &a->transform[i], *y = &b->transform[i];
        if (x->kind != y->kind || memcmp(x->v, y->v, sizeof x->v) || !len_same(x->lx, y->lx) ||
            !len_same(x->ly, y->ly))
            return false;
    }
    return true;
}

/**
 * Append two lengths, or one when they are equal.
 * @param b (Buf*)
 * @param x (Len)
 * @param y (Len)
 * @return (void)
 */
static void put_pair(Buf* b, Len x, Len y) {
    put_len(b, x);
    if (!len_same(x, y)) {
        buf_putc(b, ' ');
        put_len(b, y);
    }
}

/**
 * Append an atom as an identifier.
 * @param b (Buf*)
 * @param a (Atom)
 * @return (void)
 */
static void put_name(Buf* b, Atom a) { css_put_ident(b, atom_str(a)); }

/**
 * Append an image; anything but a URL gives `none`, as gradients are kept as text.
 * @param b (Buf*)
 * @param im (const CssImage*)
 * @return (void)
 */
static void put_image(Buf* b, const CssImage* im) {
    if (im->kind != IMG_URL) {
        put(b, im->kind == IMG_NONE && im->url.p ? "url(\"\")" : "none");
        return;
    }
    put(b, "url(");
    css_put_string(b, im->url);
    buf_putc(b, ')');
}

static const char* const box_names[] = {"border-box",  "padding-box",     "content-box", "text",
                                        "fill-box",    "stroke-box",      "view-box",    "no-clip",
                                        "border-area", "border-area text"};

/**
 * Append the name of a blend mode.
 * @param b (Buf*)
 * @param v (u8)
 * @return (void)
 */
static void put_blend(Buf* b, u8 v) {
    static const struct {
        u8 b;
        const char* s;
    } t[] = {{BLEND_SRC_OVER, "normal"},
             {BLEND_MULTIPLY, "multiply"},
             {BLEND_SCREEN, "screen"},
             {BLEND_OVERLAY, "overlay"},
             {BLEND_DARKEN, "darken"},
             {BLEND_LIGHTEN, "lighten"},
             {BLEND_COLOR_DODGE, "color-dodge"},
             {BLEND_COLOR_BURN, "color-burn"},
             {BLEND_HARD_LIGHT, "hard-light"},
             {BLEND_SOFT_LIGHT, "soft-light"},
             {BLEND_DIFFERENCE, "difference"},
             {BLEND_EXCLUSION, "exclusion"},
             {BLEND_HUE, "hue"},
             {BLEND_SATURATION, "saturation"},
             {BLEND_COLOR, "color"},
             {BLEND_LUMINOSITY, "luminosity"},
             {BLEND_PLUS, "plus-lighter"}};

    for (size_t i = 0; i < ARRAY_LEN(t); i++)
        if (t[i].b == v) {
            put(b, t[i].s);
            return;
        }
}

/**
 * Append the part of a background or mask layer that belongs to a longhand.
 * @param b (Buf*)
 * @param prop (int)
 * @param l (const BgLayer*)
 * @return (void)
 */
static void put_layer(Buf* b, int prop, const BgLayer* l) {
    static const char *const rep[]         = {"repeat", "no-repeat", "space", "round"},
                             *const att[]  = {"scroll", "fixed", "local"},
                             *const comp[] = {"add", "subtract", "intersect", "exclude"};
    switch (prop) {
    case PROP_background_image:
    case PROP_mask_image:
        put_image(b, &l->img);
        break;
    case PROP_background_position_x:
        put_len(b, l->pos_x);
        break;
    case PROP_background_position_y:
        put_len(b, l->pos_y);
        break;
    case PROP_mask_position:
        put_len(b, l->pos_x);
        buf_putc(b, ' ');
        put_len(b, l->pos_y);
        break;
    case PROP_background_size:
    case PROP_mask_size:
        if (l->size_kw) {
            put(b, l->size_kw == 1 ? "cover" : "contain");
            break;
        }
        put_len(b, l->size_w);
        if (l->size_h.kind != LEN_AUTO || l->size_w.kind != LEN_AUTO) {
            buf_putc(b, ' ');
            put_len(b, l->size_h);
        }
        break;
    case PROP_background_repeat:
    case PROP_mask_repeat:
        if (l->repeat_x == l->repeat_y)
            put(b, rep[l->repeat_x]);
        else if (l->repeat_x == 0 && l->repeat_y == 1)
            put(b, "repeat-x");
        else if (l->repeat_x == 1 && l->repeat_y == 0)
            put(b, "repeat-y");
        else {
            put(b, rep[l->repeat_x]);
            buf_putc(b, ' ');
            put(b, rep[l->repeat_y]);
        }
        break;
    case PROP_background_attachment:
        put(b, att[l->attach]);
        break;
    case PROP_background_origin:
    case PROP_mask_origin:
        put(b, box_names[l->origin]);
        break;
    case PROP_background_clip:
    case PROP_mask_clip:
        put(b, box_names[l->clip]);
        break;
    case PROP_background_blend_mode:
        put_blend(b, l->blend);
        break;
    default:
        put(b, comp[l->blend]);
    }
}

/**
 * Append a shadow list; only box shadows have a spread.
 * @param b (Buf*)
 * @param s (const Shadow*)
 * @param n (int)
 * @param box (bool)
 * @return (void)
 */
static void put_shadows(Buf* b, const Shadow* s, int n, bool box) {
    if (!n) {
        put(b, "none");
        return;
    }
    for (int i = 0; i < n; i++) {
        if (i)
            put(b, ", ");
        css_serialize_color(s[i].c, b);
        buf_putc(b, ' ');
        put_px(b, s[i].x);
        buf_putc(b, ' ');
        put_px(b, s[i].y);
        buf_putc(b, ' ');
        put_px(b, s[i].blur);
        if (box) {
            buf_putc(b, ' ');
            put_px(b, s[i].spread);
        }
        if (s[i].inset)
            put(b, " inset");
    }
}

/**
 * Append an easing function, by name where it has one.
 * @param b (Buf*)
 * @param t (const Timing*)
 * @return (void)
 */
static void put_timing(Buf* b, const Timing* t) {
    static const struct {
        const char* s;
        f32 p[4];
    } named[] = {{"linear", {0, 0, 1, 1}},
                 {"ease", {.25f, .1f, .25f, 1}},
                 {"ease-in", {.42f, 0, 1, 1}},
                 {"ease-out", {0, 0, .58f, 1}},
                 {"ease-in-out", {.42f, 0, .58f, 1}}};

    for (size_t i = 0; i < ARRAY_LEN(named); i++)
        if (t->kind == 0 && !memcmp(named[i].p, t->v, sizeof t->v)) {
            put(b, named[i].s);
            return;
        }
    if (t->kind == 1) {
        static const char* const jump[] = {", start)", ")", ", jump-none)", ", jump-both)"};
        buf_printf(b, "steps(%d%s", t->steps, jump[t->jump & 3]);
    } else if (t->kind == 2) {
        put(b, "linear(");
        for (int i = 0; i < t->npts; i++) {
            if (i)
                put(b, ", ");
            css_put_num(b, (f64)t->pts[i].y);
            buf_putc(b, ' ');
            css_put_num(b, (f64)t->pts[i].x * 100);
            buf_putc(b, '%');
        }
        buf_putc(b, ')');
    } else {
        put(b, "cubic-bezier(");
        for (int i = 0; i < 4; i++) {
            if (i)
                put(b, ", ");
            css_put_num(b, (f64)t->v[i]);
        }
        buf_putc(b, ')');
    }
}

/**
 * Append a transition longhand, one item per item the author gave.
 * @param b (Buf*)
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @return (void)
 */
static void put_transition(Buf* b, const ComputedStyle* cs, int prop) {
    static const Transition dflt = {.prop = 0xFFFF, .tf = {.v = {.25f, .1f, .25f, 1}}};
    if (cs->transitions && !cs->ntransitions && prop == PROP_transition_property) {
        put(b, "none");
        return;
    }
    int n = cs->ntransitions ? cs_priv(cs)->trans_len[prop - PROP_transition_property] : 1;
    for (int i = 0; i < MAX(n, 1); i++) {
        const Transition* t =
            cs->ntransitions ? &cs->transitions[i < cs->ntransitions ? i : 0] : &dflt;
        if (i)
            put(b, ", ");
        switch (prop) {
        case PROP_transition_property:
            if (t->prop == 0xFFFF)
                put(b, "all");
            else if (t->prop == 0xFFFE)
                put_name(b, t->custom);
            else
                buf_puts(b, css_prop_name(t->prop));
            break;
        case PROP_transition_duration:
            css_put_num(b, t->dur);
            buf_putc(b, 's');
            break;
        case PROP_transition_timing_function:
            put_timing(b, &t->tf);
            break;
        case PROP_transition_delay:
            css_put_num(b, t->delay);
            buf_putc(b, 's');
            break;
        default:
            put(b, t->discrete ? "allow-discrete" : "normal");
        }
    }
}

/**
 * Append an animation longhand, one item per item the author gave.
 * @param b (Buf*)
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @return (void)
 */
static void put_animation(Buf* b, const ComputedStyle* cs, int prop) {
    static const char *const dir[] = {"normal", "reverse", "alternate", "alternate-reverse"},
                             *const fill[] = {"none", "forwards", "backwards", "both"},
                             *const comp[] = {"replace", "add", "accumulate"};
    static const Animation dflt            = {.iters = 1, .tf = {.v = {.25f, .1f, .25f, 1}}};
    int n = cs->nanimations ? cs_priv(cs)->anim_len[prop - PROP_animation_name] : 1;
    for (int i = 0; i < MAX(n, 1); i++) {
        const Animation* t = cs->nanimations ? &cs->animations[i < cs->nanimations ? i : 0] : &dflt;
        if (i)
            put(b, ", ");
        switch (prop) {
        case PROP_animation_name:
            if (t->name)
                put_name(b, t->name);
            else
                put(b, "none");
            break;
        case PROP_animation_duration:
            css_put_num(b, t->dur);
            buf_putc(b, 's');
            break;
        case PROP_animation_timing_function:
            put_timing(b, &t->tf);
            break;
        case PROP_animation_delay:
            css_put_num(b, t->delay);
            buf_putc(b, 's');
            break;
        case PROP_animation_iteration_count:
            if (t->iters < 0)
                put(b, "infinite");
            else
                css_put_num(b, t->iters);
            break;
        case PROP_animation_direction:
            put(b, dir[t->dir]);
            break;
        case PROP_animation_fill_mode:
            put(b, fill[t->fill]);
            break;
        case PROP_animation_play_state:
            put(b, t->paused ? "paused" : "running");
            break;
        default:
            put(b, comp[t->composition]);
        }
    }
}

/**
 * Compute the column-major matrix of a transform list for a box of w by h px.
 * @param t (const Transform*)
 * @param n (int)
 * @param w (f32)
 * @param h (f32)
 * @param m (f64[16])
 * @return (void)
 */
void transform_matrix(const Transform* t, int n, f32 w, f32 h, f64 m[16]) {
    static const f64 id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(m, id, sizeof id);
    for (int i = 0; i < n; i++) {
        f64 k[16];
        memcpy(k, id, sizeof id);
        const Transform* x = &t[i];
        const f64 D        = M_PI / 180;
        switch (x->kind) {
        case TF_TRANSLATE:
            k[12] = len_resolve(x->lx, w);
            k[13] = len_resolve(x->ly, h);
            k[14] = x->v[0];
            break;
        case TF_SCALE:
            k[0]  = x->v[0];
            k[5]  = x->v[1];
            k[10] = x->v[2];
            break;
        case TF_ROTATE:
        case TF_ROTATE3D: {
            f64 a  = (x->kind == TF_ROTATE ? x->v[0] : x->v[3]) * D,
                ux = x->kind == TF_ROTATE ? 0 : x->v[0], uy = x->kind == TF_ROTATE ? 0 : x->v[1],
                uz = x->kind == TF_ROTATE ? 1 : x->v[2];
            f64 l = sqrt(ux * ux + uy * uy + uz * uz), c = cos(a), s = sin(a), o;
            if (!(l > 0) || !isfinite(a))
                break;
            f64 q = fmod(fabs(a), M_PI / 2);
            if (q < 1e-7 || M_PI / 2 - q < 1e-7) {
                c = round(c);
                s = round(s);
            }
            ux /= l;
            uy /= l;
            uz /= l;
            o     = 1 - c;
            k[0]  = c + ux * ux * o;
            k[1]  = uy * ux * o + uz * s;
            k[2]  = uz * ux * o - uy * s;
            k[4]  = ux * uy * o - uz * s;
            k[5]  = c + uy * uy * o;
            k[6]  = uz * uy * o + ux * s;
            k[8]  = ux * uz * o + uy * s;
            k[9]  = uy * uz * o - ux * s;
            k[10] = c + uz * uz * o;
            break;
        }
        case TF_SKEW:
            k[4] = tan(x->v[0] * D);
            k[1] = tan(x->v[1] * D);
            break;
        case TF_MATRIX:
            k[0]  = x->v[0];
            k[1]  = x->v[1];
            k[4]  = x->v[2];
            k[5]  = x->v[3];
            k[12] = x->v[4];
            k[13] = x->v[5];
            break;
        case TF_MATRIX3D:
            for (int j = 0; j < 16; j++)
                k[j] = x->v[j];
            break;
        case TF_PERSPECTIVE:
            if (x->v[0] > 0)
                k[11] = -1 / (f64)x->v[0];
            break;
        }
        m4_mul_arr(m, m, k);
    }
}

/**
 * Append the resolved value of transform, as matrix() or matrix3d().
 * @param b (Buf*)
 * @param cs (const ComputedStyle*)
 * @param u (const UsedValues*)
 * @return (void)
 */
static void put_transform(Buf* b, const ComputedStyle* cs, const UsedValues* u) {
    if (!cs->ntransform) {
        put(b, "none");
        return;
    }
    f32 w = 0, h = 0;
    if (u && u->has_box) {
        w = u->width;
        h = u->height;
        if (!cs->box_sizing) {
            w += u->padding[1] + u->padding[3] + cs->border_w[1] + cs->border_w[3];
            h += u->padding[0] + u->padding[2] + cs->border_w[0] + cs->border_w[2];
        }
    }
    f64 m[16];
    transform_matrix(cs->transform, cs->ntransform, w, h, m);
    bool flat = m[2] == 0 && m[3] == 0 && m[6] == 0 && m[7] == 0 && m[8] == 0 && m[9] == 0 &&
                m[10] == 1 && m[11] == 0 && m[14] == 0 && m[15] == 1;
    static const u8 two[] = {0, 1, 4, 5, 12, 13};
    put(b, flat ? "matrix(" : "matrix3d(");
    for (int i = 0; i < (flat ? 6 : 16); i++) {
        if (i)
            put(b, ", ");
        css_put_num(b, m[flat ? two[i] : i]);
    }
    buf_putc(b, ')');
}

/**
 * Append grid line names in brackets, merging two lists; nothing when both are empty.
 * @param b (Buf*)
 * @param n (const Atom*)
 * @param c (int)
 * @param more (const Atom*)
 * @param d (int)
 * @param start (size_t)
 * @return (void)
 */
static void put_names(Buf* b, const Atom* n, int c, const Atom* more, int d, size_t start) {
    if (c + d == 0)
        return;
    if (b->n > start)
        buf_putc(b, ' ');
    buf_putc(b, '[');
    for (int i = 0; i < c + d; i++) {
        if (i)
            buf_putc(b, ' ');
        put_name(b, i < c ? n[i] : more[i - c]);
    }
    buf_putc(b, ']');
}

/**
 * `subgrid` with the names of each of its n + 1 lines written out.
 * @param b (Buf*)
 * @param g (const GridTemplate*)
 * @param n (int)
 * @return (void)
 */
static void put_subgrid(Buf* b, const GridTemplate* g, int n) {
    if (!n) {
        put(b, "none");
        return;
    }
    put(b, "subgrid");
    const int other = g->n - g->auto_n, reps = g->auto_n ? MAX(0, (n + 1 - other) / g->auto_n) : 0;
    int line = 0;
    for (int i = 0; i < g->n && line <= n; i++) {
        const bool rep = g->auto_n && i == g->auto_at;
        const int len  = rep ? g->auto_n : 1;
        for (int r = 0; r < (rep ? reps : 1); r++)
            for (int k = 0; k < len && line <= n; k++, line++) {
                const GridTrack* t = &g->tracks[i + k];
                if (t->nnames)
                    put_names(b, t->names, t->nnames, NULL, 0, 0);
                else
                    put(b, " []");
            }
        i += len - 1;
    }
    for (; line <= n; line++)
        put(b, " []");
}

/**
 * css-grid-3: grids do not repeat tracks that have no size without their items.
 * @param cs (const ComputedStyle*)
 * @param g (const GridTemplate*)
 * @return (bool)
 */
static bool lanes_only(const ComputedStyle* cs, const GridTemplate* g) {
    if (cs->lanes || !g || !g->auto_n || g->subgrid)
        return false;
    for (int i = 0; i < g->n; i++) {
        const u8 lo = g->tracks[i].min.kind, hi = g->tracks[i].max.kind;
        if (lo != LEN_PX && lo != LEN_PCT && lo != LEN_CALC && hi != LEN_PX && hi != LEN_PCT &&
            hi != LEN_CALC)
            return true;
    }
    return false;
}

/**
 * Append used grid track sizes with their line names; false when there are no tracks.
 * @param b (Buf*)
 * @param g (const GridTemplate*)
 * @param px (const f32*)
 * @param n (int)
 * @param lead (int)
 * @param reps (int)
 * @return (bool)
 */
static bool put_used_tracks(Buf* b, const GridTemplate* g, const f32* px, int n, int lead,
                            int reps) {
    if (!n)
        return false;
    size_t s = b->n;
    int tn   = g ? g->n : 0;
    int at   = 0;
    for (; at < lead && at < n; at++) {
        if (at)
            buf_putc(b, ' ');
        put_px(b, px[at]);
    }
    for (int i = 0; i < tn && at < n; i++) {
        bool first = g->auto_n && i == g->auto_at;
        int last   = first ? g->auto_n : 1;
        for (int r = 0; r < (first ? reps : 1); r++)
            for (int k = 0; k < last && at < n; k++) {
                const GridTrack* t = &g->tracks[i + k];
                if (first && r > 0 && k == 0) {
                    const GridTrack* z = i + last < tn ? &g->tracks[i + last] : NULL;
                    put_names(b, z ? z->names : g->end_names, g->auto_trail,
                              t->names + g->auto_lead, t->nnames - g->auto_lead, s);
                } else
                    put_names(b, t->names, t->nnames, NULL, 0, s);
                if (b->n > s)
                    buf_putc(b, ' ');
                put_px(b, px[at++]);
            }
        i += last - 1;
    }
    if (g && at <= n)
        put_names(b, g->end_names, g->nend, NULL, 0, s);
    for (; at < n; at++) {
        if (b->n > s)
            buf_putc(b, ' ');
        put_px(b, px[at]);
    }
    return true;
}

/**
 * Append four lengths, `step` apart, in the shortest one to four value form.
 * @param b (Buf*)
 * @param l (const Len*)
 * @param step (int)
 * @return (void)
 */
static void put_sides(Buf* b, const Len* l, int step) {
    int n = !len_same(l[3 * step], l[step]) ? 4
            : !len_same(l[2 * step], l[0])  ? 3
            : !len_same(l[step], l[0])      ? 2
                                            : 1;
    for (int i = 0; i < n; i++) {
        if (i)
            buf_putc(b, ' ');
        put_len(b, l[i * step]);
    }
}

void put_clip_inset(Buf* b, const ClipPath* p);

/**
 * Append an inset() clip path with its corners and box; `none` for other shapes.
 * @param b (Buf*)
 * @param p (const ClipPath*)
 * @return (void)
 */
void put_clip_inset(Buf* b, const ClipPath* p) {
    static const char* const boxes[] = {"border-box", "padding-box",    "content-box",
                                        "margin-box", "fill-box",       "stroke-box",
                                        "view-box",   "half-border-box"};
    if (p->kind != CLIP_INSET) {
        put(b, "none");
        return;
    }
    put(b, "inset(");
    put_sides(b, p->v, 1);
    bool round = false, oval = false;
    for (int i = 0; i < 8; i++) {
        round |= p->radii[i].kind != LEN_PX || p->radii[i].v != 0;
        if (i % 2)
            oval |= !len_same(p->radii[i], p->radii[i - 1]);
    }
    if (round) {
        put(b, " round ");
        put_sides(b, p->radii, 2);
        if (oval) {
            put(b, " / ");
            put_sides(b, p->radii + 1, 2);
        }
    }
    buf_putc(b, ')');
    if (p->box) {
        buf_putc(b, ' ');
        put(b, boxes[p->box]);
    }
}

/**
 * Append a grid line.
 * @param b (Buf*)
 * @param l (GridLine)
 * @return (void)
 */
static void put_line(Buf* b, GridLine l) {
    if (!l.kind) {
        put(b, "auto");
        return;
    }
    bool sp = false;
    if (l.kind == 2) {
        put(b, "span");
        sp = true;
    }
    if (l.n && !(l.kind == 2 && l.n == 1 && l.name)) {
        if (sp)
            buf_putc(b, ' ');
        css_put_num(b, l.n);
        sp = true;
    }
    if (l.name) {
        if (sp)
            buf_putc(b, ' ');
        put_name(b, l.name);
    }
}

/**
 * Append a grid track size, as minmax() when its limits differ.
 * @param b (Buf*)
 * @param t (const GridTrack*)
 * @return (void)
 */
static void put_track(Buf* b, const GridTrack* t) {
    if (t->max.kind == LEN_FR && t->min.kind == LEN_AUTO) {
        put_len(b, t->max);
        return;
    }
    if (t->max.kind == LEN_FIT_CONTENT || len_same(t->min, t->max)) {
        put_len(b, t->max);
        return;
    }
    put(b, "minmax(");
    put_len(b, t->min);
    put(b, ", ");
    put_len(b, t->max);
    buf_putc(b, ')');
}

/**
 * Append an alignment value with its safety keyword.
 * @param b (Buf*)
 * @param a (Align)
 * @return (void)
 */
static void put_align(Buf* b, Align a) {
    static const char* const n[] = {
        "auto",         "normal",       "stretch",      "start",         "end",
        "center",       "flow-start",   "flow-end",     "self-start",    "self-end",
        "left",         "right",        "baseline",     "last baseline", "space-between",
        "space-around", "space-evenly", "anchor-center"};
    if (a.safe)
        put(b, "safe ");
    else if (a.unsafe)
        put(b, "unsafe ");
    put(b, n[MIN(a.kind, AL_ANCHOR_CENTER)]);
}

/**
 * Append the names of the bits set in `v`, or `zero` when there are none.
 * @param b (Buf*)
 * @param v (u32)
 * @param names (const char* const*)
 * @param n (int)
 * @param zero (const char*)
 * @return (void)
 */
static void put_bits(Buf* b, u32 v, const char* const* names, int n, const char* zero) {
    size_t s = b->n;
    for (int i = 0; i < n; i++)
        if (v >> i & 1) {
            if (b->n > s)
                buf_putc(b, ' ');
            put(b, names[i]);
        }
    if (b->n == s)
        put(b, zero);
}

/**
 * Append an SVG paint: none, a colour, a context keyword, or a URL with its fallback.
 * @param b (Buf*)
 * @param kind (u8)
 * @param c (Color)
 * @param url (Str)
 * @return (void)
 */
static void put_paint(Buf* b, u8 kind, Color c, Str url) {
    if (!kind) {
        put(b, "none");
        return;
    }
    if (kind == 1) {
        css_serialize_color(c, b);
        return;
    }
    if (kind > 2) {
        put(b, kind == 3 ? "context-fill" : "context-stroke");
        return;
    }
    put(b, "url(");
    css_put_string(b, url);
    buf_putc(b, ')');
    if (c.a > 0) {
        buf_putc(b, ' ');
        css_serialize_color(c, b);
    }
}

/**
 * Append a list of counters with their values.
 * @param b (Buf*)
 * @param o (const CounterOp*)
 * @param n (int)
 * @return (void)
 */
static void put_counters(Buf* b, const CounterOp* o, int n) {
    if (!n) {
        put(b, "none");
        return;
    }
    for (int i = 0; i < n; i++) {
        if (i)
            buf_putc(b, ' ');
        if (o[i].rev)
            put(b, "reversed(");
        put_name(b, o[i].name);
        if (o[i].rev)
            buf_putc(b, ')');
        if (o[i].rev != 2) {
            buf_putc(b, ' ');
            css_put_num(b, o[i].v);
        }
    }
}

/**
 * Identifiers with single spaces between them, which mean the same without quotes.
 * @param s (Str)
 * @return (bool)
 */
bool css_ident_sequence(Str s) {
    Buf q        = {0};
    size_t words = 0, at = 0;
    bool r = s.n > 0;
    while (r && at <= s.n) {
        size_t e = at;
        while (e < s.n && s.p[e] != ' ')
            e++;
        const Str w = str_sub(s, at, e);
        q.n         = 0;
        css_put_ident(&q, w);
        r = w.n && str_eq(buf_str(&q), w);
        words++;
        at = e + 1;
    }
    buf_free(&q);
    return r && (words > 1 || (!css_is_wide(kw_id(s)) && kw_id(s) != KW_default));
}

/**
 * Append four numbers or lengths in the shortest one to four value form.
 * @param b (Buf*)
 * @param l (const Len*)
 * @param num (const bool*)
 * @return (void)
 */
static void put_four(Buf* b, const Len* l, const bool* num) {
#define SAME4(i, j) (len_same(l[i], l[j]) && num[i] == num[j])
    int n = 4;
    if (SAME4(3, 1)) {
        n = 3;
        if (SAME4(2, 0)) {
            n = 2;
            if (SAME4(1, 0))
                n = 1;
        }
    }
    for (int i = 0; i < n; i++) {
        if (i)
            buf_putc(b, ' ');
        if (num[i])
            css_put_num(b, l[i].v);
        else
            put_len(b, l[i]);
    }
}

/**
 * Append the computed value of container-type or container-name.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @param b (Buf*)
 * @return (void)
 */
static void put_container(const ComputedStyle* cs, int prop, Buf* b) {
    if (prop == PROP_container_type) {
        static const char* const n[] = {"size", "inline-size", "scroll-state"};
        put_bits(b, cs->container_type | (cs->container_scrolls ? 4u : 0), n, 3, "normal");
        return;
    }
    if (!cs->ncontainer_names)
        put(b, "none");
    for (int i = 0; i < cs->ncontainer_names; i++) {
        if (i)
            buf_putc(b, ' ');
        put_name(b, cs->container_names[i]);
    }
}

/**
 * Append the value of a longhand that needs its own code.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @param u (const UsedValues*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_custom(const ComputedStyle* cs, int prop, const UsedValues* u, Buf* b) {
    const StylePriv* pv = cs_priv(cs);
    switch (prop) {
    case PROP_color_scheme:
        put(b, "normal");
        break;
    case PROP_font_family:
        for (int i = 0; i < cs->nfamilies; i++) {
            Str s = atom_str(cs->families[i]);
            if (i)
                put(b, ", ");
            if (css_ident_sequence(s))
                buf_puts(b, s);
            else
                css_put_string(b, s);
        }
        break;
    case PROP_font_size:
        put_px(b, cs->font_size);
        break;
    case PROP_font_weight:
        css_put_num(b, cs->font_weight);
        break;
    case PROP_font_stretch:
        css_put_num(b, cs->font_stretch);
        buf_putc(b, '%');
        break;
    case PROP_font_style:
        put(b, cs->font_style == 0 ? "normal" : cs->font_style == 1 ? "italic" : "oblique");
        break;
    case PROP_font_variation_settings:
        if (!cs->nfont_vars)
            put(b, "normal");
        for (int i = 0; i < cs->nfont_vars; i++) {
            if (i)
                put(b, ", ");
            css_put_string(b, str_n(cs->font_vars[i].tag, 4));
            buf_putc(b, ' ');
            css_put_num(b, cs->font_vars[i].value);
        }
        break;
    case PROP_font_feature_settings: {
        int n                = cs->nfont_features_own;
        const FontFeature* f = cs->font_features + (cs->nfont_features - n);
        if (!n)
            put(b, "normal");
        for (int i = 0; i < n; i++) {
            if (i)
                put(b, ", ");
            css_put_string(b, str_n(f[i].tag, 4));
            if (f[i].value != 1) {
                buf_putc(b, ' ');
                css_put_num(b, f[i].value);
            }
        }
        break;
    }
    case PROP_font_variant_ligatures: {
        static const char* const n[] = {"common-ligatures",
                                        "no-common-ligatures",
                                        "discretionary-ligatures",
                                        "no-discretionary-ligatures",
                                        "historical-ligatures",
                                        "no-historical-ligatures",
                                        "contextual",
                                        "no-contextual"};
        if (cs->fv_ligatures == 0xAA)
            put(b, "none");
        else
            put_bits(b, cs->fv_ligatures, n, 8, "normal");
        break;
    }
    case PROP_font_variant_numeric: {
        static const char* const n[] = {"lining-nums",  "oldstyle-nums",      "proportional-nums",
                                        "tabular-nums", "diagonal-fractions", "stacked-fractions",
                                        "ordinal",      "slashed-zero"};
        put_bits(b, cs->fv_numeric, n, 8, "normal");
        break;
    }
    case PROP_font_variant_east_asian: {
        static const char* const n[] = {
            "jis78",      "jis83",       "jis90",      "jis04",
            "simplified", "traditional", "full-width", "proportional-width",
            "ruby"};
        put_bits(b, cs->fv_east_asian, n, 9, "normal");
        break;
    }
    case PROP_font_synthesis_weight:
        put(b, cs->font_synthesis & 1 ? "none" : "auto");
        break;
    case PROP_font_synthesis_style:
        put(b, cs->font_synthesis & 2 ? "none" : "auto");
        break;
    case PROP_font_synthesis_small_caps:
        put(b, cs->font_synthesis & 4 ? "none" : "auto");
        break;
    case PROP_line_height:
        if (cs->line_height_normal)
            put(b, "normal");
        else
            put_px(b, cs->line_height);
        break;
    case PROP_color:
        css_serialize_color(cs->color, b);
        break;
    case PROP_letter_spacing:
        if (cs->letter_spacing == 0)
            put(b, "normal");
        else
            put_px(b, cs->letter_spacing);
        break;
    case PROP_word_spacing:
        put_px(b, cs->word_spacing);
        break;
    case PROP_text_transform: {
        static const char* const n[] = {"uppercase", "lowercase", "full-width", "full-size-kana"};
        u8 v                         = cs->text_transform;
        if ((v & 3) == 3) {
            put(b, "capitalize");
            v &= 12;
            if (v)
                buf_putc(b, ' ');
            else
                break;
        }
        put_bits(b, v, n, 4, "none");
        break;
    }
    case PROP_tab_size:
        if (cs->tab_size_px)
            put_px(b, cs->tab_size);
        else
            css_put_num(b, cs->tab_size);
        break;
    case PROP_text_shadow:
        put_shadows(b, cs->text_shadow, cs->ntext_shadow, false);
        break;
    case PROP_text_underline_offset:
        if (cs->underline_off_auto)
            put(b, "auto");
        else
            put_px(b, cs->underline_off);
        break;
    case PROP_text_fill_color:
        css_serialize_color(cs->text_fill_current ? cs->color : cs->text_fill, b);
        break;
    case PROP_list_style_type:
        if (cs->list_str.p)
            css_put_string(b, cs->list_str);
        else
            put_name(b, cs->list_type);
        break;
    case PROP_list_style_image:
        put_image(b, &cs->list_image);
        break;
    case PROP_quotes:
        if (!cs->nquotes)
            put(b, cs->quotes_auto ? "auto" : "none");
        for (int i = 0; i < cs->nquotes; i++) {
            if (i)
                buf_putc(b, ' ');
            css_put_string(b, cs->quotes[i]);
        }
        break;
    case PROP_border_spacing:
        put_px(b, cs->border_spacing_x);
        if (cs->border_spacing_y != cs->border_spacing_x) {
            buf_putc(b, ' ');
            put_px(b, cs->border_spacing_y);
        }
        break;
    case PROP_cursor: {
        static const char* const n[] = {
            "auto",        "default",       "none",       "context-menu", "help",
            "pointer",     "progress",      "wait",       "cell",         "crosshair",
            "text",        "vertical-text", "alias",      "copy",         "move",
            "no-drop",     "not-allowed",   "grab",       "grabbing",     "e-resize",
            "n-resize",    "ne-resize",     "nw-resize",  "s-resize",     "se-resize",
            "sw-resize",   "w-resize",      "ew-resize",  "ns-resize",    "nesw-resize",
            "nwse-resize", "col-resize",    "row-resize", "all-scroll",   "zoom-in",
            "zoom-out"};
        put(b, n[cs->cursor]);
        break;
    }
    case PROP_pointer_events:
        put(b, cs->pointer_events_none ? "none" : "auto");
        break;
    case PROP_caret_color:
        css_serialize_color(cs->caret_auto ? cs->color : cs->caret_color, b);
        break;
    case PROP_accent_color:
        if (cs->accent_auto)
            put(b, "auto");
        else
            css_serialize_color(cs->accent_color, b);
        break;
    case PROP_display: {
        static const char* const n[] = {"none",
                                        "contents",
                                        "block",
                                        "flow-root",
                                        "inline",
                                        "inline-block",
                                        "list-item",
                                        "flex",
                                        "inline-flex",
                                        "grid",
                                        "inline-grid",
                                        "table",
                                        "inline-table",
                                        "table-row-group",
                                        "table-header-group",
                                        "table-footer-group",
                                        "table-row",
                                        "table-cell",
                                        "table-column",
                                        "table-column-group",
                                        "table-caption",
                                        "ruby",
                                        "ruby-text"};
        put(b, n[cs->display]);
        if (cs->lanes)
            put(b, "-lanes");
        break;
    }
    case PROP_contain: {
        static const char* const n[] = {"size", "inline-size", "layout", "style", "paint"};
        if (cs->contain == 29)
            put(b, "strict");
        else if (cs->contain == 28)
            put(b, "content");
        else
            put_bits(b, cs->contain, n, 5, "none");
        break;
    }
    case PROP_border_top_left_radius:
        put_pair(b, cs->radius[0], cs->radius[1]);
        break;
    case PROP_border_top_right_radius:
        put_pair(b, cs->radius[2], cs->radius[3]);
        break;
    case PROP_border_bottom_right_radius:
        put_pair(b, cs->radius[4], cs->radius[5]);
        break;
    case PROP_border_bottom_left_radius:
        put_pair(b, cs->radius[6], cs->radius[7]);
        break;
    case PROP_corner_top_left_shape:
    case PROP_corner_top_right_shape:
    case PROP_corner_bottom_right_shape:
    case PROP_corner_bottom_left_shape: {
        const f32 k = cs->corner[prop - PROP_corner_top_left_shape];
        put(b, "superellipse(");
        if (isinf(k))
            put(b, k > 0 ? "infinity" : "-infinity");
        else
            css_put_num(b, round(((f64)k + 1) * 1e5) / 1e5);
        put(b, ")");
        break;
    }
    case PROP_outline_style: {
        static const char* const n[] = {"none",   "auto",   "dotted", "dashed", "solid",
                                        "double", "groove", "ridge",  "inset",  "outset"};
        put(b, n[cs->outline_s]);
        break;
    }
    case PROP_z_index:
        if (cs->z_auto)
            put(b, "auto");
        else
            css_put_num(b, cs->z_index);
        break;
    case PROP_aspect_ratio:
        put(b, "auto");
        break;
    case PROP_object_position:
        put_len(b, cs->object_x);
        buf_putc(b, ' ');
        put_len(b, cs->object_y);
        break;
    case PROP_perspective_origin:
    case PROP_transform_origin: {
        bool t = prop == PROP_transform_origin, box = u && u->has_box;
        Len x = t ? cs->torigin_x : cs->persp_x, y = t ? cs->torigin_y : cs->persp_y;
        if (box) {
            f32 w = u->width, h = u->height;
            if (!cs->box_sizing) {
                w += u->padding[1] + u->padding[3] + cs->border_w[1] + cs->border_w[3];
                h += u->padding[0] + u->padding[2] + cs->border_w[0] + cs->border_w[2];
            }
            put_px(b, len_resolve(x, w));
            buf_putc(b, ' ');
            put_px(b, len_resolve(y, h));
        } else {
            put_len(b, x);
            buf_putc(b, ' ');
            put_len(b, y);
        }
        if (t && cs->torigin_z != 0) {
            buf_putc(b, ' ');
            put_px(b, cs->torigin_z);
        }
        break;
    }
    case PROP_vertical_align: {
        static const char* const n[] = {"baseline", "sub",    "super",  "top",
                                        "text-top", "middle", "bottom", "text-bottom"};
        if (cs->vertical_align == VA_LEN)
            put_len(b, cs->valign_len);
        else
            put(b, n[cs->vertical_align]);
        break;
    }
    case PROP_text_decoration_line: {
        static const char* const n[] = {"underline", "overline", "line-through", "blink"};
        put_bits(b, cs->deco_line, n, 4, "none");
        break;
    }
    case PROP_text_indent:
        put_len(b, cs->text_indent);
        break;
    case PROP_text_overflow:
        put(b, cs->text_overflow ? "ellipsis" : "clip");
        break;
    case PROP_text_decoration_thickness:
        if (cs->deco_thick < 0)
            put(b, cs->deco_thick < -1.5f ? "from-font" : "auto");
        else
            put_px(b, cs->deco_thick);
        break;
    case PROP_box_shadow:
        put_shadows(b, cs->box_shadow, cs->nbox_shadow, true);
        break;
    case PROP_opacity:
        css_put_num(b, cs->opacity);
        break;
    case PROP_fill_opacity:
        css_put_num(b, cs->fill_opacity);
        break;
    case PROP_stroke_opacity:
        css_put_num(b, cs->stroke_opacity);
        break;
    case PROP_stop_opacity:
        css_put_num(b, cs->stop_opacity);
        break;
    case PROP_flood_opacity:
        css_put_num(b, cs->flood_opacity);
        break;
    case PROP_mix_blend_mode:
        put_blend(b, cs->mix_blend);
        break;
    case PROP_transform:
        put_transform(b, cs, u);
        break;
    case PROP_translate: {
        const Transform* t = cs->indiv_transform[0];
        if (!t) {
            put(b, "none");
            break;
        }
        put_len(b, t->lx);
        bool y = !(t->ly.kind == LEN_PX && t->ly.v == 0) || t->v[0] != 0;
        if (y) {
            buf_putc(b, ' ');
            put_len(b, t->ly);
        }
        if (t->v[0] != 0) {
            buf_putc(b, ' ');
            put_px(b, t->v[0]);
        }
        break;
    }
    case PROP_rotate: {
        const Transform* t = cs->indiv_transform[1];
        if (!t) {
            put(b, "none");
            break;
        }
        if (t->kind == TF_ROTATE) {
            css_put_num(b, t->v[0]);
            put(b, "deg");
            break;
        }
        if (t->v[0] != 0 && t->v[1] == 0 && t->v[2] == 0)
            put(b, "x");
        else if (t->v[0] == 0 && t->v[1] != 0 && t->v[2] == 0)
            put(b, "y");
        else
            for (int i = 0; i < 3; i++) {
                if (i)
                    buf_putc(b, ' ');
                css_put_num(b, t->v[i]);
            }
        buf_putc(b, ' ');
        css_put_num(b, t->v[3]);
        put(b, "deg");
        break;
    }
    case PROP_scale: {
        const Transform* t = cs->indiv_transform[2];
        if (!t) {
            put(b, "none");
            break;
        }
        css_put_num(b, t->v[0]);
        if (t->v[1] != t->v[0] || t->v[2] != 1) {
            buf_putc(b, ' ');
            css_put_num(b, t->v[1]);
        }
        if (t->v[2] != 1) {
            buf_putc(b, ' ');
            css_put_num(b, t->v[2]);
        }
        break;
    }
    case PROP_filter:
    case PROP_backdrop_filter:
    case PROP_grid_template_rows:
    case PROP_grid_template_columns:
    case PROP_grid_template_areas:
        put(b, "none");
        break;
    case PROP_clip_path:
        put_clip_inset(b, &cs->clip_path);
        break;
    case PROP_will_change:
        put(b, "auto");
        break;
    case PROP_mask_mode: {
        static const char* const n[] = {"match-source", "alpha", "luminance"};
        put(b, n[cs->mask_mode]);
        break;
    }
    case PROP_border_image_source:
        put_image(b, &cs->border_image);
        break;
    case PROP_border_image_slice: {
        Len l[4];
        bool num[4];
        for (int i = 0; i < 4; i++) {
            num[i] = !cs->bi_slice_pct[i];
            l[i]   = (Len){.kind = num[i] ? LEN_PX : LEN_PCT,
                           .v    = num[i] ? cs->bi_slice[i] : 0,
                           .pct  = num[i] ? 0 : cs->bi_slice[i]};
        }
        put_four(b, l, num);
        if (cs->bi_fill)
            put(b, " fill");
        break;
    }
    case PROP_border_image_width:
        put_four(b, cs->bi_width, cs->bi_width_num);
        break;
    case PROP_border_image_outset: {
        Len l[4];
        for (int i = 0; i < 4; i++)
            l[i] = (Len){.kind = LEN_PX, .v = cs->bi_outset[i]};
        put_four(b, l, cs->bi_outset_num);
        break;
    }
    case PROP_border_image_repeat: {
        static const char* const n[] = {"stretch", "repeat", "round", "space"};
        put(b, n[cs->bi_repeat[0]]);
        if (cs->bi_repeat[0] != cs->bi_repeat[1]) {
            buf_putc(b, ' ');
            put(b, n[cs->bi_repeat[1]]);
        }
        break;
    }
    case PROP_touch_action: {
        static const char* const n[] = {"none", "pan-x", "pan-y", "pinch-zoom", "manipulation"};
        put_bits(b, cs->touch_action, n, 5, "auto");
        break;
    }
    case PROP_align_items:
        put_align(b, cs->align_items);
        break;
    case PROP_align_self:
        put_align(b, cs->align_self);
        break;
    case PROP_align_content:
        put_align(b, cs->align_content);
        break;
    case PROP_justify_self:
        put_align(b, cs->justify_self);
        break;
    case PROP_justify_content:
        put_align(b, cs->justify_content);
        break;
    case PROP_justify_items:
        if (cs->justify_legacy)
            put(b, "legacy ");
        put_align(b, cs->justify_items);
        break;
    case PROP_grid_auto_rows:
    case PROP_grid_auto_columns: {
        const GridTrack* t = prop == PROP_grid_auto_rows ? cs->auto_rows : cs->auto_cols;
        int n              = prop == PROP_grid_auto_rows ? cs->nauto_rows : cs->nauto_cols;
        if (!n)
            put(b, "auto");
        for (int i = 0; i < n; i++) {
            if (i)
                buf_putc(b, ' ');
            put_track(b, &t[i]);
        }
        break;
    }
    case PROP_grid_lanes_direction: {
        static const char* const n[] = {"normal", "row", "column"};
        put(b, n[cs->lanes_dir & 3]);
        if (cs->lanes_dir & 4)
            put(b, " fill-reverse");
        if (cs->lanes_dir & 8)
            put(b, " track-reverse");
        break;
    }
    case PROP_flex_wrap:
        put(b, cs->flex_balance     ? cs->flex_wrap == 2 ? "wrap-reverse balance" : "balance"
               : cs->flex_wrap == 2 ? "wrap-reverse"
               : cs->flex_wrap      ? "wrap"
                                    : "nowrap");
        break;
    case PROP_fit_tolerance:
        if (cs->fit_tolerance.kind == LEN_NORMAL)
            put(b, "normal");
        else if (cs->fit_tolerance.kind == LEN_NONE)
            put(b, "infinite");
        else
            put_len(b, cs->fit_tolerance);
        break;
    case PROP_grid_auto_flow:
        put(b, cs->grid_flow & 1   ? (cs->grid_flow & 2 ? "column dense" : "column")
               : cs->grid_flow & 2 ? "dense"
                                   : "row");
        break;
    case PROP_grid_row_start:
        put_line(b, cs->row_start);
        break;
    case PROP_grid_row_end:
        put_line(b, cs->row_end);
        break;
    case PROP_grid_column_start:
        put_line(b, cs->col_start);
        break;
    case PROP_grid_column_end:
        put_line(b, cs->col_end);
        break;
    case PROP_column_count:
        if (cs->col_count)
            css_put_num(b, cs->col_count);
        else
            put(b, "auto");
        break;
    case PROP_content: {
        const Content* c = &cs->content;
        if (!c->n) {
            put(b, c->none ? "none" : "normal");
            break;
        }
        for (int i = 0; i < c->n; i++) {
            if (i)
                buf_putc(b, ' ');
            switch (c->items[i].kind) {
            case CT_STR:
            case CT_ATTR:
                css_put_string(b, c->items[i].s);
                break;
            case CT_IMAGE:
                put_image(b, &c->items[i].img);
                break;
            case CT_COUNTER:
            case CT_COUNTERS: {
                bool dec = c->items[i].list_style == ATOM("decimal");
                put(b, c->items[i].kind == CT_COUNTER ? "counter(" : "counters(");
                put_name(b, c->items[i].name);
                if (c->items[i].kind == CT_COUNTERS) {
                    put(b, ", ");
                    css_put_string(b, c->items[i].sep);
                }
                if (!dec) {
                    put(b, ", ");
                    put_name(b, c->items[i].list_style);
                }
                buf_putc(b, ')');
                break;
            }
            case CT_OPEN_QUOTE:
                put(b, "open-quote");
                break;
            case CT_CLOSE_QUOTE:
                put(b, "close-quote");
                break;
            case CT_NO_OPEN_QUOTE:
                put(b, "no-open-quote");
                break;
            case CT_NO_CLOSE_QUOTE:
                put(b, "no-close-quote");
                break;
            }
        }
        break;
    }
    case PROP_counter_reset:
        put_counters(b, cs->cnt_reset, cs->ncnt_reset);
        break;
    case PROP_counter_increment:
        put_counters(b, cs->cnt_inc, cs->ncnt_inc);
        break;
    case PROP_counter_set:
        put_counters(b, cs->cnt_set, cs->ncnt_set);
        break;
    case PROP_line_clamp:
        if (cs->line_clamp > 0)
            css_put_num(b, cs->line_clamp);
        else
            put(b, "none");
        break;
    case PROP_fill:
        put_paint(b, cs->fill_kind, cs->fill, cs->fill_url);
        break;
    case PROP_stroke:
        put_paint(b, cs->stroke_kind, cs->stroke, cs->stroke_url);
        break;
    case PROP_stroke_dasharray:
        if (!cs->nstroke_dash)
            put(b, "none");
        for (int i = 0; i < cs->nstroke_dash; i++) {
            if (i)
                put(b, ", ");
            put_len(b, cs->stroke_dash[i]);
        }
        break;
    case PROP_scroll_snap_type: {
        static const char* const n[] = {"none", "x", "y", "block", "inline", "both"};
        put(b, n[cs->scroll_snap_type & 7]);
        if (cs->scroll_snap_type & 8)
            put(b, " mandatory");
        break;
    }
    case PROP_scroll_snap_align: {
        static const char* const n[] = {"none", "start", "end", "center"};
        int x = cs->scroll_snap_align & 3, y = cs->scroll_snap_align >> 2;
        put(b, n[x]);
        if (x != y) {
            buf_putc(b, ' ');
            put(b, n[y]);
        }
        break;
    }
    case PROP_scrollbar_gutter:
        put(b, cs->scrollbar_gutter == 0   ? "auto"
               : cs->scrollbar_gutter == 1 ? "stable"
                                           : "stable both-edges");
        break;
    case PROP_container_type:
    case PROP_container_name:
        put_container(cs, prop, b);
        break;
    default:
        if (prop >= PROP_transition_property && prop <= PROP_transition_behavior) {
            put_transition(b, cs, prop);
            break;
        }
        if (prop >= PROP_animation_name && prop <= PROP_animation_composition) {
            put_animation(b, cs, prop);
            break;
        }
        {
            static const BgLayer bg0 = {
                .pos_x = {.kind = LEN_PCT}, .pos_y = {.kind = LEN_PCT}, .origin = 1};
            bool mask        = prop >= PROP_mask_image;
            const BgLayer* l = mask ? cs->mask : cs->bg;
            int n            = !l ? 1
                                  : MAX(mask ? pv->mask_len[prop - PROP_mask_image]
                                             : pv->bg_len[prop - PROP_background_image],
                             1);
            BgLayer d        = bg0;
            if (mask)
                d.origin = 0;
            for (int i = 0; i < n; i++) {
                if (i)
                    put(b, ", ");
                put_layer(b, prop, l ? &l[i] : &d);
            }
        }
    }
}

/**
 * Append the used value of a grid-template longhand; false when it has no used tracks.
 * @param cs (const ComputedStyle*)
 * @param rows (bool)
 * @param u (const UsedValues*)
 * @param b (Buf*)
 * @return (bool)
 */
static bool put_used_grid(const ComputedStyle* cs, bool rows, const UsedValues* u, Buf* b) {
    const GridTemplate* g = rows ? cs->grid_rows : cs->grid_cols;
    if (g && g->subgrid && (cs->display == DISP_GRID || cs->display == DISP_INLINE_GRID)) {
        put_subgrid(b, g, u->grid_sub[rows]);
        return true;
    }
    return put_used_tracks(b, g, rows ? u->grid_rows : u->grid_cols,
                           rows ? u->ngrid_rows : u->ngrid_cols, u->grid_lead[rows],
                           u->grid_reps[rows]);
}

/**
 * Append the used value of a longhand that resolves to it (cssom-1); false when it does not.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @param u (const UsedValues*)
 * @param b (Buf*)
 * @return (bool)
 */
static bool put_used(const ComputedStyle* cs, int prop, const UsedValues* u, Buf* b) {
    f64 px;
    if ((u->has_box || u->inset_only) && prop >= PROP_top && prop <= PROP_left &&
        cs->position != POS_STATIC && !isnan(u->inset[prop - PROP_top]))
        px = u->inset[prop - PROP_top];
    else if (!u->has_box)
        return false;
    else if (prop == PROP_width)
        px = u->width;
    else if (prop == PROP_height)
        px = u->height;
    else if (prop >= PROP_margin_top && prop <= PROP_margin_left)
        px = u->margin[prop - PROP_margin_top];
    else if (prop >= PROP_padding_top && prop <= PROP_padding_left)
        px = u->padding[prop - PROP_padding_top];
    else if (prop == PROP_grid_template_columns || prop == PROP_grid_template_rows)
        return put_used_grid(cs, prop == PROP_grid_template_rows, u, b);
    else
        return false;
    put_px(b, px);
    return true;
}

/**
 * Append the resolved value of a longhand; false when it has none.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @param u (const UsedValues*)
 * @param b (Buf*)
 * @return (bool)
 */
static bool put_prop(const ComputedStyle* cs, int prop, const UsedValues* u, Buf* b) {
    if (prop < 0 || prop >= PROP_LONGHANDS)
        return false;
    prop = logical_to_physical(prop, cs->writing_mode, cs->direction);
    if (((prop == PROP_grid_template_columns && lanes_only(cs, cs->grid_cols)) ||
         (prop == PROP_grid_template_rows && lanes_only(cs, cs->grid_rows))) &&
        !(u && u->has_box && (prop == PROP_grid_template_rows ? u->ngrid_rows : u->ngrid_cols))) {
        put(b, "none");
        return true;
    }
    if (u && put_used(cs, prop, u, b))
        return true;
    const PropDef* d = &css_props[prop];
    const PropText* t =
        prop == PROP_transform || (prop == PROP_display && cs->display != cs->orig_display)
            ? NULL
            : style_text_of(cs, prop);
    if (t) {
        buf_puts(b, t->text);
        return true;
    }
    const void* f = (const char*)cs + d->f[0].off;
    switch (d->kind) {
    case PK_ENUM:
        put_kw(b, grammar_kw_at(prop_grammar(prop), *(const u8*)f));
        break;
    case PK_LEN:
        put_len(b, *(const Len*)f);
        break;
    case PK_COLOR:
        if (prop == PROP_outline_color && cs->outline_is == 1 && cs->outline_s == 1)
            put(b, "auto");
        else
            css_serialize_color(*(const Color*)f, b);
        break;
    case PK_NUM:
        css_put_num(b, *(const f32*)f);
        break;
    case PK_PX:
        if (*(const f32*)f == -INFINITY)
            put(b, "inset");
        else
            put_px(b, *(const f32*)f);
        break;
    case PK_INT:
        css_put_num(b, *(const i32*)f);
        break;
    case PK_TEXT: {
        ColorCtx cx = {.current = color_from_srgb(cs->color)};
        CalcEnv e   = {0};
        cx.env      = &e;
        val_put_computed(b, css_initial_val[prop], &e, &cx);
        break;
    }
    default:
        put_custom(cs, prop, u, b);
    }
    return true;
}

/**
 * A shorthand is put together from the longhands' text, by the code that serializes declarations.
 * @param cs (const ComputedStyle*)
 * @param sh (int)
 * @param u (const UsedValues*)
 * @param b (Buf*)
 * @return (bool)
 */
static bool put_shorthand(const ComputedStyle* cs, int sh, const UsedValues* u, Buf* b) {
    const u16* l;
    int n = shorthand_longhands(sh, &l);
    if (sh == PROP_all || n > MAX_LONGHANDS)
        return false;
    const Val* v[MAX_LONGHANDS];
    Arena a = {0};
    bool ok = true;
    for (int i = 0; ok && i < n; i++) {
        Buf t = {0};
        style_put_prop(cs, l[i], u, &t);
        if (sh == PROP_font && l[i] == PROP_font_stretch) {
            static const struct {
                f32 v;
                const char* s;
            } k[] = {{50, "ultra-condensed"}, {62.5f, "extra-condensed"},
                     {75, "condensed"},       {87.5f, "semi-condensed"},
                     {100, "normal"},         {112.5f, "semi-expanded"},
                     {125, "expanded"},       {150, "extra-expanded"},
                     {200, "ultra-expanded"}};

            for (size_t j = 0; j < ARRAY_LEN(k); j++)
                if (k[j].v == cs->font_stretch) {
                    t.n = 0;
                    put(&t, k[j].s);
                }
        }
        if (l[i] == PROP_font_weight && cs->font_weight == 400) {
            t.n = 0;
            put(&t, "normal");
        }
        if (l[i] == PROP_text_decoration_color &&
            !memcmp(&cs->deco_color, &cs->color, sizeof cs->color)) {
            t.n = 0;
            put(&t, "currentcolor");
        }
        Str s = arena_str(&a, buf_str(&t));
        buf_free(&t);
        Toks k = {0};
        toks_collect(s, &a, false, &k);
        PS p = {.t = k.p, .n = (int)k.n, .a = &a};
        DeclOut o;
        ok = prop_parse(l[i], &p, &o) == 1;
        if (ok)
            v[i] = o.v;
        vec_free(&k);
    }
    size_t s = b->n;
    if (ok && sh == PROP_text_emphasis) {
        val_put(b, v[0]);
        buf_putc(b, ' ');
        val_put(b, v[1]);
    } else if (ok && !shorthand_put(sh, v, b)) {
        b->n = s;
        ok   = false;
    }
    arena_free(&a);
    return ok;
}

/**
 * Append an easing function.
 * @param b (Buf*)
 * @param t (const Timing*)
 * @return (void)
 */
void style_put_timing(Buf* b, const Timing* t) { put_timing(b, t); }

/**
 * Append a longhand's resolved value in unzoomed px; `u` may be NULL.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @param u (const UsedValues*)
 * @param b (Buf*)
 * @return (bool) false if it has none
 */
bool style_put_prop(const ComputedStyle* cs, int prop, const UsedValues* u, Buf* b) {
    const f64 was = zoomed;
    zoomed        = cs->zoom > 0 ? cs->zoom : 1;
    const bool ok = put_prop(cs, prop, u, b);
    zoomed        = was;
    return ok;
}

/**
 * Append a property's value as getComputedStyle() gives it; false when there is none.
 * @param se (StyleEngine*)
 * @param cs (const ComputedStyle*)
 * @param name (Str)
 * @param u (const UsedValues*)
 * @param out (Buf*)
 * @return (bool)
 */
bool style_serialize(StyleEngine* se, const ComputedStyle* cs, Str name, const UsedValues* u,
                     Buf* out) {
    css_init();
    if (str_starts(name, S("--"))) {
        Str t;
        if (!style_var(se, cs, name, &t))
            return false;
        buf_puts(out, t);
        return true;
    }
    int p = css_prop_id(name);
    if (p < 0)
        return false;
    return p < PROP_LONGHANDS ? style_put_prop(cs, p, u, out) : put_shorthand(cs, p, u, out);
}

/**
 * Compute a style from one declaration block, with no element or selector matching.
 * @param d (const Decls*)
 * @param parent (const ComputedStyle*)
 * @param root (const ComputedStyle*)
 * @return (ComputedStyle*)
 */
static ComputedStyle* compute_only(const Decls* d, const ComputedStyle* parent,
                                   const ComputedStyle* root) {
    Winner* w                           = xcalloc(PROP_LONGHANDS, sizeof *w);
    u64 set[(PROP_LONGHANDS + 63) / 64] = {0};
    for (size_t i = 0; i < d->d.n; i++) {
        u16 p = d->d.p[i].prop;
        w[p]  = (Winner){.v = d->d.p[i].v, .from = d};
        set[p / 64] |= 1ull << (p % 64);
    }
    ComputeIn in      = {.parent = parent, .root = root, .win = w, .set = set, .pseudo = -1};
    ComputedStyle* cs = style_compute(&in);
    free(w);
    return cs;
}

/**
 * Compute the style of a C table of declarations; the caller frees it.
 * @param c (const CDecl*)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_from_table(const CDecl* c) {
    Decls* d = decls_parse(S(""), (Str){0});
    decls_of_table(d, c);
    ComputedStyle* cs = compute_only(d, NULL, NULL);
    decls_free(d);
    return cs;
}

/**
 * Compute a style from one declaration; false and NULL when the value is invalid.
 * @param prop (Str)
 * @param s (Str)
 * @param parent (const ComputedStyle*)
 * @param root (const ComputedStyle*)
 * @param out (ComputedStyle**)
 * @return (bool)
 */
static bool parse_one(Str prop, Str s, const ComputedStyle* parent, const ComputedStyle* root,
                      ComputedStyle** out) {
    Decls* d = decls_parse(S(""), (Str){0});
    *out     = NULL;
    bool ok  = str_trim(s).n && decls_set(d, prop, s, false) && d->d.n &&
              d->d.p[0].v->t != VT_WIDE && d->d.p[0].v->t != VT_PENDING;
    if (ok)
        *out = compute_only(d, parent, root);
    decls_free(d);
    return ok;
}

/**
 * Compute a style from a font shorthand, as canvas needs; false when it is invalid.
 * @param s (Str)
 * @param parent (const ComputedStyle*)
 * @param out (ComputedStyle**)
 * @return (bool)
 */
bool css_parse_font_shorthand(Str s, const ComputedStyle* parent, ComputedStyle** out) {
    return parse_one(S("font"), s, parent, parent, out);
}

/**
 * Compute a style from a font shorthand, with rem units relative to `root`.
 * @param s (Str)
 * @param parent (const ComputedStyle*)
 * @param root (const ComputedStyle*)
 * @param out (ComputedStyle**)
 * @return (bool)
 */
bool css_parse_font_in(Str s, const ComputedStyle* parent, const ComputedStyle* root,
                       ComputedStyle** out) {
    return parse_one(S("font"), s, parent, root, out);
}

/**
 * Compute a style from a filter value; false when it is invalid.
 * @param s (Str)
 * @param parent (const ComputedStyle*)
 * @param out (ComputedStyle**)
 * @return (bool)
 */
bool css_parse_filter(Str s, const ComputedStyle* parent, ComputedStyle** out) {
    return parse_one(S("filter"), s, parent, parent, out);
}

/**
 * Neither percentages nor relative units have a meaning here: DOMMatrix(string) rejects them.
 * @param s (Str)
 * @param m (f64[16])
 * @param flat (bool*)
 * @return (bool)
 */
bool css_parse_matrix(Str s, f64 m[16], bool* flat) {
    css_init();
    for (int i = 0; i < 16; i++)
        m[i] = i % 5 == 0;
    *flat = true;
    if (!str_trim(s).n)
        return true;
    Decls* d = decls_parse(S(""), (Str){0});
    bool ok  = decls_set(d, S("transform"), s, false) && d->d.n && d->d.p[0].v->t != VT_WIDE &&
              d->d.p[0].v->t != VT_RAW;
    if (ok) {
        Buf b = {0};
        decls_get(d, S("transform"), &b);
        Toks t  = {0};
        Arena a = {0};
        toks_collect(buf_str(&b), &a, false, &t);
        for (size_t i = 0; i < t.n; i++)
            if (t.p[i].type == TK_PCT ||
                (t.p[i].type == TK_DIM &&
                 (unit_id(t.p[i].s) < 0 || css_units[unit_id(t.p[i].s)].factor == 0)))
                ok = false;
        vec_free(&t);
        arena_free(&a);
        buf_free(&b);
    }
    if (ok) {
        Winner* w                           = xcalloc(PROP_LONGHANDS, sizeof *w);
        u64 set[(PROP_LONGHANDS + 63) / 64] = {0};
        w[PROP_transform]                   = (Winner){.v = d->d.p[0].v, .from = d};
        set[PROP_transform / 64] |= 1ull << (PROP_transform % 64);
        ComputeIn in      = {.win = w, .set = set, .pseudo = -1};
        ComputedStyle* cs = style_compute(&in);
        transform_matrix(cs->transform, cs->ntransform, 0, 0, m);
        static const char* const deep[] = {"3d", "x", "y", "z", "perspective"};
        for (size_t i = 0; i < s.n; i++)
            if (s.p[i] == '(') {
                size_t j = i;
                while (j && (ch_alpha(s.p[j - 1]) || ch_digit(s.p[j - 1])))
                    j--;
                Str f      = str_sub(s, j, i);
                bool plane = str_ieq(f, S("matrix")) || str_ieq(f, S("translatex")) ||
                             str_ieq(f, S("translatey")) || str_ieq(f, S("scalex")) ||
                             str_ieq(f, S("scaley")) || str_ieq(f, S("skewx")) ||
                             str_ieq(f, S("skewy"));
                for (size_t k = 0; k < ARRAY_LEN(deep) && !plane; k++) {
                    Str e = str_c(deep[k]);
                    if (f.n >= e.n && str_ieq(str_sub(f, f.n - e.n, f.n), e))
                        *flat = false;
                }
            }
        style_unref(cs);
        free(w);
    }
    decls_free(d);
    return ok;
}

/**
 * Parse a transform to a 2D matrix, dropping any 3D part; false when it is invalid.
 * @param s (Str)
 * @param out (Mat*)
 * @return (bool)
 */
bool css_parse_transform(Str s, Mat* out) {
    f64 m[16];
    bool flat, ok = css_parse_matrix(s, m, &flat);
    *out = (Mat){(f32)m[0], (f32)m[1], (f32)m[4], (f32)m[5], (f32)m[12], (f32)m[13]};
    return ok;
}

/**
 * Parse a length and resolve it to px, a rem being 16 px; false when it is invalid.
 * @param s (Str)
 * @param em (f32)
 * @param px (f32*)
 * @return (bool)
 */
bool css_parse_length(Str s, f32 em, f32* px) {
    css_init();
    static const G* g;
    if (!g)
        g = grammar_compile(S("<length>"));
    Arena a = {0};
    Toks t  = {0};
    toks_collect(arena_str(&a, s), &a, false, &t);
    PS p = {.t = t.p, .n = (int)t.n, .a = &a};
    const Val* v;
    bool ok = grammar_match_all(g, &p, &v);
    if (ok) {
        ComputedStyle f = *style_initial();
        u16 uses        = 0;
        f.font_size     = em;
        UnitEnv u       = {.font = &f, .root_size = 16, .uses = &uses};
        CalcEnv e       = unit_env(&u);
        f64 r           = 0;
        CalcNode leaf   = {.op = CO_LEAF, .unit = v->t == VT_NUM ? U_px : v->unit, .v = v->num};
        ok              = calc_eval(v->t == VT_CALC ? v->calc : &leaf, &e, &r);
        *px             = (f32)r;
    }
    vec_free(&t);
    arena_free(&a);
    return ok;
}
