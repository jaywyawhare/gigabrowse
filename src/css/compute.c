#include "css_int.h"
#include <math.h>
#include <stdio.h>

typedef struct PendEnt {
    const RawVal* raw;
    int n;
    DeclOut* out;
} PendEnt;

enum { PEND_MAX = 6 };

typedef struct Comp {
    const ComputeIn* in;
    ComputedStyle* cs;
    StylePriv* priv;
    const ComputedStyle* parent;
    InhData* own_inh;
    UnitEnv ue;
    CalcEnv env;
    ColorCtx cx;
    Arena tmp;
    PendEnt* pend;
    int npend;
    SubstCtx sx;
    u64 done[(PROP_LONGHANDS + 63) / 64];
} Comp;

/**
 * Release a block of inherited data and the blocks of ancestors only it kept alive.
 * @param i (InhData*)
 * @return (void)
 */
static void inh_unref(InhData* i) {
    while (i && --i->refs == 0) {
        InhData* b = i->base;
        arena_free(&i->a);
        free(i);
        i = b;
    }
}

/**
 * Take a reference to a computed style; NULL is allowed.
 * @param cs (ComputedStyle*)
 * @return (void)
 */
void style_ref(ComputedStyle* cs) {
    if (cs)
        cs->refs++;
}

/**
 * Drop a reference to a computed style, freeing it and its data with the last one.
 * @param cs (ComputedStyle*)
 * @return (void)
 */
void style_unref(ComputedStyle* cs) {
    while (cs && --cs->refs == 0) {
        StylePriv* p        = cs->priv;
        ComputedStyle* held = p->held;
        inh_unref(p->inh);
        varset_unref(p->vars);
        arena_free(&p->a);
        free(p);
        style_pool_put(cs);
        cs = held;
    }
}

/**
 * Return the arena for a property's data; inherited ones get a block children can share.
 * @param c (Comp*)
 * @param prop (int)
 * @return (Arena*)
 */
static Arena* arena_for(Comp* c, int prop) {
    if (!(css_props[prop].flags & PI_INHERITED))
        return &c->priv->a;
    if (!c->own_inh) {
        InhData* i = xcalloc(1, sizeof *i);
        arena_start(&i->a, 256 - 32);
        i->refs      = 1;
        i->base      = c->priv->inh;
        c->priv->inh = c->own_inh = i;
    }
    return &c->own_inh->a;
}

/**
 * Store a property's computed text for what the ComputedStyle fields cannot say.
 * @param c (Comp*)
 * @param prop (int)
 * @param s (Str)
 * @return (void)
 */
static void put_text(Comp* c, int prop, Str s) {
    Arena* a        = arena_for(c, prop);
    PropText *t     = arena_new(a, PropText),
             **head = css_props[prop].flags & PI_INHERITED ? &c->own_inh->texts : &c->priv->texts;
    t->prop         = (u16)prop;
    t->text         = arena_str(a, s);
    t->next         = *head;
    *head           = t;
}

/**
 * Return the stored computed text of a property; NULL when the fields say it all.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @return (const PropText*)
 */
const PropText* style_text_of(const ComputedStyle* cs, int prop) {
    if (css_props[prop].flags & PI_INHERITED) {
        for (const InhData* i = cs_priv(cs)->inh; i; i = i->base)
            for (const PropText* t = i->texts; t; t = t->next)
                if (t->prop == prop)
                    return t->text.n ? t : NULL;
        return NULL;
    }
    for (const PropText* t = cs_priv(cs)->texts; t; t = t->next)
        if (t->prop == prop)
            return t->text.n ? t : NULL;
    return NULL;
}

/**
 * Return a property's stored computed text, or an empty string.
 * @param cs (const ComputedStyle*)
 * @param prop (int)
 * @return (Str)
 */
Str style_text(const ComputedStyle* cs, int prop) {
    const PropText* t = style_text_of(cs, prop);
    return t ? t->text : (Str){0};
}

/**
 * Store the computed serialization of a value as the property's text.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @return (void)
 */
static void keep_text(Comp* c, int prop, const Val* v) {
    Buf b = {0};
    val_put_computed(&b, v, &c->env, &c->cx);
    put_text(c, prop, buf_str(&b));
    buf_free(&b);
}

/**
 * Return the metrics of the element's primary font, or typical ones without a font set.
 * @param u (const UnitEnv*)
 * @return (FontMetrics)
 */
static FontMetrics metrics_of(const UnitEnv* u) {
    *u->uses |= SU_FONT_METRICS;
    FontDesc d;
    font_desc_of(u->font, &d);
    FontSet* fs = u->se ? engine_fonts(u->se) : NULL;
    f32 s       = u->font->font_size;
    if (!fs)
        return (FontMetrics){.ascent     = s * 0.9f,
                             .descent    = s * 0.25f,
                             .x_height   = s / 2,
                             .cap_height = s * 0.7f,
                             .zero_width = s / 2,
                             .ideo_width = s};
    return font_metrics(fontstack_primary(fontstack_get(fs, &d)), s);
}

/**
 * Return the used line height in px; `normal` is measured from the font.
 * @param u (const UnitEnv*)
 * @return (f64)
 */
static f64 line_height_px(const UnitEnv* u) {
    if (!u->font->line_height_normal)
        return u->font->line_height;
    FontMetrics m = metrics_of(u);
    return m.ascent + m.descent + m.line_gap;
}

/**
 * Return the factor from one zoom to another, or 1 when either is unset.
 * @param z (f64)
 * @param from (f64)
 * @return (f64)
 */
static f64 zoom_ratio(f64 z, f64 from) { return z > 0 && from > 0 ? z / from : 1; }

/**
 * Give random() its number from 0 to 1, the same as long as the page and the element live.
 * @param u (const UnitEnv*)
 * @param px (f64*)
 * @return (bool) false without a page
 */
static bool random_base(const UnitEnv* u, f64* px) {
    const bool scoped = fmod(*px, 2) != 0;
    if (!u->se || (scoped && !u->el))
        return false;
    u64 h = (uintptr_t)u->se * 0x9E3779B97F4A7C15ull ^ (u64)*px;
    if (scoped) {
        *u->uses |= SU_ATTR;
        h ^= ((uintptr_t)u->el * 2 + u->self) * 0xC2B2AE3D27D4EB4Full;
    }
    h   = (h ^ h >> 31) * 0xBF58476D1CE4E5B9ull;
    h   = (h ^ h >> 27) * 0x94D049BB133111EBull;
    *px = (f64)((h ^ h >> 31) >> 11) / 9007199254740992.0;
    return true;
}

/**
 * Evaluate sibling-index() or sibling-count(); false without an element.
 * @param u (const UnitEnv*)
 * @param count (bool)
 * @param px (f64*)
 * @return (bool)
 */
static bool sibling_number(const UnitEnv* u, bool count, f64* px) {
    if (!u->el)
        return false;
    *u->uses |= SU_SIBLINGS | SU_ATTR;
    if (u->se)
        engine_counts_siblings(u->se);
    int n = 1;
    for (const Node* p = u->el->n.prev; p; p = p->prev)
        n += p->type == NODE_ELEMENT;
    for (const Node* p = count ? u->el->n.next : NULL; p; p = p->next)
        n += p->type == NODE_ELEMENT;
    *px = n;
    return true;
}

/**
 * Replace a viewport size by that of the nearest container on an axis CN_*, if there is one.
 * @param u (const UnitEnv*)
 * @param axis (int)
 * @param size (f64*)
 * @return (void)
 */
static void container_side(const UnitEnv* u, int axis, f64* size) {
    f32 w, h;
    Element* e = u->se && u->el ? engine_unit_container(u->se, u->el, axis, u->self) : NULL;
    if (e && engine_container_size(u->se, e, &w, &h))
        *size = axis == CN_INLINE ? w : h;
}

/**
 * Return the size in px of a viewport or container unit from U_vw to U_cqmax.
 * @param u (const UnitEnv*)
 * @param unit (u8)
 * @return (f64)
 */
static f64 view_unit(const UnitEnv* u, u8 unit) {
    static const MediaEnv dflt = {.width = 1280, .height = 720, .dpr = 1};
    const MediaEnv* m          = u->se ? engine_env(u->se) : &dflt;
    const f64 z                = u->zoom > 0 ? u->zoom : 1;
    f64 w = m->width * z, h = m->height * z;
    int k = (unit - U_vw) % 6;
    if (u->wm && (k == 2 || k == 3))
        k = 5 - k;
    if (unit >= U_cqw) {
        *u->uses |= SU_CONTAINER;
        if (k != 1 && k != 3)
            container_side(u, CN_INLINE, &w);
        if (k != 0 && k != 2)
            container_side(u, CN_BLOCK, &h);
    }
    *u->uses |= SU_VIEWPORT;
    switch (k) {
    case 0:
    case 2:
        return w / 100;
    case 1:
    case 3:
        return h / 100;
    case 4:
        return MIN(w, h) / 100;
    default:
        return MAX(w, h) / 100;
    }
}

/**
 * Resolve a relative unit or tree-counting function for an element; a CalcEnv.unit.
 * @param ud (void*)
 * @param unit (u8)
 * @param px (f64*)
 * @return (bool)
 */
static bool unit_px(void* ud, u8 unit, f64* px) {
    const UnitEnv* u = ud;
    const f64 em     = u->font->font_size;
    f32 v;
    switch (unit) {
    case UX_RANDOM:
        return random_base(u, px);
    case UX_SIBLING_INDEX:
    case UX_SIBLING_COUNT:
        return sibling_number(u, unit == UX_SIBLING_COUNT, px);
    case U_em:
        *px = em;
        return true;
    case U_rem:
        *u->uses |= SU_ROOT_FONT;
        *px = u->root ? u->root->font_size * zoom_ratio(u->zoom, u->root->zoom) : u->root_size;
        return true;
    case U_lh:
        *px = line_height_px(u);
        return true;
    case U_ex:
        v   = metrics_of(u).x_height;
        *px = v > 0 ? v : em / 2;
        return true;
    case U_ch:
        v   = u->upright ? (f32)em : metrics_of(u).zero_width;
        *px = v > 0 ? v : em / 2;
        return true;
    case U_cap: {
        FontMetrics m = metrics_of(u);
        *px           = m.cap_height > 0 ? m.cap_height : m.ascent;
        return true;
    }
    case U_ic:
        v   = metrics_of(u).ideo_width;
        *px = v > 0 ? v : em;
        return true;
    case U_rex:
    case U_rch:
    case U_rcap:
    case U_ric:
    case U_rlh: {
        UnitEnv r = *u;
        if (u->root)
            r.font = u->root;
        *u->uses |= SU_ROOT_FONT;
        return unit_px(&r,
                       unit == U_rex    ? U_ex
                       : unit == U_rch  ? U_ch
                       : unit == U_rcap ? U_cap
                       : unit == U_ric  ? U_ic
                                        : U_lh,
                       px);
    }
    default:
        if (unit < U_vw || unit > U_cqmax)
            return false;
        *px = view_unit(u, unit);
        return true;
    }
}

/**
 * Make the calculation environment that resolves units through `u`, which must outlive it.
 * @param u (UnitEnv*)
 * @return (CalcEnv)
 */
CalcEnv unit_env(UnitEnv* u) { return (CalcEnv){.ud = u, .unit = unit_px, .zoom = u->zoom}; }

#define MAX_PX 33554428.0

/**
 * Limit a length to the layout range; NaN becomes 0.
 * @param v (f64)
 * @return (f64)
 */
static f64 fix(f64 v) { return isnan(v) ? 0 : CLAMP(v, -MAX_PX, MAX_PX); }

/**
 * Clamp or round the result of a calculation to the range CR_* of its property.
 * @param v (f64)
 * @param range (u16)
 * @return (f64)
 */
static f64 ranged(f64 v, u16 range) {
    switch (range) {
    case CR_NONNEG:
        return MAX(v, 0);
    case CR_INT:
        return floor(v + 0.5);
    case CR_INT0:
        return MAX(floor(v + 0.5), 0);
    case CR_INT1:
        return MAX(floor(v + 0.5), 1);
    default:
        return v;
    }
}

/**
 * Number, or a dimension in its canonical unit.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param basis (f64)
 * @return (f64)
 */
static f64 numv(Comp* c, const Val* v, f64 basis) {
    f64 r = 0;
    if (!v)
        return 0;
    switch (v->t) {
    case VT_NUM:
        return v->num;
    case VT_PCT:
        return v->num / 100 * basis;
    case VT_DIM: {
        const UnitDef* u = &css_units[v->unit];
        if (u->factor != 0)
            return v->num * u->factor * (c->env.zoom > 0 && u->cat == CAT_LEN ? c->env.zoom : 1);
        return c->env.unit(c->env.ud, v->unit, &r) ? r * v->num : 0;
    }
    case VT_CALC: {
        CalcEnv e   = c->env;
        e.has_basis = true;
        e.basis     = basis;
        return calc_eval(v->calc, &e, &r) ? ranged(isnan(r) ? 0 : r, v->kw) : 0;
    }
    default:
        return 0;
    }
}

/**
 * Compute a value as px; percentages count as 0.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (f32)
 */
static f32 pxv(Comp* c, const Val* v) { return (f32)fix(numv(c, v, 0)); }

/**
 * Compute a value as a number, clamped to what an f32 holds; percentages count as fractions.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (f32)
 */
static f32 num1(Comp* c, const Val* v) { return (f32)CLAMP(numv(c, v, 1), -3.4e38, 3.4e38); }

/**
 * Compute a value as an integer in the range of i32.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (i32)
 */
static i32 intv(Comp* c, const Val* v) {
    f64 n = numv(c, v, 1);
    return (i32)CLAMP(n, -2147483647.0, 2147483647.0);
}

/**
 * Compute a calculation as a length, percentage, their sum, or a node kept in arena `a`.
 * @param c (Comp*)
 * @param n (const CalcNode*)
 * @param range (u16)
 * @param a (Arena*)
 * @return (Len)
 */
static Len calc_len(Comp* c, const CalcNode* n, u16 range, Arena* a) {
    n = calc_simplify(n, &c->env, &c->tmp);
    if (n->op == CO_LEAF) {
        f64 v = ranged(fix(n->v), range);
        return n->unit == U_PCT ? (Len){.kind = LEN_PCT, .pct = (f32)v}
                                : (Len){.kind = LEN_PX, .v = (f32)v};
    }
    if (n->op == CO_SUM && n->n == 2 && n->k[0]->op == CO_LEAF && n->k[1]->op == CO_LEAF &&
        (n->k[0]->unit == U_PCT) != (n->k[1]->unit == U_PCT)) {
        const CalcNode *p = n->k[0]->unit == U_PCT ? n->k[0] : n->k[1],
                       *x = p == n->k[0] ? n->k[1] : n->k[0];
        return (Len){.kind = LEN_CALC, .v = (f32)fix(x->v), .pct = (f32)fix(p->v)};
    }
    return (Len){.kind = LEN_CALC, .calc = calc_copy(n, a)};
}

static Len lenv(Comp* c, const Val* v, Arena* a);
static const CalcNode* len_node(Len l, Arena* a);

/**
 * Compute calc-size() as the length kind of its basis with the calculation attached.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (Len)
 */
static Len calc_size(Comp* c, const Val* v, Arena* a) {
    const CalcNode* n = calc_simplify(v->v[1]->calc, &c->env, &c->tmp);
    if (!val_kw(v->v[0], KW_any)) {
        Len in = lenv(c, v->v[0], &c->tmp);
        if (in.kind != LEN_PX && in.kind != LEN_PCT && in.kind != LEN_CALC) {
            if (in.calc)
                n = calc_nest_size(n, in.calc, &c->tmp);
            in.calc = n ? calc_copy(n, a) : NULL;
            return in;
        }
        if (calc_has_size(n)) {
            if (!(n = calc_nest_size(n, len_node(in, &c->tmp), &c->tmp)))
                return in;
            if (len_has_pct(in))
                return (Len){.kind = LEN_CALC, .calc = calc_copy(n, a), .pct = 1};
        }
    }
    Len l = (Len){.kind = LEN_PX, .calc = calc_copy(n, a)};
    l.v   = len_calc_size(l, 0, 0);
    return l;
}

/**
 * Compute a length value; keywords map to their LEN_* kind and unknown ones to auto.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (Len)
 */
static Len lenv(Comp* c, const Val* v, Arena* a) {
    if (!v)
        return (Len){0};
    switch (v->t) {
    case VT_KW:
        switch (v->kw) {
        case KW_none:
            return (Len){.kind = LEN_NONE};
        case KW_normal:
            return (Len){.kind = LEN_NORMAL};
        case KW_min_content:
            return (Len){.kind = LEN_MIN_CONTENT};
        case KW_max_content:
            return (Len){.kind = LEN_MAX_CONTENT};
        case KW_fit_content:
            return (Len){.kind = LEN_FIT_CONTENT, .pct = -1};
        case KW_stretch:
            return (Len){.kind = LEN_STRETCH, .pct = -1};
        case KW_content:
            return (Len){.kind = LEN_CONTENT};
        default:
            return (Len){.kind = LEN_AUTO};
        }
    case VT_PCT:
        return (Len){.kind = LEN_PCT, .pct = (f32)fix(v->num)};
    case VT_NUM:
        return (Len){.kind = LEN_PX, .v = (f32)fix(v->num)};
    case VT_DIM:
        if (v->unit == U_fr)
            return (Len){.kind = LEN_FR, .v = (f32)v->num};
        return (Len){.kind = LEN_PX, .v = pxv(c, v)};
    case VT_CALC:
        if (v->unit == CAT_FLEX)
            return (Len){.kind = LEN_FR, .v = num1(c, v)};
        return calc_len(c, v->calc, v->kw, a);
    case VT_FN:
        if (v->kw == KW_calc_size)
            return calc_size(c, v, a);
        else {
            Len l  = lenv(c, v->v[0], a);
            l.kind = v->kw == KW_stretch ? LEN_STRETCH : LEN_FIT_CONTENT;
            return l;
        }
    default:
        return (Len){0};
    }
}

/**
 * Resolve a colour value against the element's colour and scheme.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (ColorAbs)
 */
static ColorAbs colabs(Comp* c, const Val* v) { return color_resolve(v->col, &c->cx); }

/**
 * Resolve a colour value to sRGB for painting.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (Color)
 */
static Color colv(Comp* c, const Val* v) { return color_to_srgb(colabs(c, v)); }

/**
 * Colour of a colour property: remembers the text of colours sRGB cannot spell.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @return (Color)
 */
static Color colp(Comp* c, int prop, const Val* v) {
    ColorAbs a = colabs(c, v);
    if (a.space > CS_HWB || a.none) {
        Buf b = {0};
        color_put_abs(&b, a);
        put_text(c, prop, buf_str(&b));
        buf_free(&b);
    } else if (style_text_of(c->cs, prop))
        put_text(c, prop, (Str){"", 0});
    return color_to_srgb(a);
}

/**
 * Compute a border or outline width, snapped to whole device pixels but at least one.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (f32)
 */
static f32 line_width(Comp* c, const Val* v) {
    f64 w   = v->t == VT_KW ? (v->kw == KW_thin     ? 1
                               : v->kw == KW_medium ? 3
                                                    : 5) *
                                  (c->env.zoom > 0 ? c->env.zoom : 1)
                            : MAX(numv(c, v, 0), 0);
    f64 dpr = c->in->se ? engine_env(c->in->se)->dpr : 1;
    if (!(dpr > 0))
        dpr = 1;
    if (w > 0)
        w = w * dpr < 1 ? 1 / dpr : floor(w * dpr + 1e-6) / dpr;
    return (f32)fix(w);
}

/**
 * Append a colour stop or hint to a gradient; angles become percentages of a turn.
 * @param c (Comp*)
 * @param im (CssImage*)
 * @param cap (int*)
 * @param col (Color)
 * @param pos (const Val*)
 * @param angle (bool)
 * @param hint (bool)
 * @param a (Arena*)
 * @return (void)
 */
static void add_stop(Comp* c, CssImage* im, int* cap, Color col, const Val* pos, bool angle,
                     bool hint, Arena* a) {
    if (im->nstops == *cap) {
        int n   = MAX(8, *cap * 2);
        void* p = arena_alloc(a, sizeof *im->stops * (size_t)n);
        if (im->nstops)
            memcpy(p, im->stops, sizeof *im->stops * (size_t)im->nstops);
        im->stops = p;
        *cap      = n;
    }
    Len l = {0};
    if (pos) {
        if (angle && pos->t != VT_PCT)
            l = (Len){.kind = LEN_PCT, .pct = (f32)(numv(c, pos, 360) / 360 * 100)};
        else
            l = lenv(c, pos, a);
    }
    im->stops[im->nstops].c       = col;
    im->stops[im->nstops].pos     = l;
    im->stops[im->nstops].has_pos = pos != NULL;
    im->stops[im->nstops].is_hint = hint;
    im->nstops++;
}

/**
 * Return the colour at `t` between gradient stops `i` and `j` in the gradient's own space.
 * @param im (const CssImage*)
 * @param i (int)
 * @param j (int)
 * @param t (f32)
 * @return (Color)
 */
Color css_image_mix(const CssImage* im, int i, int j, f32 t) {
    return color_to_srgb(color_mix(im->abs[i], im->abs[j], t, im->space, im->hue));
}

static void position(Comp* c, const Val* v, Len* x, Len* y, Arena* a);

/**
 * Return the colour space of a gradient's `in ...` clause and its hue method.
 * @param v (const Val*)
 * @param hue (u8*)
 * @return (u8)
 */
static u8 interp_of(const Val* v, u8* hue) {
    static const u16 pl[] = {
        KW_lab,     KW_oklab,        KW_lch,         KW_oklch,      KW_hsl,
        KW_hwb,     KW_srgb,         KW_srgb_linear, KW_display_p3, KW_display_p3_linear,
        KW_a98_rgb, KW_prophoto_rgb, KW_rec2020,     KW_xyz,        KW_xyz_d50,
        KW_xyz_d65};
    static const u8 sp[] = {CS_LAB,     CS_OKLAB,     CS_LCH,     CS_OKLCH,
                            CS_HSL,     CS_HWB,       CS_SRGB,    CS_SRGB_LINEAR,
                            CS_P3,      CS_P3_LINEAR, CS_A98,     CS_PROPHOTO,
                            CS_REC2020, CS_XYZ_D65,   CS_XYZ_D50, CS_XYZ_D65};
    u16 k                = v->t == VT_KW ? v->kw : v->v[0]->kw;
    *hue                 = 0;
    if (v->t == VT_SEQ && v->v[1]) {
        u16 h = v->v[1]->v[0]->kw;
        *hue  = h == KW_longer ? 1 : h == KW_increasing ? 2 : h == KW_decreasing ? 3 : 0;
    }
    for (size_t i = 0; i < ARRAY_LEN(pl); i++)
        if (pl[i] == k)
            return sp[i];
    return CS_SRGB;
}

/**
 * Set the angle or the corner of a linear gradient; -webkit- names the side it starts from.
 * @param c (Comp*)
 * @param dir (const Val*)
 * @param webkit (bool)
 * @param im (CssImage*)
 * @return (void)
 */
static void gradient_line(Comp* c, const Val* dir, bool webkit, CssImage* im) {
    if (dir->t != VT_SEQ) {
        im->angle = num1(c, dir);
        if (webkit)
            im->angle = 90 - im->angle;
        return;
    }
    const Val* s  = webkit ? dir : dir->v[1];
    im->to_corner = true;
    im->cx        = val_kw(s->v[0], KW_left) ? -1 : s->v[0] ? 1 : 0;
    im->cy        = val_kw(s->v[1], KW_top) ? -1 : s->v[1] ? 1 : 0;
    if (webkit) {
        im->cx = (i8)-im->cx;
        im->cy = (i8)-im->cy;
    }
    if (!im->cx || !im->cy) {
        im->to_corner = false;
        im->angle     = im->cy < 0 ? 0 : im->cx > 0 ? 90 : im->cy > 0 ? 180 : 270;
        im->cx = im->cy = 0;
    }
}

/**
 * Set the shape and the extent of a radial gradient, radii with lengths in arena `a`.
 * @param c (Comp*)
 * @param g (const Val*)
 * @param im (CssImage*)
 * @param a (Arena*)
 * @return (void)
 */
static void gradient_ellipse(Comp* c, const Val* g, CssImage* im, Arena* a) {
    const Val *sh = g->v[0], *sz = g->v[1];
    im->shape = val_kw(sh, KW_circle) || (!sh && sz && sz->t != VT_KW && sz->t != VT_LIST);
    if (sz && sz->t == VT_KW)
        im->extent = sz->kw == KW_closest_side     ? 1
                     : sz->kw == KW_closest_corner ? 2
                     : sz->kw == KW_farthest_side  ? 3
                                                   : 0;
    else if (sz) {
        im->extent = 4;
        im->rx     = lenv(c, sz->t == VT_LIST ? sz->v[0] : sz, a);
        im->ry     = sz->t == VT_LIST ? lenv(c, sz->v[1], a) : im->rx;
    }
}

/**
 * Append the colour stops and hints, and pick the interpolation space; stops live in arena `a`.
 * @param c (Comp*)
 * @param stops (const Val*)
 * @param interp (const Val*)
 * @param im (CssImage*)
 * @param a (Arena*)
 * @return (void)
 */
static void gradient_stops(Comp* c, const Val* stops, const Val* interp, CssImage* im, Arena* a) {
    int cap     = 0;
    bool modern = false, missing = false, conic = im->kind == IMG_CONIC;
    ColorAbs* cols = arena_array(&c->tmp, ColorAbs, stops->n * 2 + 1);
    for (u32 i = 0; i < stops->n; i++) {
        const Val* s = stops->v[i];
        if (s->t != VT_SEQ) {
            cols[im->nstops] = (ColorAbs){0};
            add_stop(c, im, &cap, (Color){0}, s, conic, true, a);
            continue;
        }
        ColorAbs ca = colabs(c, s->v[0]);
        modern |= ca.space > CS_HWB || ca.none;
        missing |= ca.none != 0;
        Color col        = color_to_srgb(ca);
        const Val* p     = s->v[1];
        cols[im->nstops] = ca;
        add_stop(c, im, &cap, col, p ? p->v[0] : NULL, conic, false, a);
        if (p && p->n > 1) {
            cols[im->nstops] = ca;
            add_stop(c, im, &cap, col, p->v[1], conic, false, a);
        }
    }
    u8 hue = 0, sp = interp ? interp_of(interp, &hue) : modern ? CS_OKLAB : CS_SRGB;
    if (sp == CS_SRGB && !missing)
        return;
    im->abs   = memcpy(arena_array(a, ColorAbs, (size_t)im->nstops), cols,
                       sizeof *cols * (size_t)im->nstops);
    im->space = sp;
    im->hue   = hue;
}

/**
 * Compute any gradient function to a CssImage with its stops in arena `a`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (CssImage)
 */
static CssImage gradient(Comp* c, const Val* v, Arena* a) {
    CssImage im = {.angle = 180};
    u16 k       = v->kw;
    im.repeat   = k == KW_repeating_linear_gradient || k == KW_repeating_radial_gradient ||
                  k == KW_repeating_conic_gradient;
    bool webkit = k == KW__webkit_linear_gradient,
         conic  = k == KW_conic_gradient || k == KW_repeating_conic_gradient;
    im.kind     = conic                                                          ? IMG_CONIC
                  : k == KW_radial_gradient || k == KW_repeating_radial_gradient ? IMG_RADIAL
                                                                                 : IMG_LINEAR;
    im.px = im.py     = (Len){.kind = LEN_PCT, .pct = 50};
    const Val* pre    = v->v[0] ? v->v[0]->v[0] : NULL;
    const Val* g      = pre && !webkit ? pre->v[0] : pre;
    const Val* interp = pre && !webkit && pre->v[1] ? pre->v[1]->v[1] : NULL;
    if (im.kind == IMG_LINEAR) {
        if (g)
            gradient_line(c, g, webkit, &im);
    } else {
        if (conic) {
            im.angle = g && g->v[0] ? num1(c, g->v[0]->v[1]) : 0;
            if (!isfinite(im.angle))
                im.angle = 0;
        }
        if (g && g->v[1])
            position(c, g->v[1]->v[1], &im.px, &im.py, a);
        if (g && !conic && g->v[0])
            gradient_ellipse(c, g->v[0], &im, a);
    }
    gradient_stops(c, v->v[1], interp, &im, a);
    return im;
}

/**
 * Report whether an image MIME type can be decoded, for image-set() with type().
 * @param t (Str)
 * @return (bool)
 */
static bool type_supported(Str t) {
    static const char* const ok[] = {"image/png",    "image/jpeg",    "image/gif",
                                     "image/webp",   "image/svg+xml", "image/bmp",
                                     "image/x-icon", "image/apng",    "image/avif"};
    for (size_t i = 0; i < ARRAY_LEN(ok); i++)
        if (str_ieq(t, str_c(ok[i])))
            return true;
    return false;
}

static bool as_stored(Comp* c);

/**
 * Compute an <image>, choosing by scheme and resolution; IMG_NONE when there is none.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (CssImage)
 */
static CssImage imagev(Comp* c, const Val* v, Arena* a) {
    if (!v || v->t == VT_KW)
        return (CssImage){0};
    if (v->t == VT_URL)
        return (CssImage){.kind      = v->url->abs.n ? IMG_URL : IMG_NONE,
                          .url       = arena_str(a, v->url->abs),
                          .as_stored = as_stored(c)};
    if (v->t != VT_FN)
        return (CssImage){0};
    if (v->kw == KW_light_dark)
        return imagev(c, v->v[c->cx.dark ? 2 : 0], a);
    if (v->kw == KW_image) {
        CssImage im   = {.kind = IMG_LINEAR, .angle = 180, .nstops = 2};
        im.stops      = arena_alloc(a, sizeof *im.stops * 2);
        im.stops[0].c = im.stops[1].c = colv(c, v->v[0]);
        return im;
    }
    if (v->kw != KW_image_set && v->kw != KW__webkit_image_set)
        return gradient(c, v, a);
    f64 dpr = c->in->se ? engine_env(c->in->se)->dpr : 1, best = 0;
    const Val *pick = NULL, *l = v->v[0];
    for (u32 i = 0; i < l->n; i++) {
        const Val* o = l->v[i]->v[1];
        f64 r        = o && o->v[0] ? numv(c, o->v[0], 1) : 1;
        if (o && o->v[1] && !type_supported(val_str(o->v[1]->v[0])))
            continue;
        if (!pick || (best < dpr ? r > best : r >= dpr && r < best)) {
            pick = l->v[i]->v[0];
            best = r;
        }
    }
    if (!pick || !(best > 0))
        return (CssImage){0};
    CssImage im = imagev(c, pick, a);
    im.density  = (f32)best * (im.density > 0 ? im.density : 1);
    return im;
}

/**
 * Return a length as a calculation node allocated in `a`.
 * @param l (Len)
 * @param a (Arena*)
 * @return (const CalcNode*)
 */
static const CalcNode* len_node(Len l, Arena* a) {
    if (l.calc)
        return l.calc;
    if (l.kind == LEN_PX) {
        CalcNode* x = arena_new(a, CalcNode);
        *x          = (CalcNode){.op = CO_LEAF, .unit = U_px, .v = l.v};
        return x;
    }
    CalcNode *s = arena_new(a, CalcNode), *x = arena_array(a, CalcNode, 2);
    x[0]    = (CalcNode){.op = CO_LEAF, .unit = U_PCT, .v = l.pct};
    x[1]    = (CalcNode){.op = CO_LEAF, .unit = U_px, .v = l.v};
    *s      = (CalcNode){.op = CO_SUM, .n = 2, .k = arena_array(a, const CalcNode*, 2)};
    s->k[0] = &x[0];
    s->k[1] = &x[1];
    return s;
}

/**
 * Add two lengths, keeping percentages symbolic.
 * @param x (Len)
 * @param y (Len)
 * @param a (Arena*)
 * @return (Len)
 */
static Len len_sum(Len x, Len y, Arena* a) {
    if (!x.calc && !y.calc)
        return (Len){.kind = LEN_CALC, .v = x.v + y.v, .pct = x.pct + y.pct};
    CalcNode* s = arena_new(a, CalcNode);
    *s          = (CalcNode){.op = CO_SUM, .n = 2, .k = arena_array(a, const CalcNode*, 2)};
    s->k[0]     = len_node(x, a);
    s->k[1]     = len_node(y, a);
    return (Len){.kind = LEN_CALC, .calc = s};
}

/**
 * Turn an offset from the far edge into one from the near edge: 100% minus it.
 * @param l (Len)
 * @param a (Arena*)
 * @return (Len)
 */
static Len len_from_far(Len l, Arena* a) {
    if (l.calc) {
        CalcNode *neg = arena_new(a, CalcNode), *sum = arena_new(a, CalcNode),
                 *h = arena_new(a, CalcNode);
        *neg        = (CalcNode){.op = CO_NEGATE, .n = 1, .k = arena_array(a, const CalcNode*, 1)};
        neg->k[0]   = l.calc;
        *h          = (CalcNode){.op = CO_LEAF, .unit = U_PCT, .v = 100};
        *sum        = (CalcNode){.op = CO_SUM, .n = 2, .k = arena_array(a, const CalcNode*, 2)};
        sum->k[0]   = h;
        sum->k[1]   = neg;
        return (Len){.kind = LEN_CALC, .calc = sum};
    }
    if (l.v == 0)
        return (Len){.kind = LEN_PCT, .pct = 100 - l.pct};
    return (Len){.kind = LEN_CALC, .v = -l.v, .pct = 100 - l.pct};
}

/**
 * Compute one axis of a position from an edge keyword and an offset; either may be NULL.
 * @param c (Comp*)
 * @param e (const Val*)
 * @param o (const Val*)
 * @param a (Arena*)
 * @return (Len)
 */
static Len pos_axis(Comp* c, const Val* e, const Val* o, Arena* a) {
    Len l = {.kind = LEN_PCT};
    if (!e)
        return lenv(c, o, a);
    bool far = e->kw == KW_right || e->kw == KW_bottom;
    if (!o) {
        l.pct = e->kw == KW_center ? 50 : far ? 100 : 0;
        return l;
    }
    l = lenv(c, o, a);
    return far ? len_from_far(l, a) : l;
}

/**
 * Compute both axes of a <position>.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param x (Len*)
 * @param y (Len*)
 * @param a (Arena*)
 * @return (void)
 */
static void position(Comp* c, const Val* v, Len* x, Len* y, Arena* a) {
    *x = pos_axis(c, v->v[0], v->v[1], a);
    *y = pos_axis(c, v->v[2], v->v[3], a);
}

/**
 * Compute one layer of background-position-x or background-position-y.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (Len)
 */
static Len pos_item(Comp* c, const Val* v, Arena* a) {
    return v->t == VT_SEQ  ? pos_axis(c, v->v[0], v->v[1], a)
           : v->t == VT_KW ? pos_axis(c, v, NULL, a)
                           : lenv(c, v, a);
}

/**
 * Return the PF_* flags of the block a winning declaration came from; 0 without one.
 * @param w (const Winner*)
 * @return (u8)
 */
static u8 parse_flags_of(const Winner* w) { return w->from ? w->from->flags : 0; }

/**
 * Runs var() etc. for a longhand (VT_RAW) or a shorthand (VT_PENDING).
 * @param c (Comp*)
 * @param prop (int)
 * @param w (const Winner*)
 * @return (const Val*) NULL when invalid at computed-value time
 */
static const Val* __attribute__((noinline)) substituted(Comp* c, int prop, const Winner* w) {
    const RawVal* raw = w->v->raw;
    int target        = w->v->t == VT_PENDING ? w->v->kw : prop;
    if (w->v->t == VT_PENDING && w->as)
        prop = w->as;
    for (int i = 0; i < c->npend; i++)
        if (c->pend[i].raw == raw) {
            for (int k = 0; k < c->pend[i].n; k++)
                if (c->pend[i].out[k].prop == prop)
                    return c->pend[i].out[k].v;
            return NULL;
        }
    Buf b = {0};
    DeclOut out[MAX_LONGHANDS];
    int n         = 0;
    c->sx.tainted = c->sx.looped = false;
    if (subst_text(&c->sx, raw, &b)) {
        Str text = arena_str(&c->tmp, buf_str(&b));
        Toks t   = {0};
        toks_collect(text, &c->tmp, false, &t);
        if (t.n == 1 && t.p[0].type == TK_IDENT && css_is_wide(t.p[0].kw)) {
            if (t.p[0].kw == KW_revert || t.p[0].kw == KW_revert_layer ||
                t.p[0].kw == KW_revert_rule)
                engine_late_wide(raw, t.p[0].kw);
            Val* x = arena_new(&c->tmp, Val);
            *x     = (Val){.t = VT_WIDE, .kw = t.p[0].kw};
            buf_free(&b);
            vec_free(&t);
            return x;
        }
        PS p = {.t        = t.p,
                .n        = (int)t.n,
                .a        = &c->tmp,
                .base_url = raw->base_url,
                .flags    = parse_flags_of(w) | (c->sx.tainted ? PF_TAINTED : 0),
                .written  = raw->text};
        n    = prop_parse(target, &p, out);
        vec_free(&t);
    }
    buf_free(&b);
    if (w->v->t == VT_PENDING) {
        if (!c->pend)
            c->pend = arena_array(&c->tmp, PendEnt, PEND_MAX);
        int at          = c->npend < PEND_MAX ? c->npend++ : PEND_MAX - 1;
        c->pend[at].raw = raw;
        c->pend[at].n   = n;
        c->pend[at].out = n ? arena_array(&c->tmp, DeclOut, n) : NULL;
        if (n)
            memcpy(c->pend[at].out, out, sizeof *out * (size_t)n);
    }
    for (int k = 0; k < n; k++)
        if (out[k].prop == prop)
            return out[k].v;
    return NULL;
}

typedef enum { SRC_VALUE, SRC_INHERIT, SRC_INITIAL } Src;

/**
 * Report whether the cascade has a winner for a longhand.
 * @param c (const Comp*)
 * @param prop (int)
 * @return (bool)
 */
static bool is_set(const Comp* c, int prop) { return c->in->set[prop / 64] >> (prop % 64) & 1; }

/**
 * Tell where a property's value comes from: inherited, initial, or the value in `*out`.
 * @param c (Comp*)
 * @param prop (int)
 * @param out (const Val**)
 * @return (Src)
 */
static Src source(Comp* c, int prop, const Val** out) {
    *out      = NULL;
    Src unset = css_props[prop].flags & PI_INHERITED ? SRC_INHERIT : SRC_INITIAL;
    if (!is_set(c, prop))
        return unset;
    const Winner* w = &c->in->win[prop];
    const Val* v    = w->v;
    if (v->t == VT_RAW || v->t == VT_PENDING)
        v = substituted(c, prop, w);
    if (!v)
        return unset;
    if (v->t == VT_WIDE)
        return v->kw == KW_inherit ? SRC_INHERIT : v->kw == KW_initial ? SRC_INITIAL : unset;
    *out = v;
    return SRC_VALUE;
}

/**
 * Report whether image-orientation is `none`, so that EXIF rotation is not applied.
 * @param c (Comp*)
 * @return (bool)
 */
static bool as_stored(Comp* c) {
    const Val* v;
    const Src s = source(c, PROP_image_orientation, &v);
    return s == SRC_VALUE ? val_kw(v, KW_none)
                          : s == SRC_INHERIT && c->parent &&
                                str_eq(style_text(c->parent, PROP_image_orientation), S("none"));
}

/**
 * Report whether a colour depends on currentcolor; a missing one does.
 * @param v (const Val*)
 * @return (bool)
 */
static bool uses_current(const Val* v) {
    if (!v || v->t != VT_COLOR)
        return !v;
    Buf b = {0};
    color_put(&b, v->col);
    bool r = str_find(buf_str(&b), S("currentcolor")) >= 0;
    buf_free(&b);
    return r;
}

static const u16 bg_props[9] = {
    PROP_background_image,  PROP_background_position_x, PROP_background_position_y,
    PROP_background_size,   PROP_background_repeat,     PROP_background_attachment,
    PROP_background_origin, PROP_background_clip,       PROP_background_blend_mode};
static const u16 mask_props[7] = {PROP_mask_image,    PROP_mask_position, PROP_mask_size,
                                  PROP_mask_repeat,   PROP_mask_origin,   PROP_mask_clip,
                                  PROP_mask_composite};

/**
 * Return a layer keyword's index in the BgLayer encoding of its property.
 * @param prop (int)
 * @param v (const Val*)
 * @return (u8)
 */
static u8 kwx(int prop, const Val* v) {
    static const u16 box[]  = {KW_border_box, KW_padding_box, KW_content_box, KW_text,
                               KW_fill_box,   KW_stroke_box,  KW_view_box,    KW_no_clip};
    static const u16 comp[] = {KW_add, KW_subtract, KW_intersect, KW_exclude};
    if (v->t == VT_SEQ)
        return v->v[0] ? v->v[1] ? 9 : 8 : 3;
    if (prop == PROP_background_attachment)
        return v->kw == KW_fixed ? 1 : v->kw == KW_local ? 2 : 0;
    const u16* l = prop == PROP_mask_composite ? comp : box;
    for (u8 i = 0; i < (l == comp ? 4 : 8); i++)
        if (l[i] == v->kw)
            return i;
    return 0;
}

/**
 * Map a blend mode keyword to BLEND_*.
 * @param kw (u16)
 * @return (u8)
 */
static u8 blendv(u16 kw) {
    static const u16 k[] = {
        KW_normal,      KW_multiply,   KW_screen,     KW_overlay,    KW_darken,      KW_lighten,
        KW_color_dodge, KW_color_burn, KW_hard_light, KW_soft_light, KW_difference,  KW_exclusion,
        KW_hue,         KW_saturation, KW_color,      KW_luminosity, KW_plus_lighter};
    static const u8 b[] = {BLEND_SRC_OVER,   BLEND_MULTIPLY,   BLEND_SCREEN,      BLEND_OVERLAY,
                           BLEND_DARKEN,     BLEND_LIGHTEN,    BLEND_COLOR_DODGE, BLEND_COLOR_BURN,
                           BLEND_HARD_LIGHT, BLEND_SOFT_LIGHT, BLEND_DIFFERENCE,  BLEND_EXCLUSION,
                           BLEND_HUE,        BLEND_SATURATION, BLEND_COLOR,       BLEND_LUMINOSITY,
                           BLEND_PLUS};
    for (size_t i = 0; i < ARRAY_LEN(k); i++)
        if (k[i] == kw)
            return b[i];
    return 0;
}

/**
 * Set both axes of background-repeat or mask-repeat on a layer.
 * @param l (BgLayer*)
 * @param v (const Val*)
 * @return (void)
 */
static void set_repeat(BgLayer* l, const Val* v) {
    if (v->t == VT_KW) {
        l->repeat_x = v->kw == KW_repeat_y;
        l->repeat_y = v->kw == KW_repeat_x;
        return;
    }
    static const u16 k[] = {KW_repeat, KW_no_repeat, KW_space, KW_round};
    for (u8 i = 0; i < 4; i++) {
        if (v->v[0]->kw == k[i])
            l->repeat_x = i;
        if (v->v[v->n - 1]->kw == k[i])
            l->repeat_y = i;
    }
}

/**
 * Set background-size or mask-size on a layer: cover, contain or two lengths.
 * @param c (Comp*)
 * @param l (BgLayer*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (void)
 */
static void set_size(Comp* c, BgLayer* l, const Val* v, Arena* a) {
    l->size_kw = val_kw(v, KW_cover) ? 1 : val_kw(v, KW_contain) ? 2 : 0;
    l->size_w = l->size_h = (Len){0};
    if (v->t == VT_LIST) {
        l->size_w = lenv(c, v->v[0], a);
        if (v->n > 1)
            l->size_h = lenv(c, v->v[1], a);
    }
}

/**
 * Compute one item of a background or mask longhand into a layer.
 * @param c (Comp*)
 * @param prop (int)
 * @param l (BgLayer*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (void)
 */
static void set_layer(Comp* c, int prop, BgLayer* l, const Val* v, Arena* a) {
    switch (prop) {
    case PROP_background_image:
    case PROP_mask_image:
        l->img = imagev(c, v, a);
        break;
    case PROP_background_position_x:
        l->pos_x = pos_item(c, v, a);
        break;
    case PROP_background_position_y:
        l->pos_y = pos_item(c, v, a);
        break;
    case PROP_mask_position:
        position(c, v, &l->pos_x, &l->pos_y, a);
        break;
    case PROP_background_size:
    case PROP_mask_size:
        set_size(c, l, v, a);
        break;
    case PROP_background_repeat:
    case PROP_mask_repeat:
        set_repeat(l, v);
        break;
    case PROP_background_attachment:
        l->attach = kwx(prop, v);
        break;
    case PROP_background_origin:
    case PROP_mask_origin:
        l->origin = kwx(prop, v);
        break;
    case PROP_background_clip:
    case PROP_mask_clip:
        l->clip = kwx(prop, v);
        break;
    case PROP_background_blend_mode:
        l->blend = blendv(v->kw);
        break;
    case PROP_mask_composite:
        l->blend = kwx(prop, v);
        break;
    default:
        break;
    }
}

/**
 * Copy the fields of one background or mask longhand from another layer.
 * @param prop (int)
 * @param d (BgLayer*)
 * @param s (const BgLayer*)
 * @return (void)
 */
static void copy_layer(int prop, BgLayer* d, const BgLayer* s) {
    switch (prop) {
    case PROP_background_image:
    case PROP_mask_image:
        d->img = s->img;
        break;
    case PROP_background_position_x:
        d->pos_x = s->pos_x;
        break;
    case PROP_background_position_y:
        d->pos_y = s->pos_y;
        break;
    case PROP_mask_position:
        d->pos_x = s->pos_x;
        d->pos_y = s->pos_y;
        break;
    case PROP_background_size:
    case PROP_mask_size:
        d->size_kw = s->size_kw;
        d->size_w  = s->size_w;
        d->size_h  = s->size_h;
        break;
    case PROP_background_repeat:
    case PROP_mask_repeat:
        d->repeat_x = s->repeat_x;
        d->repeat_y = s->repeat_y;
        break;
    case PROP_background_attachment:
        d->attach = s->attach;
        break;
    case PROP_background_origin:
    case PROP_mask_origin:
        d->origin = s->origin;
        break;
    case PROP_background_clip:
    case PROP_mask_clip:
        d->clip = s->clip;
        break;
    default:
        d->blend = s->blend;
        break;
    }
}

/**
 * Keep the parent style alive because this one borrows its pointers.
 * @param c (Comp*)
 * @param what (u64)
 * @return (void)
 */
static void hold_parent(Comp* c, u64 what) {
    c->priv->uses |= SU_EXPLICIT_INHERIT;
    c->priv->inherits |= what;
    if (c->in->parent && !c->priv->held) {
        c->priv->held = (ComputedStyle*)(uintptr_t)c->in->parent;
        style_ref(c->priv->held);
    }
}

/**
 * Computed form of images: a gradient's position as two offsets from the top left, and the default
 * position and angle left out.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (const Val*)
 */
static const Val* abs_image(Comp* c, const Val* v) {
    if (!v || !VT_IS_LIST(v->t))
        return v;
    Arena* a = &c->tmp;
    if (v->t == VT_FN && v->kw == KW_light_dark)
        return abs_image(c, v->v[c->cx.dark ? 2 : 0]);
    const Val* pre =
        v->t == VT_FN && v->n && v->v[0] && v->v[0]->t == VT_SEQ ? v->v[0]->v[0] : NULL;
    bool conic  = v->kw == KW_conic_gradient || v->kw == KW_repeating_conic_gradient,
         radial = v->kw == KW_radial_gradient || v->kw == KW_repeating_radial_gradient;
    if (v->t == VT_FN && (conic || radial)) {
        const Val* g = pre ? pre->v[0] : NULL;
        if (!g)
            return v;
        const Val *first = g->v[0], *at = g->v[1];
        if (conic && first && num1(c, first->v[1]) == 0)
            first = NULL;
        if (at) {
            Len x, y;
            position(c, at->v[1], &x, &y, a);
            if (x.kind == LEN_PCT && y.kind == LEN_PCT && x.pct == 50 && y.pct == 50)
                at = NULL;
            else {
                Buf b = {0};
                put_len(&b, x);
                buf_putc(&b, ' ');
                put_len(&b, y);
                RawVal* raw = arena_new(a, RawVal);
                raw->text   = arena_str(a, buf_str(&b));
                buf_free(&b);
                Val* t          = arena_new(a, Val);
                *t              = (Val){.t = VT_RAW, .raw = raw};
                const Val* k[2] = {at->v[0], t};
                at              = val_new_list(a, VT_SEQ, 0, k, 2);
            }
        }
        const Val* g2[2] = {first, at};
        const Val* p2[2] = {first || at ? val_new_list(a, VT_SEQ, 0, g2, 2) : NULL, pre->v[1]};
        const Val* h[2]  = {val_new_list(a, VT_SEQ, 0, p2, 2), v->v[0]->v[1]};
        const Val* r[2]  = {p2[0] || p2[1] ? val_new_list(a, VT_SEQ, 0, h, 2) : NULL, v->v[1]};
        return val_new_list(a, VT_FN, v->kw, r, 2);
    }
    const Val** k = arena_array(a, const Val*, v->n + 1);
    for (u32 i = 0; i < v->n; i++)
        k[i] = abs_image(c, v->v[i]);
    return val_new_list(a, v->t, v->kw, k, (int)v->n);
}

/**
 * Report whether an image value holds something a CssImage cannot give back as text.
 * @param v (const Val*)
 * @return (bool)
 */
static bool has_gradient(const Val* v) {
    if (v && v->t == VT_URL)
        return v->url->mods.n > 0;
    if (!v || !VT_IS_LIST(v->t))
        return false;
    if (v->t == VT_FN)
        return true;
    for (u32 i = 0; i < v->n; i++)
        if (has_gradient(v->v[i]))
            return true;
    return false;
}

/**
 * Compute a group of background or mask longhands to layers, repeating short lists.
 * @param c (Comp*)
 * @param props (const u16*)
 * @param np (int)
 * @param out (const BgLayer**)
 * @param nout (int*)
 * @param lens (u8*)
 * @param pl (const BgLayer*)
 * @param plens (const u8*)
 * @return (void)
 */
static void compute_layers(Comp* c, const u16* props, int np, const BgLayer** out, int* nout,
                           u8* lens, const BgLayer* pl, const u8* plens) {
    bool any = false;
    for (int i = 0; i < np; i++)
        any |= is_set(c, props[i]);
    if (!any)
        return;
    const Val* v[9];
    Src src[9];
    int n[9], max = 1;
    for (int i = 0; i < np; i++) {
        src[i] = source(c, props[i], &v[i]);
        if (src[i] == SRC_INHERIT) {
            hold_parent(c, ANY_PROP);
            if (!pl)
                src[i] = SRC_INITIAL;
        }
        if (src[i] == SRC_INITIAL)
            v[i] = css_initial_val[props[i]];
        n[i] = src[i] == SRC_INHERIT ? MAX(plens[i], 1)
               : v[i]->t == VT_COMMA ? (int)MIN(v[i]->n, 255u)
                                     : 1;
        max  = MAX(max, n[i]);
    }
    Arena* a   = &c->priv->a;
    BgLayer* l = arena_array(a, BgLayer, max);
    for (int i = 0; i < np; i++) {
        lens[i] = (u8)n[i];
        if (src[i] == SRC_INHERIT) {
            const PropText* t = style_text_of(c->parent, props[i]);
            if (t)
                put_text(c, props[i], t->text);
        } else if (i == 0 && has_gradient(v[i]))
            keep_text(c, props[i], abs_image(c, v[i]));
        for (int k = 0; k < max; k++) {
            if (k >= n[i])
                copy_layer(props[i], &l[k], &l[k % n[i]]);
            else if (src[i] == SRC_INHERIT)
                copy_layer(props[i], &l[k], &pl[k]);
            else
                set_layer(c, props[i], &l[k], v[i]->t == VT_COMMA ? v[i]->v[k] : v[i], a);
        }
    }
    *out  = l;
    *nout = n[0];
}

/**
 * Compute an easing function; the control points of linear() go to arena `a`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (Timing)
 */
static Timing timing(Comp* c, const Val* v, Arena* a) {
    static const struct {
        u16 kw;
        f32 p[4];
    } named[] = {{KW_linear, {0, 0, 1, 1}},
                 {KW_ease, {.25f, .1f, .25f, 1}},
                 {KW_ease_in, {.42f, 0, 1, 1}},
                 {KW_ease_out, {0, 0, .58f, 1}},
                 {KW_ease_in_out, {.42f, 0, .58f, 1}}};

    Timing t = {0};
    if (v->t == VT_KW) {
        for (size_t i = 0; i < ARRAY_LEN(named); i++)
            if (named[i].kw == v->kw)
                memcpy(t.v, named[i].p, sizeof t.v);
        return t;
    }
    if (v->kw == KW_cubic_bezier) {
        for (int i = 0; i < 4; i++)
            t.v[i] = num1(c, v->v[0]->v[i]);
        t.v[0] = CLAMP(t.v[0], 0, 1);
        t.v[2] = CLAMP(t.v[2], 0, 1);
        return t;
    }
    if (v->kw == KW_steps) {
        t.kind       = 1;
        t.steps      = MAX(intv(c, v->v[0]), 1);
        const Val* j = v->n > 1 && v->v[1] ? v->v[1]->v[1] : NULL;
        t.jump       = !j                                            ? 1
                       : j->kw == KW_start || j->kw == KW_jump_start ? 0
                       : j->kw == KW_jump_none                       ? 2
                       : j->kw == KW_jump_both                       ? 3
                                                                     : 1;
        if (t.jump == 2)
            t.steps = MAX(t.steps, 2);
        return t;
    }
    const Val* l = v->v[0];
    t.kind       = 2;
    t.pts        = arena_alloc(a, sizeof *t.pts * l->n * 2);
    f32 mx       = -INFINITY;
    for (u32 i = 0; i < l->n; i++) {
        const Val* ps = l->v[i]->v[1];
        for (u32 k = 0; k < (ps ? ps->n : 1); k++) {
            f32 x = ps ? num1(c, ps->v[k]) : i == 0 ? 0 : i + 1 == l->n ? MAX(mx, 1) : NAN;
            if (!isnan(x))
                mx = x = MAX(x, mx);
            t.pts[t.npts].x   = x;
            t.pts[t.npts++].y = num1(c, l->v[i]->v[0]);
        }
    }
    for (int i = 1; i < t.npts; i++)
        if (isnan(t.pts[i].x)) {
            int j = i;
            while (isnan(t.pts[j].x))
                j++;
            for (int k = i; k < j; k++)
                t.pts[k].x = t.pts[i - 1].x +
                             (t.pts[j].x - t.pts[i - 1].x) * (f32)(k - i + 1) / (f32)(j - i + 1);
        }
    return t;
}

/**
 * Parse an easing function outside a style; false when invalid. `text` may be NULL.
 * @param s (Str)
 * @param a (Arena*)
 * @param out (Timing*)
 * @param text (Str*)
 * @return (bool)
 */
bool css_parse_easing(Str s, Arena* a, Timing* out, Str* text) {
    css_init();
    static const G* g;
    if (!g)
        g = grammar_compile(S("<easing>"));
    Toks t = {0};
    toks_collect(arena_str(a, s), a, false, &t);
    PS p = {.t = t.p, .n = (int)t.n, .a = a};
    const Val* v;
    bool ok = grammar_match_all(g, &p, &v);
    if (ok) {
        Comp c   = {.cs   = (ComputedStyle*)(uintptr_t)style_initial(),
                    .priv = cs_priv(style_initial())};
        u16 uses = 0;
        c.ue     = (UnitEnv){.font = style_initial(), .root_size = 16, .uses = &uses};
        c.env    = unit_env(&c.ue);
        c.cx.env = &c.env;
        *out     = timing(&c, v, a);
        if (text) {
            Buf b = {0};
            val_put(&b, v);
            *text = arena_str(a, buf_str(&b));
            buf_free(&b);
        }
    }
    vec_free(&t);
    return ok;
}

/**
 * cubic-bezier(), steps() and linear() keep their text; keywords come back from the numbers.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @param longer (bool)
 * @return (void)
 */
static void timing_text(Comp* c, int prop, const Val* v, bool longer) {
    u32 n   = v->t == VT_COMMA ? v->n : 1;
    bool fn = false;
    for (u32 i = 0; i < n; i++)
        fn |= (v->t == VT_COMMA ? v->v[i] : v)->t == VT_FN;
    if (!fn && !longer)
        return;
    Buf b = {0};
    for (u32 i = 0; i < n; i++) {
        const Val* x = v->t == VT_COMMA ? v->v[i] : v;
        if (i)
            buf_puts(&b, S(", "));
        if (x->t == VT_FN && x->kw == KW_linear) {
            Timing t = timing(c, x, &c->tmp);
            buf_puts(&b, S("linear("));
            for (int k = 0; k < t.npts; k++) {
                if (k)
                    buf_puts(&b, S(", "));
                css_put_num(&b, t.pts[k].y);
                buf_putc(&b, ' ');
                css_put_num(&b, t.pts[k].x);
                buf_putc(&b, '%');
            }
            buf_putc(&b, ')');
        } else
            val_put_computed(&b, x, &c->env, &c->cx);
    }
    put_text(c, prop, buf_str(&b));
    buf_free(&b);
}

/**
 * Lists longer than the property list lose entries in the struct but not in getComputedStyle.
 * @param c (Comp*)
 * @param first (int)
 * @param np (int)
 * @param v (const Val* const*)
 * @param n (int)
 * @param timing_at (int)
 * @return (void)
 */
static void long_lists(Comp* c, int first, int np, const Val* const* v, int n, int timing_at) {
    for (int i = 1; i < np; i++) {
        bool more = v[i]->t == VT_COMMA && (int)v[i]->n > n;
        if (i == timing_at)
            timing_text(c, first + i, v[i], more);
        else if (more)
            keep_text(c, first + i, v[i]);
    }
}

/**
 * Return the position of a value's keyword in a list, or 0.
 * @param v (const Val*)
 * @param l (const u16*)
 * @param n (int)
 * @return (u8)
 */
static u8 kw_pos(const Val* v, const u16* l, int n) {
    for (int i = 0; i < n; i++)
        if (v->kw == l[i])
            return (u8)i;
    return 0;
}

/**
 * Return the name of an identifier or string value; 0 for a keyword such as none.
 * @param v (const Val*)
 * @return (Atom)
 */
static Atom name_atom(const Val* v) { return v->t == VT_KW ? 0 : atom(val_str(v)); }

/**
 * Collect the values of `np` consecutive longhands, initial ones where nothing is set.
 * @param c (Comp*)
 * @param first (int)
 * @param np (int)
 * @param v (const Val**)
 * @param any (bool*)
 * @return (u32) bit i: the longhand at i is inherited
 */
static u32 group_values(Comp* c, int first, int np, const Val** v, bool* any) {
    u32 inherited = 0;
    *any          = false;
    for (int i = 0; i < np; i++) {
        *any |= is_set(c, first + i);
        Src s = source(c, first + i, &v[i]);
        if (s == SRC_INHERIT)
            inherited |= 1u << i;
        if (s != SRC_VALUE)
            v[i] = css_initial_val[first + i];
    }
    return inherited;
}

/**
 * Take over longhands from an item of a list of the parent, whose own lists may be shorter than it.
 * @param t (Transition*)
 * @param pa (const ComputedStyle*)
 * @param k (int)
 * @param which (u32) bit i: transition-property and those after it
 * @return (void)
 */
static void inherit_transition(Transition* t, const ComputedStyle* pa, int k, u32 which) {
    if (!pa->ntransitions)
        return;
    const Transition* p = &pa->transitions[k % pa->ntransitions];
    if (which & 1) {
        t->prop   = p->prop;
        t->custom = p->custom;
    }
    if (which & 2)
        t->dur = p->dur;
    if (which & 4)
        t->tf = p->tf;
    if (which & 8)
        t->delay = p->delay;
    if (which & 16)
        t->discrete = p->discrete;
}

/**
 * The same for the animation-* longhands.
 * @param t (Animation*)
 * @param pa (const ComputedStyle*)
 * @param k (int)
 * @param which (u32) bit i: animation-name and those after it
 * @return (void)
 */
static void inherit_animation(Animation* t, const ComputedStyle* pa, int k, u32 which) {
    if (!pa->nanimations)
        return;
    const Animation* p = &pa->animations[k % pa->nanimations];
    if (which & 1)
        t->name = p->name;
    if (which & 2)
        t->dur = p->dur;
    if (which & 4)
        t->tf = p->tf;
    if (which & 8)
        t->delay = p->delay;
    if (which & 16)
        t->iters = p->iters;
    if (which & 32)
        t->dir = p->dir;
    if (which & 64)
        t->fill = p->fill;
    if (which & 128)
        t->paused = p->paused;
    if (which & 256)
        t->composition = p->composition;
}

#define ITEM(l, k) ((l)->t == VT_COMMA ? (l)->v[(k) % (l)->n] : (l))

/**
 * Compute the transition-* longhands to one list, repeating the shorter ones.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_transitions(Comp* c) {
    const Val* v[5];
    bool any;
    ComputedStyle* cs   = c->cs;
    const u32 inherited = group_values(c, PROP_transition_property, 5, v, &any);
    if (!any)
        return;
    if (inherited)
        hold_parent(c, ANY_PROP);
    if (inherited == (1u << 5) - 1) {
        cs->transitions  = c->parent->transitions;
        cs->ntransitions = c->parent->ntransitions;
        memcpy(c->priv->trans_len, cs_priv(c->parent)->trans_len, sizeof c->priv->trans_len);
        return;
    }
    if (val_kw(v[0], KW_none)) {
        cs->ntransitions = 0;
        cs->transitions  = arena_array(&c->priv->a, Transition, 1);
        long_lists(c, PROP_transition_property, 5, v, 0, 2);
        return;
    }
    int n = v[0]->t == VT_COMMA ? (int)v[0]->n : 1;
    if (inherited & 1)
        n = MAX(1, c->parent->ntransitions);
    Transition* t = arena_array(&c->priv->a, Transition, n);
    for (int i = 0; i < n; i++) {
        const Val* p = ITEM(v[0], (u32)i);
        t[i].prop    = 0xFFFF;
        if (p->t == VT_IDENT) {
            int id    = css_prop_id(val_str(p));
            t[i].prop = id >= 0 ? (u16)id : 0xFFFE;
            if (id < 0)
                t[i].custom = atom(val_str(p));
        }
        t[i].dur      = num1(c, ITEM(v[1], (u32)i));
        t[i].tf       = timing(c, ITEM(v[2], (u32)i), &c->priv->a);
        t[i].delay    = num1(c, ITEM(v[3], (u32)i));
        t[i].discrete = val_kw(ITEM(v[4], (u32)i), KW_allow_discrete);
        inherit_transition(&t[i], c->parent, i, inherited);
    }
    cs->transitions  = t;
    cs->ntransitions = n;
    long_lists(c, PROP_transition_property, 5, v, n, 2);
    for (int i = 0; i < 5; i++)
        c->priv->trans_len[i] = inherited >> i & 1 && c->parent->ntransitions
                                    ? cs_priv(c->parent)->trans_len[i]
                                    : (u8)(v[i]->t == VT_COMMA ? MIN(v[i]->n, 255u) : 1);
}

/**
 * Compute the animation-* longhands to one list, repeating the shorter ones.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_animations(Comp* c) {
    const Val* v[9];
    bool any;
    ComputedStyle* cs   = c->cs;
    const u32 inherited = group_values(c, PROP_animation_name, 9, v, &any);
    if (!any)
        return;
    if (inherited)
        hold_parent(c, ANY_PROP);
    if (inherited == (1u << 9) - 1) {
        cs->animations  = c->parent->animations;
        cs->nanimations = c->parent->nanimations;
        memcpy(c->priv->anim_len, cs_priv(c->parent)->anim_len, sizeof c->priv->anim_len);
        return;
    }
    int n = v[0]->t == VT_COMMA ? (int)v[0]->n : 1;
    if (inherited & 1)
        n = MAX(1, c->parent->nanimations);
    Animation* t            = arena_array(&c->priv->a, Animation, n);
    static const u16 dir[]  = {KW_normal, KW_reverse, KW_alternate, KW_alternate_reverse},
                     fill[] = {KW_none, KW_forwards, KW_backwards, KW_both},
                     comp[] = {KW_replace, KW_add, KW_accumulate};
    for (int i = 0; i < n; i++) {
        u32 k            = (u32)i;
        t[i].name        = name_atom(ITEM(v[0], k));
        t[i].dur         = ITEM(v[1], k)->t == VT_KW ? 0 : num1(c, ITEM(v[1], k));
        t[i].tf          = timing(c, ITEM(v[2], k), &c->priv->a);
        t[i].delay       = num1(c, ITEM(v[3], k));
        t[i].iters       = val_kw(ITEM(v[4], k), KW_infinite) ? -1 : num1(c, ITEM(v[4], k));
        t[i].dir         = kw_pos(ITEM(v[5], k), dir, 4);
        t[i].fill        = kw_pos(ITEM(v[6], k), fill, 4);
        t[i].paused      = val_kw(ITEM(v[7], k), KW_paused);
        t[i].composition = kw_pos(ITEM(v[8], k), comp, 3);
        inherit_animation(&t[i], c->parent, i, inherited);
    }
    cs->animations  = t;
    cs->nanimations = n;
    for (int i = 0; i < n; i++)
        if (ITEM(v[0], (u32)i)->t == VT_STR) {
            keep_text(c, PROP_animation_name, v[0]);
            break;
        }
    long_lists(c, PROP_animation_name, 9, v, n, 2);
    for (int i = 0; i < 9; i++)
        c->priv->anim_len[i] = inherited >> i & 1 && c->parent->nanimations
                                   ? cs_priv(c->parent)->anim_len[i]
                                   : (u8)(v[i]->t == VT_COMMA ? MIN(v[i]->n, 255u) : 1);
}

/**
 * Report whether the font family is just monospace, whose default size is 13px.
 * @param cs (const ComputedStyle*)
 * @return (bool)
 */
static bool only_monospace(const ComputedStyle* cs) {
    return cs->nfamilies == 1 && cs->families[0] == ATOM("monospace");
}

/**
 * Compute font-family; generic names are folded to lower case, words joined by one space.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_family(Comp* c) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    Src s = source(c, PROP_font_family, &v);
    if (s == SRC_INITIAL) {
        cs->families  = style_initial()->families;
        cs->nfamilies = style_initial()->nfamilies;
    }
    if (s != SRC_VALUE)
        return;
    Atom* f = arena_array(arena_for(c, PROP_font_family), Atom, v->n);
    for (u32 i = 0; i < v->n; i++) {
        const Val* x = v->v[i];
        if (x->t != VT_LIST) {
            u16 k = x->t == VT_IDENT ? kw_id(val_str(x)) : 0;
            f[i]  = k == KW_serif || k == KW_sans_serif || k == KW_monospace || k == KW_cursive ||
                            k == KW_fantasy || k == KW_system_ui || k == KW_math || k == KW_emoji
                        ? atom(kw_str(k))
                        : atom(val_str(x));
            continue;
        }
        Buf b = {0};
        for (u32 k = 0; k < x->n; k++) {
            if (k)
                buf_putc(&b, ' ');
            buf_puts(&b, val_str(x->v[k]));
        }
        f[i] = atom(buf_str(&b));
        buf_free(&b);
    }
    cs->families  = f;
    cs->nfamilies = (int)v->n;
}

/**
 * Return what the user wants font sizes multiplied by.
 * @param c (const Comp*)
 * @return (f32)
 */
static f32 text_scale(const Comp* c) {
    const f32 k = c->in->se ? engine_env(c->in->se)->text_scale : 0;
    return k > 0 ? k : 1;
}

/**
 * Resolve a length that text is measured with.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param basis (f32)
 * @return (f64)
 */
static f64 text_len(Comp* c, const Val* v, f32 basis) {
    const f64 was = c->env.zoom;
    c->env.zoom   = (was > 0 ? was : 1) * (f64)text_scale(c);
    const f64 px  = numv(c, v, basis);
    c->env.zoom   = was;
    return px;
}

/**
 * Tell whether a font-size is a part of that of the parent, as a percentage or in em.
 * @param v (const Val*)
 * @return (bool)
 */
static bool relative_size(const Val* v) {
    return v->t == VT_PCT || (v->t == VT_DIM && (v->unit == U_em || v->unit == U_ex)) ||
           (v->t == VT_KW && (v->kw == KW_larger || v->kw == KW_smaller));
}

/**
 * Compute font-size.
 * @param c (Comp*)
 * @param pa (const ComputedStyle*)
 * @return (void)
 */
static void compute_size(Comp* c, const ComputedStyle* pa) {
    static const u16 sizes[] = {KW_xx_small, KW_x_small, KW_small,    KW_medium,
                                KW_large,    KW_x_large, KW_xx_large, KW_xxx_large};
    static const f32 px[]    = {9, 10, 13, 16, 18, 24, 32, 48};
    static const f32 mono[]  = {9, 9, 10, 13, 16, 20, 26, 40};
    ComputedStyle* cs        = c->cs;
    f32 kw                   = c->in->parent ? cs_priv(c->parent)->kw_size : 16;
    bool fixed               = c->in->parent && cs_priv(c->parent)->fixed_size;
    f32 size                 = pa->font_size;
    const Val* v;
    Src s = is_set(c, PROP_font_size) ? source(c, PROP_font_size, &v) : SRC_INHERIT;
    if (s == SRC_INITIAL) {
        kw    = 16;
        fixed = false;
    } else if (s == SRC_VALUE) {
        kw    = 0;
        fixed = fixed || !relative_size(v);
        if (v->t == VT_KW) {
            for (int i = 0; i < 8; i++)
                if (sizes[i] == v->kw) {
                    kw    = px[i];
                    fixed = false;
                }
            if (v->kw == KW_larger)
                size = pa->font_size * 1.2f;
            else if (v->kw == KW_smaller)
                size = pa->font_size / 1.2f;
        } else
            size = (f32)CLAMP(text_len(c, v, pa->font_size), 0, 10000);
    }
    const bool narrow = only_monospace(cs);
    if (kw > 0) {
        for (int i = 0; narrow && i < 8; i++)
            if (px[i] == kw)
                size = mono[i];
        size = (narrow ? size : kw) * (cs->zoom > 0 ? cs->zoom : 1) * text_scale(c);
    } else if (!fixed && narrow != only_monospace(pa))
        size = narrow ? size * 13 / 16 : size * 16 / 13;
    cs->font_size       = size;
    c->priv->kw_size    = kw;
    c->priv->fixed_size = fixed;
}

/**
 * Compute font-weight; a fractional weight is kept as text beside the whole number.
 * @param c (Comp*)
 * @param pa (const ComputedStyle*)
 * @return (void)
 */
static void compute_weight(Comp* c, const ComputedStyle* pa) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    Src s = source(c, PROP_font_weight, &v);
    if (s != SRC_INHERIT && style_text_of(cs, PROP_font_weight))
        put_text(c, PROP_font_weight, (Str){"", 0});
    if (s == SRC_INITIAL)
        cs->font_weight = 400;
    if (s != SRC_VALUE)
        return;
    int w = pa->font_weight;
    if (v->t != VT_KW) {
        f64 x           = CLAMP(numv(c, v, 1), 1, 1000);
        cs->font_weight = (i32)x;
        if (x != floor(x)) {
            Buf t = {0};
            css_put_num(&t, x);
            put_text(c, PROP_font_weight, buf_str(&t));
            buf_free(&t);
        }
    } else if (v->kw == KW_bolder)
        cs->font_weight = w < 350 ? 400 : w < 550 ? 700 : w < 900 ? 900 : w;
    else if (v->kw == KW_lighter)
        cs->font_weight = w < 100 ? w : w < 550 ? 100 : w < 750 ? 400 : 700;
    else
        cs->font_weight = v->kw == KW_bold ? 700 : 400;
}

/**
 * Compute font-stretch in percent.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_stretch(Comp* c) {
    static const u16 k[] = {KW_ultra_condensed, KW_extra_condensed, KW_condensed,
                            KW_semi_condensed,  KW_normal,          KW_semi_expanded,
                            KW_expanded,        KW_extra_expanded,  KW_ultra_expanded};
    static const f32 p[] = {50, 62.5f, 75, 87.5f, 100, 112.5f, 125, 150, 200};
    const Val* v;
    Src s = source(c, PROP_font_stretch, &v);
    if (s == SRC_INITIAL)
        c->cs->font_stretch = 100;
    else if (s == SRC_VALUE)
        c->cs->font_stretch =
            v->t == VT_KW ? p[kw_pos(v, k, 9)] : (f32)CLAMP(numv(c, v, 100), 0, 10000);
}

/**
 * Compute font-style; an oblique angle is kept as text, 0deg being normal.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_slant(Comp* c) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    Src s = source(c, PROP_font_style, &v);
    if (s == SRC_INITIAL)
        cs->font_style = 0;
    else if (s == SRC_VALUE)
        cs->font_style = val_kw(v, KW_normal) ? 0 : val_kw(v, KW_italic) ? 1 : 2;
    if (s == SRC_VALUE && v->t == VT_SEQ) {
        f64 deg = CLAMP(numv(c, v->v[1], 0), -90, 90);
        Buf t   = {0};
        if (deg == 0) {
            cs->font_style = 0;
            buf_puts(&t, S("normal"));
        } else {
            buf_puts(&t, S("oblique "));
            css_put_num(&t, deg);
            buf_puts(&t, S("deg"));
        }
        put_text(c, PROP_font_style, buf_str(&t));
        buf_free(&t);
    } else if (s != SRC_INHERIT && style_text_of(cs, PROP_font_style))
        put_text(c, PROP_font_style, (Str){"", 0});
}

/**
 * Compute font-variation-settings, sorted by tag; the last of equal tags wins.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_variations(Comp* c) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    Src s = source(c, PROP_font_variation_settings, &v);
    if (s != SRC_INHERIT) {
        cs->font_vars  = NULL;
        cs->nfont_vars = 0;
    }
    if (s != SRC_VALUE || v->t != VT_COMMA)
        return;
    FontVariation* f = arena_array(arena_for(c, PROP_font_variation_settings), FontVariation, v->n);
    int n            = 0;
    for (u32 i = 0; i < v->n; i++) {
        FontVariation x = {.value = num1(c, v->v[i]->v[1])};
        memcpy(x.tag, v->v[i]->v[0]->s, 4);
        int k = 0;
        while (k < n && memcmp(f[k].tag, x.tag, 4) < 0)
            k++;
        if (k < n && !memcmp(f[k].tag, x.tag, 4)) {
            f[k] = x;
            continue;
        }
        memmove(f + k + 1, f + k, sizeof *f * (size_t)(n++ - k));
        f[k] = x;
    }
    cs->font_vars  = f;
    cs->nfont_vars = n;
}

/**
 * Compute line-height: percentages and em use this element's font size, lh the parent's line.
 * @param c (Comp*)
 * @param pa (const ComputedStyle*)
 * @return (void)
 */
static void __attribute__((noinline)) compute_line_height(Comp* c, const ComputedStyle* pa) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    Src s = source(c, PROP_line_height, &v);
    if (s == SRC_INITIAL || (s == SRC_VALUE && v->t == VT_KW)) {
        cs->line_height_normal = true;
        cs->line_height        = 0;
        cs->line_height_num    = -1;
    } else if (s == SRC_VALUE) {
        cs->line_height        = pa->line_height;
        cs->line_height_normal = pa->line_height_normal;
        c->ue.font             = cs;
        f32 num = -1, px = 0;
        if (v->t == VT_NUM || (v->t == VT_CALC && v->unit == CAT_NUM))
            num = num1(c, v);
        else
            px = (f32)fix(MAX(text_len(c, v, cs->font_size), 0));
        cs->line_height_normal = false;
        cs->line_height_num    = num;
        cs->line_height        = px;
        c->ue.font             = pa;
    }
}

/**
 * Compute font-size, weight, stretch, style, variations and line-height against `pa`.
 * @param c (Comp*)
 * @param pa (const ComputedStyle*)
 * @return (void)
 */
static void compute_font_rest(Comp* c, const ComputedStyle* pa) {
    compute_size(c, pa);
    if (is_set(c, PROP_font_weight))
        compute_weight(c, pa);
    if (is_set(c, PROP_font_stretch))
        compute_stretch(c);
    if (is_set(c, PROP_font_style))
        compute_slant(c);
    if (is_set(c, PROP_font_variation_settings))
        compute_variations(c);
    if (is_set(c, PROP_line_height))
        compute_line_height(c, pa);
}

/**
 * Compute the font properties against a parent scaled by zoom or root text scale.
 * @param c (Comp*)
 * @param pa (const ComputedStyle*)
 * @param grow (f32)
 * @return (void)
 */
static void __attribute__((noinline)) compute_font_scaled(Comp* c, const ComputedStyle* pa,
                                                          f32 grow) {
    ComputedStyle big = *pa;
    big.font_size *= grow;
    big.line_height *= grow;
    c->ue.font = &big;
    compute_font_rest(c, &big);
}

/**
 * Compute the font properties and line-height, which the em, ex and lh of all others refer to.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_font(Comp* c) {
    ComputedStyle* cs       = c->cs;
    const ComputedStyle* pa = c->parent;
    c->ue.font              = pa;
    if (is_set(c, PROP_font_family))
        compute_family(c);
    const f32 grow = (f32)zoom_ratio(cs->zoom, pa->zoom) * (c->in->parent ? 1 : text_scale(c));
    if (UNLIKELY(grow != 1))
        compute_font_scaled(c, pa, grow);
    else
        compute_font_rest(c, pa);
    if (cs->line_height_num >= 0)
        cs->line_height = cs->line_height_num * cs->font_size;
    c->ue.font = cs;
}

/**
 * Append an OpenType feature setting; the caller guarantees room.
 * @param f (FontFeature*)
 * @param n (int*)
 * @param tag (const char*)
 * @param v (u32)
 * @return (void)
 */
static void add_feature(FontFeature* f, int* n, const char* tag, u32 v) {
    memcpy(f[*n].tag, tag, 4);
    f[(*n)++].value = v;
}

enum { MAX_ALTERNATES = 32 };

/**
 * Start the features with those of font-variant-alternates.
 * @param c (Comp*)
 * @param f (FontFeature*) room for MAX_ALTERNATES
 * @return (int) how many
 */
static int alternate_features(Comp* c, FontFeature* f) {
    const ComputedStyle* cs = c->cs;
    const Val* v;
    const Src s = source(c, PROP_font_variant_alternates, &v);
    int n       = 0;
    if (is_set(c, PROP_font_variant_alternates) && s != SRC_INHERIT)
        return s == SRC_VALUE && c->in->el
                   ? css_alternates(c->in->se, c->in->el, cs, v, f, MAX_ALTERNATES)
                   : 0;
    for (int i = 0; i < cs->nfont_features - cs->nfont_features_own && n < MAX_ALTERNATES; i++)
        if (css_is_alternate(&cs->font_features[i]))
            f[n++] = cs->font_features[i];
    return n;
}

/**
 * font-variant-* first, then font-feature-settings, which wins in the shaper.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_features(Comp* c) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    static const int props[] = {PROP_font_feature_settings,  PROP_font_variant_ligatures,
                                PROP_font_variant_numeric,   PROP_font_variant_east_asian,
                                PROP_font_variant_position,  PROP_font_variant_caps,
                                PROP_font_variant_alternates};
    bool any                 = false;
    for (size_t i = 0; i < ARRAY_LEN(props); i++)
        any |= is_set(c, props[i]);
    if (!any)
        return;
    const FontFeature* own =
        cs->font_features ? cs->font_features + cs->nfont_features - cs->nfont_features_own : NULL;
    int nown = cs->nfont_features_own;
    Arena* a = arena_for(c, PROP_font_feature_settings);
    if (is_set(c, PROP_font_feature_settings)) {
        Src s = source(c, PROP_font_feature_settings, &v);
        if (s != SRC_INHERIT) {
            own  = NULL;
            nown = 0;
        }
        if (s == SRC_VALUE && v->t == VT_COMMA) {
            FontFeature* f = arena_array(&c->tmp, FontFeature, v->n);
            nown           = 0;
            for (u32 i = 0; i < v->n; i++) {
                FontFeature x = {.value = v->v[i]->n > 1 && v->v[i]->v[1]
                                              ? (u32)MAX(intv(c, v->v[i]->v[1]), 0)
                                              : 1};
                memcpy(x.tag, v->v[i]->v[0]->s, 4);
                int k = 0;
                while (k < nown && memcmp(f[k].tag, x.tag, 4) < 0)
                    k++;
                if (k < nown && !memcmp(f[k].tag, x.tag, 4)) {
                    f[k] = x;
                    continue;
                }
                memmove(f + k + 1, f + k, sizeof *f * (size_t)(nown++ - k));
                f[k] = x;
            }
            own = f;
        }
    }
    FontFeature* f = arena_array(a, FontFeature, nown + 24 + MAX_ALTERNATES);
    int n          = alternate_features(c, f);
    u8 lig         = cs->fv_ligatures;
    if (lig == 0xAA) {
        add_feature(f, &n, "liga", 0);
        add_feature(f, &n, "clig", 0);
        add_feature(f, &n, "calt", 0);
    } else {
        if (lig & 3) {
            add_feature(f, &n, "liga", lig & 1);
            add_feature(f, &n, "clig", lig & 1);
        }
        if (lig & 12)
            add_feature(f, &n, "dlig", lig >> 2 & 1);
        if (lig & 48)
            add_feature(f, &n, "hlig", lig >> 4 & 1);
        if (lig & 192)
            add_feature(f, &n, "calt", lig >> 6 & 1);
    }
    static const char num[8][5] = {"lnum", "onum", "pnum", "tnum", "frac", "afrc", "ordn", "zero"};
    for (int i = 0; i < 8; i++)
        if (cs->fv_numeric & 1 << i)
            add_feature(f, &n, num[i], 1);
    static const char ea[9][5] = {"jp78", "jp83", "jp90", "jp04", "smpl",
                                  "trad", "fwid", "pwid", "ruby"};
    for (int i = 0; i < 9; i++)
        if (cs->fv_east_asian & 1 << i)
            add_feature(f, &n, ea[i], 1);
    if (cs->fv_position)
        add_feature(f, &n, cs->fv_position == 1 ? "subs" : "sups", 1);
    if (cs->font_variant_caps) {
        static const char* const caps[] = {"", "smcp", "smcp", "pcap", "pcap", "unic", "titl"};
        add_feature(f, &n, caps[MIN(cs->font_variant_caps, 6)], 1);
        if (cs->font_variant_caps == 2)
            add_feature(f, &n, "c2sc", 1);
        if (cs->font_variant_caps == 4)
            add_feature(f, &n, "c2pc", 1);
    }
    if (nown)
        memcpy(f + n, own, sizeof *f * (size_t)nown);
    cs->font_features      = n + nown ? f : NULL;
    cs->nfont_features     = n + nown;
    cs->nfont_features_own = nown;
}

/**
 * Return the text after the slash of a `content` property.
 * @param c (Comp*)
 * @param l (const Val*) the list there, or NULL
 * @return (Str) NULL without one, or when a counter is in it
 */
static Str content_alt(Comp* c, const Val* l) {
    Buf b = {0};
    buf_puts(&b, S(""));
    for (u32 i = 0; l && i < l->n; i++) {
        if (l->v[i]->t != VT_STR) {
            buf_free(&b);
            return (Str){0};
        }
        buf_puts(&b, val_str(l->v[i]));
    }
    Str alt = l ? arena_str(&c->priv->a, buf_str(&b)) : (Str){0};
    buf_free(&b);
    return alt;
}

/**
 * Compute the `content` property to a list of strings, counters, quotes and images.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (void)
 */
static void compute_content(Comp* c, const Val* v) {
    ComputedStyle* cs = c->cs;
    Arena* a          = &c->priv->a;
    cs->content       = (Content){0};
    if (v->t == VT_KW) {
        cs->content.none = v->kw == KW_none;
        return;
    }
    const Val* l      = v->v[0];
    cs->content.items = arena_alloc(a, sizeof *cs->content.items * l->n);
    cs->content.n     = (int)l->n;
    cs->content.alt   = content_alt(c, v->v[1]);
    if (has_gradient(l) || v->v[1])
        keep_text(c, PROP_content, abs_image(c, v));
    for (u32 i = 0; i < l->n; i++) {
        const Val* x = l->v[i];
#define IT cs->content.items[i]
        if (x->t == VT_STR) {
            IT.kind = CT_STR;
            IT.s    = arena_str(a, val_str(x));
        } else if (x->t == VT_KW)
            IT.kind = x->kw == KW_open_quote      ? CT_OPEN_QUOTE
                      : x->kw == KW_close_quote   ? CT_CLOSE_QUOTE
                      : x->kw == KW_no_open_quote ? CT_NO_OPEN_QUOTE
                                                  : CT_NO_CLOSE_QUOTE;
        else if (x->t == VT_FN && (x->kw == KW_counter || x->kw == KW_counters)) {
            int st  = x->kw == KW_counter ? 1 : 3;
            IT.kind = x->kw == KW_counter ? CT_COUNTER : CT_COUNTERS;
            IT.name = atom(val_str(x->v[0]));
            if (x->kw == KW_counters)
                IT.sep = arena_str(a, val_str(x->v[2]));
            const Val* ls = (int)x->n > st && x->v[st] ? x->v[st]->v[1] : NULL;
            IT.list_style = ls ? counter_name(val_str(ls)) : ATOM("decimal");
        } else {
            IT.kind = CT_IMAGE;
            IT.img  = imagev(c, x, a);
        }
    }
}

/**
 * Compute a counter-* list; `dflt` is the value of counters without a number.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param dflt (int)
 * @param n (int*)
 * @return (const CounterOp*)
 */
static const CounterOp* counters(Comp* c, const Val* v, int dflt, int* n) {
    *n = 0;
    if (v->t == VT_KW)
        return NULL;
    CounterOp* o = arena_array(&c->priv->a, CounterOp, v->n);
    for (u32 i = 0; i < v->n; i++) {
        const Val *name = v->v[i]->v[0], *num = v->v[i]->v[1];
        if (name->t == VT_FN) {
            o[i].rev = num ? 1 : 2;
            name     = name->v[0];
        }
        o[i].name = atom(val_str(name));
        o[i].v    = num ? intv(c, num) : dflt;
    }
    *n = (int)v->n;
    return o;
}

/**
 * Compute a grid track size to its min and max sizing functions.
 * @param c (Comp*)
 * @param t (GridTrack*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (void)
 */
static void track_size(Comp* c, GridTrack* t, const Val* v, Arena* a) {
    if (v->t == VT_FN && v->kw == KW_minmax) {
        t->min = lenv(c, v->v[0], a);
        t->max = lenv(c, v->v[2], a);
    } else if (v->t == VT_FN) {
        t->min = (Len){0};
        t->max = lenv(c, v, a);
    } else {
        t->max = lenv(c, v, a);
        t->min = t->max.kind == LEN_FR ? (Len){0} : t->max;
    }
}

typedef struct TB {
    Comp* c;
    Arena* a;
    GridTrack* t;
    int n, cap;
    VEC(Atom) names;
} TB;

enum { MAX_TRACKS = 10000 };

/**
 * Add line names to those waiting for the next grid track.
 * @param b (TB*)
 * @param lines (const Val*)
 * @return (void)
 */
static void tb_names(TB* b, const Val* lines) {
    if (lines)
        for (u32 i = 0; i < lines->n; i++)
            vec_push(&b->names, atom(val_str(lines->v[i])));
}

/**
 * Take the waiting line names as an array; NULL when there are none.
 * @param b (TB*)
 * @param n (int*)
 * @return (Atom*)
 */
static Atom* tb_take(TB* b, int* n) {
    *n = (int)b->names.n;
    if (!b->names.n)
        return NULL;
    Atom* r = arena_array(b->a, Atom, b->names.n);
    memcpy(r, b->names.p, b->names.n * sizeof(Atom));
    b->names.n = 0;
    return r;
}

/**
 * Append a grid track with the waiting line names; NULL at the limit MAX_TRACKS.
 * @param b (TB*)
 * @return (GridTrack*)
 */
static GridTrack* tb_track(TB* b) {
    if (b->n >= MAX_TRACKS)
        return NULL;
    if (b->n == b->cap) {
        int cap      = MAX(8, b->cap * 2);
        GridTrack* t = arena_array(b->a, GridTrack, cap);
        if (b->n)
            memcpy(t, b->t, sizeof *t * (size_t)b->n);
        b->t   = t;
        b->cap = cap;
    }
    GridTrack* t = &b->t[b->n++];
    t->names     = tb_take(b, &t->nnames);
    return t;
}

/**
 * Compute a grid-template-rows or -columns list; NULL for `none`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (const GridTemplate*)
 */
static const GridTemplate* grid_template(Comp* c, const Val* v, Arena* a) {
    if (v->t == VT_KW)
        return NULL;
    GridTemplate* g = arena_new(a, GridTemplate);
    TB b            = {.c = c, .a = a};
    g->subgrid      = val_kw(v->v[0], KW_subgrid);
    const Val* l    = g->subgrid ? v->v[1] : v->v[0];
    for (u32 i = 0; l && i < l->n; i++) {
        const Val *names = g->subgrid ? NULL : l->v[i]->v[0],
                  *t     = g->subgrid ? l->v[i] : l->v[i]->v[1];
        tb_names(&b, names);
        if (t->t != VT_FN || t->kw != KW_repeat) {
            if (g->subgrid)
                tb_names(&b, t);
            GridTrack* k = tb_track(&b);
            if (k) {
                if (g->subgrid)
                    k->is_subgrid = true;
                else
                    track_size(c, k, t, a);
            }
            continue;
        }
        bool autorep = t->v[0]->t == VT_KW;
        int times    = autorep ? 1 : MIN(intv(c, t->v[0]), MAX_TRACKS);
        if (autorep) {
            g->auto_at   = b.n;
            g->auto_lead = (int)b.names.n;
            g->auto_fit  = t->v[0]->kw == KW_auto_fit;
        }
        for (int r = 0; r < times && b.n < MAX_TRACKS; r++) {
            const Val* items = t->v[2];
            for (u32 k = 0; k < items->n; k++) {
                if (g->subgrid)
                    tb_names(&b, items->v[k]);
                else
                    tb_names(&b, items->v[k]->v[0]);
                GridTrack* x = tb_track(&b);
                if (x) {
                    if (g->subgrid)
                        x->is_subgrid = true;
                    else
                        track_size(c, x, items->v[k]->v[1], a);
                }
            }
            if (!g->subgrid)
                tb_names(&b, t->v[3]);
        }
        if (autorep) {
            g->auto_n     = b.n - g->auto_at;
            g->auto_trail = (int)b.names.n;
        }
    }
    if (!g->subgrid)
        tb_names(&b, v->v[1]);
    g->end_names = tb_take(&b, &g->nend);
    g->tracks    = b.t;
    g->n         = b.n;
    vec_free(&b.names);
    return g;
}

/**
 * Compute grid-template-areas from its row strings to named rectangles.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (void)
 */
static void compute_areas(Comp* c, const Val* v) {
    ComputedStyle* cs = c->cs;
    cs->areas         = NULL;
    cs->nareas = cs->area_rows = cs->area_cols = 0;
    if (v->t == VT_KW)
        return;
    VEC(GridArea) out = {0};
    for (u32 r = 0; r < v->n; r++) {
        Str s   = val_str(v->v[r]);
        int col = 0;
        for (size_t i = 0; i < s.n;) {
            if (ch_ws((u8)s.p[i])) {
                i++;
                continue;
            }
            size_t j = i;
            if (s.p[i] == '.')
                while (j < s.n && s.p[j] == '.')
                    j++;
            else
                while (j < s.n && !ch_ws((u8)s.p[j]) && s.p[j] != '.')
                    j++;
            if (s.p[i] != '.') {
                Atom name = atom(str_sub(s, i, j));
                size_t k  = 0;
                while (k < out.n && out.p[k].name != name)
                    k++;
                if (k == out.n)
                    vec_push(&out, (GridArea){name, (int)r, col, (int)r + 1, col + 1});
                else {
                    out.p[k].r1 = (int)r + 1;
                    out.p[k].c1 = MAX(out.p[k].c1, col + 1);
                }
            }
            col++;
            i = j;
        }
        cs->area_cols = MAX(cs->area_cols, col);
    }
    cs->area_rows = (int)v->n;
    cs->nareas    = (int)out.n;
    GridArea* a   = arena_array(&c->priv->a, GridArea, out.n + 1);
    if (out.n)
        memcpy(a, out.p, out.n * sizeof *a);
    cs->areas = a;
    vec_free(&out);
}

/**
 * Compute a <grid-line>: auto, a named or numbered line, or a span.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (GridLine)
 */
static GridLine grid_line(Comp* c, const Val* v) {
    GridLine g = {0};
    if (v->t == VT_KW)
        return g;
    if (v->t == VT_IDENT) {
        g.kind = 1;
        g.name = atom(val_str(v));
        return g;
    }
    bool span    = val_kw(v->v[0], KW_span);
    const Val *n = v->v[0], *nm = v->v[1];
    if (span) {
        const Val* r = v->v[1];
        if (r->t == VT_SEQ) {
            n  = r->v[0];
            nm = r->v[1];
        } else {
            n  = NULL;
            nm = r;
        }
    }
    g.kind = span ? 2 : 1;
    g.n    = n ? CLAMP(intv(c, n), -MAX_TRACKS, MAX_TRACKS) : 1;
    if (nm)
        g.name = atom(val_str(nm));
    return g;
}

/**
 * Copy interpolated transforms, with their calculations, into arena `a`.
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (const Transform*)
 */
static const Transform* native(const Val* v, Arena* a) {
    Transform* t = arena_array(a, Transform, v->n);
    if (v->n)
        memcpy(t, v->p, sizeof *t * v->n);
    for (u32 i = 0; i < v->n; i++) {
        if (t[i].lx.calc)
            t[i].lx.calc = calc_copy(t[i].lx.calc, a);
        if (t[i].ly.calc)
            t[i].ly.calc = calc_copy(t[i].ly.calc, a);
    }
    return v->n ? t : NULL;
}

/**
 * Compute a transform list; NULL and 0 for `none`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param n (int*)
 * @param a (Arena*)
 * @return (const Transform*)
 */
static const Transform* transforms(Comp* c, const Val* v, int* n, Arena* a) {
    *n = 0;
    if (v->t == VT_NATIVE) {
        *n = (int)v->n;
        return native(v, a);
    }
    if (v->t == VT_KW)
        return NULL;
    Transform* t = arena_array(a, Transform, v->n);
    for (u32 i = 0; i < v->n; i++) {
        const Val *f = v->v[i], *x = f->v[0];
        Transform* o = &t[i];
#define ARG(k) (f->n > (k) ? f->v[k] : NULL)
        const Val* y   = ARG(1) && f->v[1]->t == VT_SEQ ? f->v[1]->v[1] : NULL;
        const Len zero = {.kind = LEN_PX};
        o->lx = o->ly = zero;
        switch (f->kw) {
        case KW_translate:
            o->kind = TF_TRANSLATE;
            o->lx   = lenv(c, x, a);
            if (y)
                o->ly = lenv(c, y, a);
            break;
        case KW_translatex:
            o->kind = TF_TRANSLATE;
            o->lx   = lenv(c, x, a);
            break;
        case KW_translatey:
            o->kind = TF_TRANSLATE;
            o->ly   = lenv(c, x, a);
            break;
        case KW_translatez:
            o->kind = TF_TRANSLATE;
            o->v[0] = pxv(c, x);
            break;
        case KW_translate3d:
            o->kind = TF_TRANSLATE;
            o->lx   = lenv(c, x, a);
            o->ly   = lenv(c, f->v[2], a);
            o->v[0] = pxv(c, f->v[4]);
            break;
        case KW_scale:
            o->kind = TF_SCALE;
            o->v[0] = num1(c, x);
            o->v[1] = y ? num1(c, y) : o->v[0];
            o->v[2] = 1;
            break;
        case KW_scalex:
            o->kind = TF_SCALE;
            o->v[0] = num1(c, x);
            o->v[1] = o->v[2] = 1;
            break;
        case KW_scaley:
            o->kind = TF_SCALE;
            o->v[1] = num1(c, x);
            o->v[0] = o->v[2] = 1;
            break;
        case KW_scalez:
            o->kind = TF_SCALE;
            o->v[2] = num1(c, x);
            o->v[0] = o->v[1] = 1;
            break;
        case KW_scale3d:
            o->kind = TF_SCALE;
            for (u32 k = 0; k < 3; k++)
                o->v[k] = num1(c, f->v[k * 2]);
            break;
        case KW_rotate:
        case KW_rotatez:
            o->kind = TF_ROTATE;
            o->v[0] = num1(c, x);
            break;
        case KW_rotatex:
        case KW_rotatey:
            o->kind                   = TF_ROTATE3D;
            o->v[f->kw == KW_rotatey] = 1;
            o->v[3]                   = num1(c, x);
            break;
        case KW_rotate3d:
            o->kind = TF_ROTATE3D;
            for (u32 k = 0; k < 4; k++)
                o->v[k] = num1(c, f->v[k * 2]);
            break;
        case KW_skew:
            o->kind = TF_SKEW;
            o->v[0] = num1(c, x);
            if (y)
                o->v[1] = num1(c, y);
            break;
        case KW_skewx:
            o->kind = TF_SKEW;
            o->v[0] = num1(c, x);
            break;
        case KW_skewy:
            o->kind = TF_SKEW;
            o->v[1] = num1(c, x);
            break;
        case KW_matrix:
            o->kind = TF_MATRIX;
            for (u32 k = 0; k < 6; k++)
                o->v[k] = num1(c, x->v[k]) * (k >= 4 && c->env.zoom > 0 ? (f32)c->env.zoom : 1);
            break;
        case KW_matrix3d:
            o->kind = TF_MATRIX3D;
            for (u32 k = 0; k < 16; k++)
                o->v[k] = num1(c, x->v[k]) *
                          (k >= 12 && k < 15 && c->env.zoom > 0 ? (f32)c->env.zoom : 1);
            break;
        default:
            o->kind = TF_PERSPECTIVE;
            o->v[0] = x->t == VT_KW ? 0 : MAX(pxv(c, x), 1);
            break;
        }
    }
    *n = (int)v->n;
    return t;
}

/**
 * Compute a filter list, the colour functions as 4x5 matrices; NULL and 0 for `none`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param n (int*)
 * @param a (Arena*)
 * @return (const Filter*)
 */
static const Filter* filters(Comp* c, const Val* v, int* n, Arena* a) {
    *n = 0;
    if (v->t == VT_KW)
        return NULL;
    Filter* o = arena_array(a, Filter, v->n);
    for (u32 i = 0; i < v->n; i++) {
        const Val* f = v->v[i];
        Filter* t    = &o[i];
        if (f->t == VT_URL) {
            t->kind = FILTER_URL;
            t->url  = arena_str(a, f->url->abs);
            continue;
        }
        f32 x = f->n ? num1(c, f->v[0]) : f->kw == KW_blur || f->kw == KW_hue_rotate ? 0 : 1;
        if (f->kw == KW_blur) {
            t->kind = FILTER_BLUR;
            t->v[0] = t->v[1] = MAX(x, 0);
            continue;
        }
        if (f->kw == KW_drop_shadow) {
            t->kind      = FILTER_DROP_SHADOW;
            const Val* l = f->v[1];
            t->v[0]      = pxv(c, l->v[0]->v[0]);
            t->v[1]      = pxv(c, l->v[0]->v[1]);
            t->v[2]      = l->v[1] ? pxv(c, l->v[1]) : 0;
            t->color     = f->v[0] ? colv(c, f->v[0]) : c->cs->color;
            t->v[3]      = uses_current(f->v[0]);
            continue;
        }
        t->kind = FILTER_MATRIX;
        f32* m  = t->v;
        m[18]   = 1;
        x       = f->kw == KW_hue_rotate ? x : MAX(x, 0);
        switch (f->kw) {
        case KW_brightness:
            m[0] = m[6] = m[12] = x;
            break;
        case KW_contrast:
            m[0] = m[6] = m[12] = x;
            m[4] = m[9] = m[14] = 0.5f - 0.5f * x;
            break;
        case KW_invert:
            x    = MIN(x, 1);
            m[0] = m[6] = m[12] = 1 - 2 * x;
            m[4] = m[9] = m[14] = x;
            break;
        case KW_opacity:
            m[0] = m[6] = m[12] = 1;
            m[18]               = MIN(x, 1);
            break;
        case KW_grayscale:
        case KW_saturate: {
            f32 s                 = f->kw == KW_saturate ? x : 1 - MIN(x, 1);
            static const f32 L[3] = {0.2126f, 0.7152f, 0.0722f};
            for (int r = 0; r < 3; r++)
                for (int k = 0; k < 3; k++)
                    m[r * 5 + k] = L[k] * (1 - s) + (r == k ? s : 0);
            break;
        }
        case KW_sepia: {
            f32 s                 = 1 - MIN(x, 1);
            static const f32 S[9] = {0.393f, 0.769f, 0.189f, 0.349f, 0.686f,
                                     0.168f, 0.272f, 0.534f, 0.131f};
            for (int r = 0; r < 3; r++)
                for (int k = 0; k < 3; k++)
                    m[r * 5 + k] = S[r * 3 + k] * (1 - s) + (r == k ? s : 0);
            break;
        }
        default: {
            f32 co = cosf(x * (f32)M_PI / 180), si = sinf(x * (f32)M_PI / 180);
            static const f32 A[9] = {.213f, .715f, .072f, .213f, .715f, .072f, .213f, .715f, .072f},
                             C[9] = {.787f,  -.715f, -.072f, -.213f, .285f,
                                     -.072f, -.213f, -.715f, .928f},
                             D[9] = {-.213f, -.715f, .928f, .143f, .140f,
                                     -.283f, -.787f, .715f, .072f};
            for (int r = 0; r < 3; r++)
                for (int k = 0; k < 3; k++)
                    m[r * 5 + k] = A[r * 3 + k] + co * C[r * 3 + k] + si * D[r * 3 + k];
        }
        }
    }
    *n = (int)v->n;
    return o;
}

/**
 * Store the computed text of a filter list, which matrices cannot give back.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @return (void)
 */
static void filter_text(Comp* c, int prop, const Val* v) {
    Buf b = {0};
    for (u32 i = 0; i < v->n; i++) {
        const Val* f = v->v[i];
        if (i)
            buf_putc(&b, ' ');
        if (f->t == VT_URL) {
            val_put(&b, f);
            continue;
        }
        buf_puts(&b, fn_name(f->kw));
        buf_putc(&b, '(');
        if (f->kw == KW_drop_shadow) {
            const Val* l = f->v[1];
            color_put_abs(&b, f->v[0] ? colabs(c, f->v[0]) : c->cx.current);
            const Val* x[3] = {l->v[0]->v[0], l->v[0]->v[1], l->v[1]};
            for (int k = 0; k < 3; k++) {
                buf_putc(&b, ' ');
                css_put_num(&b, x[k] ? pxv(c, x[k]) : 0);
                buf_puts(&b, S("px"));
            }
        } else {
            bool cap = f->kw == KW_grayscale || f->kw == KW_sepia || f->kw == KW_invert ||
                       f->kw == KW_opacity;
            f64 x    = f->n ? num1(c, f->v[0]) : f->kw == KW_blur || f->kw == KW_hue_rotate ? 0 : 1;
            if (f->kw != KW_hue_rotate)
                x = MAX(x, 0);
            css_put_num(&b, cap ? MIN(x, 1) : x);
            if (f->kw == KW_blur)
                buf_puts(&b, S("px"));
            if (f->kw == KW_hue_rotate)
                buf_puts(&b, S("deg"));
        }
        buf_putc(&b, ')');
    }
    put_text(c, prop, buf_str(&b));
    buf_free(&b);
}

/**
 * Return the value for side `i` of a one to four value list.
 * @param l (const Val*)
 * @param i (u32)
 * @return (const Val*)
 */
static const Val* side4(const Val* l, u32 i) {
    return l->v[i < l->n ? i : i == 3 && l->n > 1 ? 1 : 0];
}

/**
 * Compute the `round` radii of a basic shape, each corner horizontal then vertical.
 * @param c (Comp*)
 * @param r (const Val*)
 * @param p (ClipPath*)
 * @param a (Arena*)
 * @return (void)
 */
static void clip_radii(Comp* c, const Val* r, ClipPath* p, Arena* a) {
    const Val *h = r->v[0], *w = r->v[1] ? r->v[1]->v[1] : h;
    for (u32 i = 0; i < 4; i++) {
        p->radii[i * 2]     = lenv(c, side4(h, i), a);
        p->radii[i * 2 + 1] = lenv(c, side4(w, i), a);
    }
}

static void shape_text(Comp* c, int prop, const Val* v);

/**
 * Compute where an hline or vline command of shape() ends.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (Len)
 */
static Len along(Comp* c, const Val* v, Arena* a) {
    if (v->t != VT_KW)
        return lenv(c, v, a);
    return (Len){.kind = LEN_PCT,
                 .pct  = v->kw == KW_center ? 50
                         : v->kw == KW_right || v->kw == KW_bottom || v->kw == KW_x_end ||
                                 v->kw == KW_y_end
                             ? 100
                             : 0};
}

/**
 * Compute one command of shape(); its calculations go to arena `a`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (ShapeCmd)
 */
static ShapeCmd shape_cmd(Comp* c, const Val* v, Arena* a) {
    static const u16 ops[] = {KW_move,  KW_line,   KW_hline, KW_vline,
                              KW_curve, KW_smooth, KW_arc,   KW_close};
    ShapeCmd k             = {0};
    if (v->t == VT_KW) {
        k.op = SHAPE_CLOSE;
        return k;
    }
    const Val *end = v->v[1], *ctl[2] = {NULL, NULL};
    k.op = kw_pos(v->v[0], ops, 8);
    k.by = val_kw(end->v[0], KW_by);
    if (k.op == SHAPE_HLINE || k.op == SHAPE_VLINE) {
        k.v[k.op == SHAPE_VLINE] = along(c, end->v[1], a);
        return k;
    }
    if (k.by)
        for (int i = 0; i < 2; i++)
            k.v[i] = lenv(c, end->v[1]->v[i], a);
    else
        position(c, end->v[1], &k.v[0], &k.v[1], a);
    if (k.op == SHAPE_CURVE) {
        ctl[0] = v->v[3];
        ctl[1] = v->v[4] ? v->v[4]->v[1] : NULL;
    }
    if (k.op == SHAPE_SMOOTH && v->v[2])
        ctl[0] = v->v[2]->v[1];
    for (int i = 0; i < 2 && ctl[i]; i++) {
        const Val* t = ctl[i];
        if (t->n == 3) {
            for (int j = 0; j < 2; j++)
                k.v[2 + i * 2 + j] = lenv(c, t->v[0]->v[j], a);
            k.from[i] = val_kw(t->v[2], KW_end) ? 1 : val_kw(t->v[2], KW_origin) ? 2 : 0;
        } else {
            position(c, t, &k.v[2 + i * 2], &k.v[3 + i * 2], a);
            k.from[i] = k.by ? 0 : 2;
        }
        k.nctl++;
    }
    if (k.op == SHAPE_ARC) {
        const Val *r = v->v[3], *o = v->v[4];
        k.one_radius = r->n < 2;
        for (u32 i = 0; i < 2; i++)
            k.r[i] = lenv(c, r->v[MIN(i, r->n - 1)], a);
        if (o) {
            k.cw    = o->v[0] && val_kw(o->v[0], KW_cw);
            k.large = o->v[1] && val_kw(o->v[1], KW_large);
            if (o->v[2])
                k.angle = num1(c, o->v[2]->v[1]);
        }
    }
    return k;
}

/**
 * Set the edges of rect() or xywh() as insets, which measure right and bottom from the far side.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param p (ClipPath*)
 * @param a (Arena*)
 * @return (void)
 */
static void clip_edges(Comp* c, const Val* v, ClipPath* p, Arena* a) {
    const Val* l = v->v[0];
    for (u32 i = 0; i < 4; i++) {
        if (v->kw == KW_xywh) {
            const Val *const *at = l->v[0]->v, *const *size = l->v[1]->v;
            p->v[i] =
                i == 0 || i == 3
                    ? lenv(c, at[i == 0], a)
                    : len_from_far(len_sum(lenv(c, at[i == 2], a), lenv(c, size[i == 2], a), a), a);
            continue;
        }
        const Val* x = l->v[i];
        if (x->t == VT_KW)
            p->v[i] = (Len){.kind = LEN_PCT};
        else
            p->v[i] = i == 1 || i == 2 ? len_from_far(lenv(c, x, a), a) : lenv(c, x, a);
    }
}

/**
 * Set centre v[0..1] and radii v[2..3] of circle() or ellipse(), a keyword radius in radius_kw.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param p (ClipPath*)
 * @param a (Arena*)
 * @return (void)
 */
static void clip_ellipse(Comp* c, const Val* v, ClipPath* p, Arena* a) {
    p->v[0] = p->v[1] = (Len){.kind = LEN_PCT, .pct = 50};
    p->radius_kw[0] = p->radius_kw[1] = 1;
    const Val *r = v->v[0], *at = v->n > 1 ? v->v[1] : NULL;
    for (u32 i = 0; r && i < 2; i++) {
        const Val* x    = r->t == VT_LIST ? r->v[MIN(i, r->n - 1)] : r;
        p->radius_kw[i] = val_kw(x, KW_closest_side)      ? 1
                          : val_kw(x, KW_farthest_side)   ? 2
                          : val_kw(x, KW_closest_corner)  ? 3
                          : val_kw(x, KW_farthest_corner) ? 4
                                                          : 0;
        if (!p->radius_kw[i])
            p->v[2 + i] = lenv(c, x, a);
    }
    if (at)
        position(c, at->v[1], &p->v[0], &p->v[1], a);
}

/**
 * Compute clip-path or another basic shape, with its reference box.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (ClipPath)
 */
static ClipPath clip_path(Comp* c, const Val* v, Arena* a) {
    ClipPath p = {0};
    if (v->t == VT_SEQ) {
        static const u16 boxes[] = {KW_border_box, KW_padding_box,    KW_content_box,
                                    KW_margin_box, KW_fill_box,       KW_stroke_box,
                                    KW_view_box,   KW_half_border_box};
        if (v->v[0])
            p = clip_path(c, v->v[0], a);
        else {
            p.kind = CLIP_INSET;
            for (int i = 0; i < 4; i++)
                p.v[i] = p.radii[i] = p.radii[i + 4] = (Len){.kind = LEN_PX};
        }
        if (v->v[1])
            p.box = kw_pos(v->v[1], boxes, 8);
        p.only_box = !v->v[0];
        return p;
    }
    if (v->t == VT_KW)
        return p;
    if (v->t == VT_URL) {
        p.kind = CLIP_URL;
        p.str  = arena_str(a, v->url->abs);
        return p;
    }
    switch (v->kw) {
    case KW_inset:
    case KW_rect:
    case KW_xywh:
        p.kind = CLIP_INSET;
        if (v->kw == KW_inset)
            for (u32 i = 0; i < 4; i++)
                p.v[i] = lenv(c, side4(v->v[0], i), a);
        else
            clip_edges(c, v, &p, a);
        for (u32 i = 0; i < 8; i++)
            p.radii[i] = (Len){.kind = LEN_PX};
        if (v->n > 1 && v->v[1])
            clip_radii(c, v->v[1]->v[1], &p, a);
        break;
    case KW_circle:
    case KW_ellipse:
        p.kind = v->kw == KW_circle ? CLIP_CIRCLE : CLIP_ELLIPSE;
        clip_ellipse(c, v, &p, a);
        break;
    case KW_polygon: {
        const Val* l = v->v[1];
        p.kind       = CLIP_POLYGON;
        p.evenodd    = v->v[0] && val_kw(v->v[0]->v[0], KW_evenodd);
        p.npts       = (int)l->n;
        p.pts        = arena_array(a, Len, l->n * 2);
        for (u32 i = 0; i < l->n; i++) {
            p.pts[i * 2]     = lenv(c, l->v[i]->v[0], a);
            p.pts[i * 2 + 1] = lenv(c, l->v[i]->v[1], a);
        }
        break;
    }
    case KW_shape: {
        const Val* l = v->v[4];
        ShapeCmd* k  = arena_array(a, ShapeCmd, l->n);
        p.kind       = CLIP_SHAPE;
        p.evenodd    = v->v[0] && val_kw(v->v[0], KW_evenodd);
        position(c, v->v[2], &p.v[0], &p.v[1], a);
        for (u32 i = 0; i < l->n; i++)
            k[i] = shape_cmd(c, l->v[i], a);
        p.cmds  = k;
        p.ncmds = (int)l->n;
        break;
    }
    default:
        p.kind    = CLIP_PATH;
        p.evenodd = v->v[0] && val_kw(v->v[0]->v[0], KW_evenodd);
        p.str     = arena_str(a, val_str(v->v[1]));
        p.zoom    = c->cs->zoom;
    }
    return p;
}

/**
 * Compute a box-shadow or text-shadow list; NULL and 0 for `none`.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param n (int*)
 * @param box (bool)
 * @param a (Arena*)
 * @return (const Shadow*)
 */
static const Shadow* shadows(Comp* c, const Val* v, int* n, bool box, Arena* a) {
    *n = 0;
    if (v->t == VT_KW)
        return NULL;
    Shadow* s = arena_array(a, Shadow, v->n);
    for (u32 i = 0; i < v->n; i++) {
        const Val *x = v->v[i], *l = x->v[1], *b = box ? (l->v[1] ? l->v[1]->v[0] : NULL) : l->v[1],
                  *sp = box && l->v[1] ? l->v[1]->v[1] : NULL;
        s[i].x        = pxv(c, l->v[0]->v[0]);
        s[i].y        = pxv(c, l->v[0]->v[1]);
        s[i].blur     = b ? MAX(pxv(c, b), 0) : 0;
        s[i].spread   = sp ? pxv(c, sp) : 0;
        s[i].inset    = box && x->v[2];
        s[i].c        = x->v[0] ? colv(c, x->v[0]) : c->cs->color;
        s[i].current  = uses_current(x->v[0]) && !memcmp(&s[i].c, &c->cs->color, sizeof(Color));
    }
    *n = (int)v->n;
    return s;
}

/**
 * Map a display value to DISP_*.
 * @param v (const Val*)
 * @return (u8)
 */
static u8 displayv(const Val* v) {
    static const struct {
        u16 kw;
        u8 d;
    } t[] = {{KW_none, DISP_NONE},
             {KW_contents, DISP_CONTENTS},
             {KW_block, DISP_BLOCK},
             {KW_flow_root, DISP_FLOW_ROOT},
             {KW_inline, DISP_INLINE},
             {KW_inline_block, DISP_INLINE_BLOCK},
             {KW_list_item, DISP_LIST_ITEM},
             {KW_flex, DISP_FLEX},
             {KW_inline_flex, DISP_INLINE_FLEX},
             {KW_grid, DISP_GRID},
             {KW_inline_grid, DISP_INLINE_GRID},
             {KW_grid_lanes, DISP_GRID},
             {KW_inline_grid_lanes, DISP_INLINE_GRID},
             {KW_table, DISP_TABLE},
             {KW_inline_table, DISP_INLINE_TABLE},
             {KW_table_row_group, DISP_TABLE_ROW_GROUP},
             {KW_table_header_group, DISP_TABLE_HEADER_GROUP},
             {KW_table_footer_group, DISP_TABLE_FOOTER_GROUP},
             {KW_table_row, DISP_TABLE_ROW},
             {KW_table_cell, DISP_TABLE_CELL},
             {KW_table_column, DISP_TABLE_COLUMN},
             {KW_table_column_group, DISP_TABLE_COLUMN_GROUP},
             {KW_table_caption, DISP_TABLE_CAPTION},
             {KW_ruby, DISP_RUBY},
             {KW_ruby_text, DISP_RUBY_TEXT},
             {KW__webkit_box, DISP_FLEX},
             {KW__webkit_inline_box, DISP_INLINE_FLEX}};

    if (v->t == VT_SEQ)
        return v->n == 2 ? DISP_RUBY : DISP_LIST_ITEM;
    for (size_t i = 0; i < ARRAY_LEN(t); i++)
        if (t[i].kw == v->kw)
            return t[i].d;
    return DISP_INLINE;
}

/**
 * Return the block-level equivalent of a display type (css-display-3).
 * @param d (u8)
 * @return (u8)
 */
static u8 blockified(u8 d) {
    switch (d) {
    case DISP_INLINE:
    case DISP_INLINE_BLOCK:
    case DISP_TABLE_ROW_GROUP:
    case DISP_TABLE_HEADER_GROUP:
    case DISP_TABLE_FOOTER_GROUP:
    case DISP_TABLE_ROW:
    case DISP_TABLE_CELL:
    case DISP_TABLE_COLUMN:
    case DISP_TABLE_COLUMN_GROUP:
    case DISP_TABLE_CAPTION:
    case DISP_RUBY:
    case DISP_RUBY_TEXT:
        return DISP_BLOCK;
    case DISP_INLINE_FLEX:
        return DISP_FLEX;
    case DISP_INLINE_GRID:
        return DISP_GRID;
    case DISP_INLINE_TABLE:
        return DISP_TABLE;
    default:
        return d;
    }
}

/**
 * css-ruby 2.2: what is inside ruby is inline-level.
 * @param d (u8)
 * @return (u8)
 */
static u8 inlinified(u8 d) {
    switch (d) {
    case DISP_BLOCK:
    case DISP_FLOW_ROOT:
    case DISP_LIST_ITEM:
        return DISP_INLINE_BLOCK;
    case DISP_FLEX:
        return DISP_INLINE_FLEX;
    case DISP_GRID:
        return DISP_INLINE_GRID;
    case DISP_TABLE:
        return DISP_INLINE_TABLE;
    default:
        return d;
    }
}

/**
 * Compute an alignment value: position, baseline or distribution with safe or unsafe.
 * @param v (const Val*)
 * @return (Align)
 */
static Align alignv(const Val* v) {
    static const struct {
        u16 kw;
        u8 a;
    } t[] = {{KW_auto, AL_AUTO},
             {KW_normal, AL_NORMAL},
             {KW_stretch, AL_STRETCH},
             {KW_start, AL_START},
             {KW_end, AL_END},
             {KW_center, AL_CENTER},
             {KW_flex_start, AL_FLEX_START},
             {KW_flex_end, AL_FLEX_END},
             {KW_flow_start, AL_FLEX_START},
             {KW_flow_end, AL_FLEX_END},
             {KW_self_start, AL_SELF_START},
             {KW_self_end, AL_SELF_END},
             {KW_left, AL_LEFT},
             {KW_right, AL_RIGHT},
             {KW_baseline, AL_BASELINE},
             {KW_space_between, AL_BETWEEN},
             {KW_space_around, AL_AROUND},
             {KW_space_evenly, AL_EVENLY},
             {KW_anchor_center, AL_ANCHOR_CENTER}};

    Align r = {0};
    if (v->t == VT_SEQ) {
        const Val* a = v->v[0];
        if (val_kw(a, KW_last)) {
            r.kind = AL_LAST_BASELINE;
            return r;
        }
        r.safe   = val_kw(a, KW_safe);
        r.unsafe = val_kw(a, KW_unsafe);
        v        = v->v[1];
    }
    for (size_t i = 0; v && i < ARRAY_LEN(t); i++)
        if (t[i].kw == v->kw)
            r.kind = t[i].a;
    return r;
}

/**
 * Return one bit for each keyword of `k` that occurs anywhere in a value.
 * @param v (const Val*)
 * @param k (const u16*)
 * @param n (int)
 * @return (u32)
 */
static u32 seq_bits(const Val* v, const u16* k, int n) {
    u32 r = 0;
    if (v->t == VT_KW) {
        for (int i = 0; i < n; i++)
            if (k[i] == v->kw)
                r |= 1u << i;
    } else
        for (u32 i = 0; i < v->n; i++)
            if (v->v[i])
                r |= seq_bits(v->v[i], k, n);
    return r;
}

/**
 * Compute an opacity, clamped to 0..1.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (f32)
 */
static f32 alpha01(Comp* c, const Val* v) { return CLAMP(num1(c, v), 0, 1); }

/**
 * Compute the horizontal and vertical radius of a border corner.
 * @param c (Comp*)
 * @param v (const Val*)
 * @param r (Len*)
 * @param a (Arena*)
 * @return (void)
 */
static void corner(Comp* c, const Val* v, Len* r, Arena* a) {
    r[0] = lenv(c, v->v[0], a);
    r[1] = v->n > 1 ? lenv(c, v->v[1], a) : r[0];
}

/**
 * Compute an SVG paint to its kind, colour and URL; the colour is a fallback with a URL.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @param kind (u8*)
 * @param col (Color*)
 * @param url (Str*)
 * @return (void)
 */
static void paint_of(Comp* c, int prop, const Val* v, u8* kind, Color* col, Str* url) {
    *url = (Str){0};
    if (v->t == VT_KW) {
        *kind = v->kw == KW_context_fill ? 3 : v->kw == KW_context_stroke ? 4 : 0;
        return;
    }
    if (v->t == VT_COLOR) {
        *kind = 1;
        *col  = colp(c, prop, v);
        return;
    }
    const Val* f = v->v[1];
    *kind        = 2;
    *url         = arena_str(arena_for(c, prop), v->v[0]->url->abs);
    *col         = f && f->t == VT_COLOR ? colv(c, f) : (Color){0};
}

/**
 * Text for the values the fields cannot tell apart; cancels an inherited one otherwise.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @param keep (bool)
 * @return (void)
 */
static void text_when(Comp* c, int prop, const Val* v, bool keep) {
    if (keep)
        keep_text(c, prop, v);
    else if (style_text_of(c->cs, prop))
        put_text(c, prop, (Str){"", 0});
}

/**
 * Report whether a calculation contains a percentage.
 * @param n (const CalcNode*)
 * @return (bool)
 */
static bool calc_has_pct(const CalcNode* n) {
    if (n->op == CO_LEAF)
        return n->unit == U_PCT;
    for (int i = 0; i < n->n; i++)
        if (calc_has_pct(n->k[i]))
            return true;
    return false;
}

/**
 * Report whether a value is a percentage or a calculation with one.
 * @param v (const Val*)
 * @return (bool)
 */
static bool has_pct(const Val* v) {
    return v->t == VT_PCT || (v->t == VT_CALC && calc_has_pct(v->calc));
}

/**
 * Compute container-type or container-name.
 * @param cs (ComputedStyle*)
 * @param prop (int)
 * @param v (const Val*)
 * @param a (Arena*)
 * @return (void)
 */
static void container_values(ComputedStyle* cs, int prop, const Val* v, Arena* a) {
    if (prop == PROP_container_type) {
        const u32 bits = seq_bits(v, (const u16[]){KW_size, KW_inline_size, KW_scroll_state}, 3);
        cs->container_type    = bits & 3;
        cs->container_scrolls = bits & 4;
        return;
    }
    cs->container_names  = NULL;
    cs->ncontainer_names = 0;
    if (v->t == VT_KW)
        return;
    Atom* n = arena_array(a, Atom, v->n);
    for (u32 i = 0; i < v->n; i++)
        n[i] = atom(val_str(v->v[i]));
    cs->container_names  = n;
    cs->ncontainer_names = (int)v->n;
}

/**
 * Compute a property whose fields need code of their own (PK_CUSTOM).
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @return (void)
 */
static void apply_custom(Comp* c, int prop, const Val* v) {
    ComputedStyle* cs = c->cs;
    Arena* a          = (css_props[prop].flags & PI_POINTER) ? arena_for(c, prop) : &c->priv->a;
    switch (prop) {
    case PROP_font_variant_ligatures: {
        static const u16 k[] = {KW_common_ligatures,
                                KW_no_common_ligatures,
                                KW_discretionary_ligatures,
                                KW_no_discretionary_ligatures,
                                KW_historical_ligatures,
                                KW_no_historical_ligatures,
                                KW_contextual,
                                KW_no_contextual};
        cs->fv_ligatures     = val_kw(v, KW_none) ? 0xAA : (u8)seq_bits(v, k, 8);
        break;
    }
    case PROP_font_variant_numeric: {
        static const u16 k[] = {KW_lining_nums,  KW_oldstyle_nums,      KW_proportional_nums,
                                KW_tabular_nums, KW_diagonal_fractions, KW_stacked_fractions,
                                KW_ordinal,      KW_slashed_zero};
        cs->fv_numeric       = (u16)seq_bits(v, k, 8);
        break;
    }
    case PROP_font_variant_east_asian: {
        static const u16 k[] = {KW_jis78,      KW_jis83,       KW_jis90,      KW_jis04,
                                KW_simplified, KW_traditional, KW_full_width, KW_proportional_width,
                                KW_ruby};
        cs->fv_east_asian    = (u16)seq_bits(v, k, 9);
        break;
    }
    case PROP_font_synthesis_weight:
    case PROP_font_synthesis_style:
    case PROP_font_synthesis_small_caps: {
        u8 bit             = (u8)(1 << (prop == PROP_font_synthesis_weight  ? 0
                                        : prop == PROP_font_synthesis_style ? 1
                                                                            : 2));
        cs->font_synthesis = (u8)((cs->font_synthesis & ~bit) | (v->kw == KW_none ? bit : 0));
        text_when(c, prop, v, v->kw == KW_oblique_only);
        break;
    }
    case PROP_letter_spacing:
        cs->letter_spacing = (f32)fix(numv(c, v, cs->font_size));
        text_when(c, prop, v, has_pct(v));
        break;
    case PROP_word_spacing:
        cs->word_spacing = (f32)fix(numv(c, v, cs->font_size));
        text_when(c, prop, v, has_pct(v));
        break;
    case PROP_text_indent:
        cs->text_indent = lenv(c, v->v[0], v->v[0]->t == VT_CALC ? arena_for(c, prop) : NULL);
        text_when(c, prop, v, v->v[1] || v->v[2]);
        break;
    case PROP_text_overflow:
        cs->text_overflow = !val_kw(v, KW_clip);
        text_when(c, prop, v, v->t == VT_STR);
        break;
    case PROP_text_transform: {
        static const u16 k[] = {KW_none, KW_uppercase, KW_lowercase, KW_capitalize};
        cs->text_transform   = v->t == VT_KW ? 0
                                             : (u8)((v->v[0] ? kw_pos(v->v[0], k, 4) : 0) |
                                                    (v->v[1] ? 4 : 0) | (v->v[2] ? 8 : 0));
        break;
    }
    case PROP_tab_size:
        cs->tab_size_px = v->t != VT_NUM && !(v->t == VT_CALC && v->unit == CAT_NUM);
        cs->tab_size    = cs->tab_size_px ? pxv(c, v) : num1(c, v);
        break;
    case PROP_text_shadow:
        cs->text_shadow = shadows(c, v, &cs->ntext_shadow, false, a);
        break;
    case PROP_text_underline_offset:
        cs->underline_off_auto = v->t == VT_KW;
        cs->underline_off      = v->t == VT_KW ? 0 : (f32)fix(numv(c, v, cs->font_size));
        break;
    case PROP_text_fill_color:
        cs->text_fill_current = v->col->kind == CK_CURRENT;
        if (!cs->text_fill_current)
            cs->text_fill = colp(c, prop, v);
        break;
    case PROP_list_style_type:
        cs->list_str  = v->t == VT_STR ? arena_str(a, val_str(v)) : (Str){0};
        cs->list_type = v->t == VT_IDENT ? counter_name(val_str(v)) : ATOM("none");
        break;
    case PROP_list_style_image:
        cs->list_image = imagev(c, v, a);
        if (has_gradient(v))
            keep_text(c, prop, abs_image(c, v));
        break;
    case PROP_quotes: {
        cs->quotes_auto = val_kw(v, KW_auto);
        cs->quotes      = NULL;
        cs->nquotes     = 0;
        if (v->t == VT_KW)
            break;
        Str* q = arena_array(a, Str, v->n * 2);
        for (u32 i = 0; i < v->n; i++) {
            q[i * 2]     = arena_str(a, val_str(v->v[i]->v[0]));
            q[i * 2 + 1] = arena_str(a, val_str(v->v[i]->v[1]));
        }
        cs->quotes  = q;
        cs->nquotes = (int)v->n * 2;
        break;
    }
    case PROP_border_spacing:
        cs->border_spacing_x = pxv(c, v->v[0]);
        cs->border_spacing_y = v->n > 1 ? pxv(c, v->v[1]) : cs->border_spacing_x;
        break;
    case PROP_cursor: {
        const Val* k = v->v[v->n - 1];
        static const G* g;
        if (!g)
            g = grammar_compile(S(
                "auto|default|none|context-menu|help|pointer|progress|wait|cell|crosshair|text|"
                "vertical-text|alias|copy|move|no-drop|not-allowed|grab|grabbing|e-resize|n-resize|"
                "ne-resize|nw-resize|s-resize|se-resize|sw-resize|w-resize|ew-resize|ns-resize|"
                "nesw-resize|nwse-resize|col-resize|row-resize|all-scroll|zoom-in|zoom-out"));
        cs->cursor = (u8)MAX(grammar_kw_index(g, k->kw), 0);
        if (v->v[0])
            keep_text(c, prop, v);
        else if (style_text_of(cs, prop))
            put_text(c, prop, (Str){"", 0});
        break;
    }
    case PROP_pointer_events:
        cs->pointer_events_none = v->kw == KW_none;
        if (v->kw != KW_none && v->kw != KW_auto)
            keep_text(c, prop, v);
        else if (style_text_of(cs, prop))
            put_text(c, prop, (Str){"", 0});
        break;
    case PROP_caret_color:
        cs->caret_auto = v->t == VT_KW;
        if (!cs->caret_auto)
            cs->caret_color = colp(c, prop, v);
        break;
    case PROP_accent_color:
        cs->accent_auto = v->t == VT_KW;
        if (!cs->accent_auto)
            cs->accent_color = colp(c, prop, v);
        break;
    case PROP_display:
        cs->display = cs->orig_display = displayv(v);
        cs->lanes = val_kw(v, KW_grid_lanes) || val_kw(v, KW_inline_grid_lanes);
        if (v->t == VT_SEQ)
            keep_text(c, prop, v);
        break;
    case PROP_contain: {
        static const u16 k[] = {KW_size, KW_inline_size, KW_layout, KW_style, KW_paint};
        cs->contain          = val_kw(v, KW_strict)    ? 1 | 4 | 8 | 16
                               : val_kw(v, KW_content) ? 4 | 8 | 16
                                                       : (u8)seq_bits(v, k, 5);
        break;
    }
    case PROP_border_top_left_radius:
        corner(c, v, &cs->radius[0], a);
        break;
    case PROP_border_top_right_radius:
        corner(c, v, &cs->radius[2], a);
        break;
    case PROP_border_bottom_right_radius:
        corner(c, v, &cs->radius[4], a);
        break;
    case PROP_border_bottom_left_radius:
        corner(c, v, &cs->radius[6], a);
        break;
    case PROP_corner_top_left_shape:
    case PROP_corner_top_right_shape:
    case PROP_corner_bottom_right_shape:
    case PROP_corner_bottom_left_shape: {
        const Val* n = v && v->t == VT_FN && v->n ? v->v[0] : NULL;
        const f64 k  = n ? n->t == VT_KW ? n->kw == KW_infinity ? (f64)INFINITY : -(f64)INFINITY
                                         : numv(c, n, 1)
                       : !v || v->t != VT_KW  ? 1
                       : v->kw == KW_scoop    ? -1
                       : v->kw == KW_bevel    ? 0
                       : v->kw == KW_notch    ? -(f64)INFINITY
                       : v->kw == KW_square   ? (f64)INFINITY
                       : v->kw == KW_squircle ? 2
                                              : 1;
        cs->corner[prop - PROP_corner_top_left_shape] = isnan(k) ? 0 : (f32)(k - 1);
        break;
    }
    case PROP_outline_style: {
        static const u16 k[] = {KW_none,   KW_auto,   KW_dotted, KW_dashed, KW_solid,
                                KW_double, KW_groove, KW_ridge,  KW_inset,  KW_outset};
        cs->outline_s        = kw_pos(v, k, 10);
        break;
    }
    case PROP_z_index:
        cs->z_auto  = v->t == VT_KW;
        cs->z_index = cs->z_auto ? 0 : intv(c, v);
        break;
    case PROP_aspect_ratio: {
        const Val* r     = v->v[1];
        cs->aspect_auto  = v->v[0] != NULL;
        cs->aspect_ratio = 0;
        if (r) {
            f64 w = numv(c, r->v[0], 1), h = numv(c, r->v[1]->v[1], 1);
            if (w > 0 && h > 0)
                cs->aspect_ratio = (f32)(w / h);
            keep_text(c, prop, v);
        }
        break;
    }
    case PROP_object_position:
        position(c, v, &cs->object_x, &cs->object_y, a);
        break;
    case PROP_perspective_origin:
        position(c, v, &cs->persp_x, &cs->persp_y, a);
        break;
    case PROP_transform_origin:
        position(c, v->v[0], &cs->torigin_x, &cs->torigin_y, a);
        cs->torigin_z = v->v[1] ? pxv(c, v->v[1]) : 0;
        break;
    case PROP_vertical_align: {
        static const u16 k[] = {KW_baseline, KW_sub,    KW_super,  KW_top,
                                KW_text_top, KW_middle, KW_bottom, KW_text_bottom};
        cs->valign_len       = (Len){0};
        if (v->t == VT_KW) {
            cs->vertical_align = kw_pos(v, k, 8);
            break;
        }
        cs->vertical_align = VA_LEN;
        cs->valign_len     = lenv(c, v, a);
        break;
    }
    case PROP_text_decoration_line: {
        static const u16 k[] = {KW_underline, KW_overline, KW_line_through, KW_blink};
        cs->deco_line        = (u8)seq_bits(v, k, 4);
        text_when(c, prop, v, val_kw(v, KW_spelling_error) || val_kw(v, KW_grammar_error));
        break;
    }
    case PROP_text_decoration_thickness:
        cs->deco_thick = v->t == VT_KW ? (v->kw == KW_auto ? -1 : -2)
                                       : MAX((f32)fix(numv(c, v, cs->font_size)), 0);
        break;
    case PROP_box_shadow:
        cs->box_shadow = shadows(c, v, &cs->nbox_shadow, true, a);
        break;
    case PROP_opacity:
        cs->opacity = alpha01(c, v);
        break;
    case PROP_fill_opacity:
        cs->fill_opacity = alpha01(c, v);
        break;
    case PROP_stroke_opacity:
        cs->stroke_opacity = alpha01(c, v);
        break;
    case PROP_stop_opacity:
        cs->stop_opacity = alpha01(c, v);
        break;
    case PROP_flood_opacity:
        cs->flood_opacity = alpha01(c, v);
        break;
    case PROP_mix_blend_mode:
        cs->mix_blend = blendv(v->kw);
        break;
    case PROP_transform:
        cs->transform = transforms(c, v, &cs->ntransform, a);
        break;
    case PROP_translate:
    case PROP_rotate:
    case PROP_scale: {
        int k                  = prop == PROP_translate ? 0 : prop == PROP_rotate ? 1 : 2;
        cs->indiv_transform[k] = NULL;
        if (v->t == VT_NATIVE) {
            cs->indiv_transform[k] = native(v, a);
            break;
        }
        if (v->t == VT_KW)
            break;
        Transform* t = arena_new(a, Transform);
        t->lx = t->ly = (Len){.kind = LEN_PX};
        if (k == 0) {
            t->kind = TF_TRANSLATE;
            t->lx   = lenv(c, v->v[0], a);
            if (v->v[1]) {
                t->ly = lenv(c, v->v[1]->v[0], a);
                if (v->v[1]->v[1])
                    t->v[0] = pxv(c, v->v[1]->v[1]);
            }
        } else if (k == 1) {
            const Val* ax = v->v[0];
            t->kind       = ax && !val_kw(ax, KW_z) ? TF_ROTATE3D : TF_ROTATE;
            if (t->kind == TF_ROTATE)
                t->v[0] = num1(c, v->v[1]);
            else {
                if (ax->t == VT_KW)
                    t->v[ax->kw == KW_y] = 1;
                else
                    for (u32 i = 0; i < 3; i++)
                        t->v[i] = num1(c, ax->v[i]);
                t->v[3] = num1(c, v->v[1]);
            }
        } else {
            t->kind = TF_SCALE;
            t->v[0] = num1(c, v->v[0]);
            t->v[1] = v->n > 1 ? num1(c, v->v[1]) : t->v[0];
            t->v[2] = v->n > 2 ? num1(c, v->v[2]) : 1;
        }
        cs->indiv_transform[k] = t;
        break;
    }
    case PROP_filter:
        cs->filter = filters(c, v, &cs->nfilter, a);
        if (v->t != VT_KW)
            filter_text(c, prop, v);
        break;
    case PROP_backdrop_filter:
        cs->backdrop = filters(c, v, &cs->nbackdrop, a);
        if (v->t != VT_KW)
            filter_text(c, prop, v);
        break;
    case PROP_clip_path:
        cs->clip_path = clip_path(c, v, a);
        if (cs->clip_path.kind != CLIP_NONE && cs->clip_path.kind != CLIP_INSET)
            shape_text(c, prop, v);
        break;
    case PROP_mask_mode: {
        static const u16 k[] = {KW_match_source, KW_alpha, KW_luminance};
        cs->mask_mode        = kw_pos(v->v[0], k, 3);
        if (v->n > 1)
            keep_text(c, prop, v);
        break;
    }
    case PROP_border_image_source:
        cs->border_image = imagev(c, v, a);
        if (has_gradient(v))
            keep_text(c, prop, abs_image(c, v));
        break;
    case PROP_border_image_slice:
        cs->bi_fill = v->v[1] != NULL;
        for (u32 i = 0; i < 4; i++) {
            const Val* x        = side4(v->v[0], i);
            cs->bi_slice_pct[i] = x->t == VT_PCT || (x->t == VT_CALC && x->unit == CAT_PCT);
            cs->bi_slice[i]     = (f32)MAX(numv(c, x, 100), 0);
        }
        break;
    case PROP_border_image_width:
        for (u32 i = 0; i < 4; i++) {
            const Val* x        = side4(v, i);
            cs->bi_width_num[i] = x->t == VT_NUM || (x->t == VT_CALC && x->unit == CAT_NUM);
            cs->bi_width[i] =
                cs->bi_width_num[i] ? (Len){.kind = LEN_PX, .v = num1(c, x)} : lenv(c, x, a);
        }
        break;
    case PROP_border_image_outset:
        for (u32 i = 0; i < 4; i++) {
            const Val* x         = side4(v, i);
            cs->bi_outset_num[i] = x->t == VT_NUM || (x->t == VT_CALC && x->unit == CAT_NUM);
            cs->bi_outset[i]     = num1(c, x);
        }
        break;
    case PROP_border_image_repeat: {
        static const u16 k[] = {KW_stretch, KW_repeat, KW_round, KW_space};
        cs->bi_repeat[0]     = kw_pos(v->v[0], k, 4);
        cs->bi_repeat[1]     = kw_pos(v->v[v->n - 1], k, 4);
        break;
    }
    case PROP_touch_action: {
        static const u16 k[] = {KW_none, KW_pan_x, KW_pan_y, KW_pinch_zoom, KW_manipulation};
        cs->touch_action     = (u8)seq_bits(v, k, 5);
        break;
    }
    case PROP_will_change: {
        cs->will_change = 0;
        if (v->t == VT_KW)
            break;
        keep_text(c, prop, v);
        for (u32 i = 0; i < v->n; i++) {
            int p = css_prop_id(val_str(v->v[i]));
            u16 k = kw_id(val_str(v->v[i]));
            if (k == KW_scroll_position)
                cs->will_change |= 2;
            else if (k == KW_contents)
                cs->will_change |= 4;
            else if (p == PROP_transform || p == PROP_translate || p == PROP_rotate ||
                     p == PROP_scale || p == PROP_perspective || p == PROP_filter ||
                     p == PROP_backdrop_filter)
                cs->will_change |= 1 | 8;
            else if (p == PROP_opacity || p == PROP_position || p == PROP_z_index ||
                     p == PROP_clip_path || p == PROP_mask || p == PROP_mask_image ||
                     p == PROP_mix_blend_mode || p == PROP_isolation)
                cs->will_change |= 1;
            if (p == PROP_opacity || p == PROP_filter || p == PROP_backdrop_filter ||
                p == PROP_clip_path || p == PROP_mask || p == PROP_mask_image ||
                p == PROP_mix_blend_mode)
                cs->will_change |= 16;
        }
        break;
    }
    case PROP_align_items:
        cs->align_items = alignv(v);
        break;
    case PROP_align_self:
        cs->align_self = alignv(v);
        break;
    case PROP_align_content:
        cs->align_content = alignv(v);
        break;
    case PROP_justify_self:
        cs->justify_self = alignv(v);
        break;
    case PROP_justify_content:
        cs->justify_content = alignv(v);
        break;
    case PROP_justify_items: {
        cs->justify_legacy = val_kw(v, KW_legacy) || (v->t == VT_SEQ && val_kw(v->v[0], KW_legacy));
        if (!cs->justify_legacy) {
            cs->justify_items = alignv(v);
            break;
        }
        if (v->t == VT_SEQ && v->v[1]) {
            cs->justify_items = alignv(v->v[1]);
            break;
        }
        cs->justify_legacy = c->parent != cs && c->parent->justify_legacy;
        cs->justify_items =
            cs->justify_legacy ? c->parent->justify_items : (Align){.kind = AL_NORMAL};
        break;
    }
    case PROP_grid_template_rows:
        cs->grid_rows = grid_template(c, v, a);
        if (v->t != VT_KW)
            keep_text(c, prop, v);
        break;
    case PROP_grid_template_columns:
        cs->grid_cols = grid_template(c, v, a);
        if (v->t != VT_KW)
            keep_text(c, prop, v);
        break;
    case PROP_grid_template_areas:
        compute_areas(c, v);
        if (v->t != VT_KW)
            keep_text(c, prop, v);
        break;
    case PROP_grid_auto_rows:
    case PROP_grid_auto_columns: {
        GridTrack* t = arena_array(a, GridTrack, v->n);
        for (u32 i = 0; i < v->n; i++)
            track_size(c, &t[i], v->v[i], a);
        if (prop == PROP_grid_auto_rows) {
            cs->auto_rows  = t;
            cs->nauto_rows = (int)v->n;
        } else {
            cs->auto_cols  = t;
            cs->nauto_cols = (int)v->n;
        }
        break;
    }
    case PROP_grid_lanes_direction:
        cs->lanes_dir =
            v->t == VT_SEQ
                ? (u8)((val_kw(v->v[0], KW_row) ? 1 : 2) |
                       (v->v[1]
                            ? seq_bits(v->v[1], (const u16[]){KW_fill_reverse, KW_track_reverse}, 2)
                                  << 2
                            : 0))
            : val_kw(v, KW_row)    ? 1
            : val_kw(v, KW_column) ? 2
                                   : 0;
        break;
    case PROP_flex_wrap: {
        const Val *w = v->t == VT_SEQ ? v->v[0] : v, *bal = v->t == VT_SEQ ? v->v[1] : NULL;
        if (val_kw(w, KW_balance)) {
            bal = w;
            w   = NULL;
        }
        cs->flex_balance = bal != NULL;
        cs->flex_wrap    = val_kw(w, KW_wrap_reverse) ? 2 : bal || val_kw(w, KW_wrap);
        break;
    }
    case PROP_fit_tolerance:
        cs->fit_tolerance = val_kw(v, KW_infinite) ? (Len){.kind = LEN_NONE} : lenv(c, v, a);
        break;
    case PROP_grid_auto_flow:
        cs->grid_flow = (u8)((val_kw(v->v[0], KW_column) ? 1 : 0) | (v->v[1] ? 2 : 0));
        break;
    case PROP_grid_row_start:
        cs->row_start = grid_line(c, v);
        break;
    case PROP_grid_row_end:
        cs->row_end = grid_line(c, v);
        break;
    case PROP_grid_column_start:
        cs->col_start = grid_line(c, v);
        break;
    case PROP_grid_column_end:
        cs->col_end = grid_line(c, v);
        break;
    case PROP_column_count:
        cs->col_count = v->t == VT_KW ? 0 : MIN(intv(c, v), 10000);
        break;
    case PROP_content:
        compute_content(c, v);
        break;
    case PROP_counter_reset:
        cs->cnt_reset = counters(c, v, 0, &cs->ncnt_reset);
        break;
    case PROP_counter_increment:
        cs->cnt_inc = counters(c, v, 1, &cs->ncnt_inc);
        break;
    case PROP_counter_set:
        cs->cnt_set = counters(c, v, 0, &cs->ncnt_set);
        break;
    case PROP_line_clamp:
        cs->line_clamp = v->t == VT_KW ? 0 : intv(c, v);
        break;
    case PROP_fill:
        paint_of(c, prop, v, &cs->fill_kind, &cs->fill, &cs->fill_url);
        break;
    case PROP_stroke:
        paint_of(c, prop, v, &cs->stroke_kind, &cs->stroke, &cs->stroke_url);
        break;
    case PROP_stroke_dasharray: {
        cs->stroke_dash  = NULL;
        cs->nstroke_dash = 0;
        if (v->t == VT_KW)
            break;
        u32 n = 0;
        for (u32 i = 0; i < v->n; i++)
            n += v->v[i]->n;
        Len* d = arena_array(a, Len, n);
        for (u32 i = 0; i < v->n; i++)
            for (u32 k = 0; k < v->v[i]->n; k++)
                d[cs->nstroke_dash++] = lenv(c, v->v[i]->v[k], a);
        cs->stroke_dash = d;
        break;
    }
    case PROP_scroll_snap_type: {
        static const u16 k[] = {KW_none, KW_x, KW_y, KW_block, KW_inline, KW_both};
        const Val* ax        = v->t == VT_SEQ ? v->v[0] : v;
        cs->scroll_snap_type =
            (u8)(kw_pos(ax, k, 6) | (v->t == VT_SEQ && val_kw(v->v[1], KW_mandatory) ? 8 : 0));
        break;
    }
    case PROP_scroll_snap_align: {
        static const u16 k[]  = {KW_none, KW_start, KW_end, KW_center};
        cs->scroll_snap_align = (u8)(kw_pos(v->v[0], k, 4) | kw_pos(v->v[v->n - 1], k, 4) << 2);
        break;
    }
    case PROP_scrollbar_gutter:
        cs->scrollbar_gutter = v->t == VT_KW ? 0 : v->v[1] ? 3 : 1;
        break;
    case PROP_container_type:
    case PROP_container_name:
        container_values(cs, prop, v, a);
        break;
    default:
        break;
    }
}

void put_clip_inset(Buf* b, const ClipPath* p);

/**
 * A <position> as two lengths.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (const Val*)
 */
static const Val* place(Comp* c, const Val* v) {
    Len x, y;
    position(c, v, &x, &y, &c->tmp);
    const Val* at[4] = {val_of_len(&c->tmp, x), NULL, val_of_len(&c->tmp, y), NULL};
    return at[0] && at[2] ? val_new_list(&c->tmp, VT_SEQ, 0, at, 4) : v;
}

/**
 * rect() and xywh() compute to inset(), positions to two lengths.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @return (void)
 */
static void shape_text(Comp* c, int prop, const Val* v) {
    const Val* s = v->t == VT_SEQ ? v->v[0] : NULL;
    if (s && (s->kw == KW_circle || s->kw == KW_ellipse) && s->n > 1 && s->v[1]) {
        const Val *w[2] = {s->v[1]->v[0], place(c, s->v[1]->v[1])},
                  *k[2] = {s->v[0], val_new_list(&c->tmp, VT_SEQ, 0, w, 2)};
        const Val* o[2] = {val_new_list(&c->tmp, VT_FN, s->kw, k, 2), v->v[1]};
        keep_text(c, prop, val_new_list(&c->tmp, VT_SEQ, 0, o, 2));
        return;
    }
    if (s && s->kw == KW_ray && s->v[3]) {
        const Val *w[2] = {s->v[3]->v[0], place(c, s->v[3]->v[1])},
                  *k[4] = {s->v[0], s->v[1], s->v[2], val_new_list(&c->tmp, VT_SEQ, 0, w, 2)};
        const Val* o[2] = {val_new_list(&c->tmp, VT_FN, KW_ray, k, 4), v->v[1]};
        keep_text(c, prop, val_new_list(&c->tmp, VT_SEQ, 0, o, 2));
        return;
    }
    if (!s || s->t != VT_FN || (s->kw != KW_rect && s->kw != KW_xywh)) {
        keep_text(c, prop, v);
        return;
    }
    ClipPath p = clip_path(c, s, &c->tmp);
    Buf b      = {0};
    put_clip_inset(&b, &p);
    if (v->v[1]) {
        buf_putc(&b, ' ');
        val_put(&b, v->v[1]);
    }
    put_text(c, prop, buf_str(&b));
    buf_free(&b);
}

/**
 * Copy the fields of one property from another style; pointers stay shared.
 * @param d (ComputedStyle*)
 * @param s (const ComputedStyle*)
 * @param prop (int)
 * @return (void)
 */
static void copy_fields(ComputedStyle* d, const ComputedStyle* s, int prop) {
    for (int i = 0; i < 4 && css_props[prop].f[i].size; i++)
        memcpy((char*)d + css_props[prop].f[i].off, (const char*)s + css_props[prop].f[i].off,
               css_props[prop].f[i].size);
    if (prop == PROP_font_synthesis_weight || prop == PROP_font_synthesis_style) {
        u8 b              = prop == PROP_font_synthesis_weight ? 1 : 2;
        d->font_synthesis = (u8)((d->font_synthesis & ~b) | (s->font_synthesis & b));
    }
}

/**
 * Scale the absolute part of a length; percentages and calculations stay.
 * @param l (Len)
 * @param k (f32)
 * @return (Len)
 */
static Len scaled(Len l, f32 k) {
    if (l.kind == LEN_PX || l.kind == LEN_CALC || l.kind == LEN_FIT_CONTENT ||
        l.kind == LEN_STRETCH)
        l.v *= k;
    return l;
}

/**
 * Scale a shape by a zoom factor, copying its points and commands to arena `a`.
 * @param p (ClipPath)
 * @param k (f32)
 * @param a (Arena*)
 * @return (ClipPath)
 */
static ClipPath scaled_path(ClipPath p, f32 k, Arena* a) {
    p.zoom *= k;
    for (int i = 0; i < 8; i++) {
        p.v[i]     = scaled(p.v[i], k);
        p.radii[i] = scaled(p.radii[i], k);
    }
    Len* pts = p.npts ? arena_array(a, Len, (size_t)p.npts * 2) : NULL;
    for (int i = 0; i < p.npts * 2; i++)
        pts[i] = scaled(p.pts[i], k);
    p.pts          = pts;
    ShapeCmd* cmds = p.ncmds ? arena_array(a, ShapeCmd, (size_t)p.ncmds) : NULL;
    for (int i = 0; i < p.ncmds; i++) {
        cmds[i] = p.cmds[i];
        for (int j = 0; j < 6; j++)
            cmds[i].v[j] = scaled(cmds[i].v[j], k);
        for (int j = 0; j < 2; j++)
            cmds[i].r[j] = scaled(cmds[i].r[j], k);
    }
    p.cmds = cmds;
    return p;
}

/**
 * Replace an inherited shadow list by one with its lengths multiplied by k.
 * @param c (Comp*)
 * @param prop (int)
 * @param list (const Shadow**)
 * @param n (int)
 * @param k (f32)
 * @return (void)
 */
static void rescale_shadows(Comp* c, int prop, const Shadow** list, int n, f32 k) {
    if (!n)
        return;
    Shadow* s = arena_array(arena_for(c, prop), Shadow, n);
    for (int i = 0; i < n; i++) {
        s[i] = (*list)[i];
        s[i].x *= k;
        s[i].y *= k;
        s[i].blur *= k;
        s[i].spread *= k;
    }
    *list = s;
}

/**
 * Replace an inherited filter list by one with its lengths multiplied by k.
 * @param c (Comp*)
 * @param prop (int)
 * @param list (const Filter**)
 * @param n (int)
 * @param k (f32)
 * @return (void)
 */
static void rescale_filters(Comp* c, int prop, const Filter** list, int n, f32 k) {
    if (!n)
        return;
    Filter* f = arena_array(arena_for(c, prop), Filter, n);
    memcpy(f, *list, (size_t)n * sizeof *f);
    for (int i = 0; i < n; i++)
        if (f[i].kind == FILTER_BLUR || f[i].kind == FILTER_DROP_SHADOW) {
            f[i].v[0] *= k;
            f[i].v[1] *= k;
            if (f[i].kind == FILTER_DROP_SHADOW)
                f[i].v[2] *= k;
        }
    *list = f;
}

/**
 * Multiply the lengths of an inherited property by k, the zoom relative to the parent.
 * @param c (Comp*)
 * @param prop (int)
 * @param k (f32)
 * @return (void)
 */
static void rescale(Comp* c, int prop, f32 k) {
    ComputedStyle* cs = c->cs;
    const PropDef* d  = &css_props[prop];
    switch (prop) {
    case PROP_line_height:
        if (cs->line_height_num < 0)
            cs->line_height *= k;
        return;
    case PROP_letter_spacing:
        cs->letter_spacing *= k;
        return;
    case PROP_word_spacing:
        cs->word_spacing *= k;
        return;
    case PROP_tab_size:
        if (cs->tab_size_px)
            cs->tab_size *= k;
        return;
    case PROP_border_spacing:
        cs->border_spacing_x *= k;
        cs->border_spacing_y *= k;
        return;
    case PROP_text_underline_offset:
        cs->underline_off *= k;
        return;
    case PROP_text_decoration_thickness:
        if (cs->deco_thick > 0)
            cs->deco_thick *= k;
        return;
    case PROP_border_image_outset:
        for (int i = 0; i < 4; i++)
            if (!cs->bi_outset_num[i])
                cs->bi_outset[i] *= k;
        return;
    case PROP_text_shadow:
        rescale_shadows(c, prop, &cs->text_shadow, cs->ntext_shadow, k);
        return;
    case PROP_box_shadow:
        rescale_shadows(c, prop, &cs->box_shadow, cs->nbox_shadow, k);
        return;
    case PROP_filter:
        rescale_filters(c, prop, &cs->filter, cs->nfilter, k);
        return;
    case PROP_backdrop_filter:
        rescale_filters(c, prop, &cs->backdrop, cs->nbackdrop, k);
        return;
    case PROP_stroke_dasharray: {
        if (!cs->nstroke_dash)
            return;
        Len* s = arena_array(arena_for(c, prop), Len, cs->nstroke_dash);
        for (int i = 0; i < cs->nstroke_dash; i++)
            s[i] = scaled(cs->stroke_dash[i], k);
        cs->stroke_dash = s;
        return;
    }
    case PROP_border_image_source:
    case PROP_list_style_image:
        return;
    case PROP_clip_path:
        cs->clip_path = scaled_path(cs->clip_path, k, &c->priv->a);
        return;
    default:
        break;
    }
    if (d->kind == PK_PX)
        *(f32*)(void*)((char*)cs + d->f[0].off) *= k;
    if (d->kind == PK_LEN || d->kind == PK_CUSTOM)
        for (int i = 0; i < 4 && d->f[i].size; i++)
            if (d->f[i].size >= sizeof(Len) && d->f[i].size % sizeof(Len) == 0) {
                Len* l = (Len*)(void*)((char*)cs + d->f[i].off);
                for (size_t q = 0; q < d->f[i].size / sizeof(Len); q++)
                    l[q] = scaled(l[q], k);
            }
}

/**
 * Compute the element's zoom and rescale the inherited lengths by its change.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_zoom(Comp* c) {
    ComputedStyle* cs = c->cs;
    const f32 from    = c->parent->zoom > 0 ? c->parent->zoom : 1;
    const Val* v;
    f64 own = 1;
    if (is_set(c, PROP_zoom)) {
        const Src s = source(c, PROP_zoom, &v);
        const Str p =
            style_text_of(c->parent, PROP_zoom) ? style_text(c->parent, PROP_zoom) : S("1");
        if (s == SRC_INHERIT)
            own = strtod(p.p, NULL);
        else if (s == SRC_VALUE && v->t != VT_KW)
            own = numv(c, v, 1);
        if (!(own > 0))
            own = 1;
        own = CLAMP(own, 1e-3, 1e3);
        if (own != 1) {
            Buf b = {0};
            css_put_num(&b, own);
            put_text(c, PROP_zoom, buf_str(&b));
            buf_free(&b);
        }
    }
    cs->zoom = CLAMP(from * (f32)own, 1e-3f, 1e3f);

    const Element* e = c->in->el;
    if (e && e->ns == NS_SVG && e->n.parent && is_el(e->n.parent) &&
        ((const Element*)e->n.parent)->ns == NS_SVG && !el_is_svg(e->n.parent, T_foreignObject))
        cs->zoom = 1;
    c->ue.zoom = c->env.zoom = cs->zoom;
    const f32 k              = cs->zoom / from;
    if (k == 1 || !c->in->parent)
        return;
    static const u16 inherited[] = {
        PROP_line_height,  PROP_letter_spacing,    PROP_word_spacing,          PROP_text_indent,
        PROP_tab_size,     PROP_border_spacing,    PROP_text_underline_offset, PROP_text_shadow,
        PROP_stroke_width, PROP_stroke_dashoffset, PROP_stroke_dasharray};
    for (size_t i = 0; i < ARRAY_LEN(inherited); i++)
        rescale(c, inherited[i], k);
}

/**
 * offset-*, in the same way.
 * @param c (Comp*)
 * @param prop (int)
 * @param s (Src)
 * @param v (const Val*)
 * @return (bool)
 */
static bool motion_fields(Comp* c, int prop, Src s, const Val* v) {
    ComputedStyle* cs      = c->cs;
    const ComputedStyle* p = c->parent;
    Arena* a               = &c->priv->a;
    if (prop < PROP_offset_path || prop > PROP_offset_rotate || prop == PROP_offset_distance)
        return false;
    if (s == SRC_INHERIT)
        switch (prop) {
        case PROP_offset_path:
            cs->motion = p->motion;
            return true;
        case PROP_offset_position:
            cs->offset_at = p->offset_at;
            cs->offset_x  = p->offset_x;
            cs->offset_y  = p->offset_y;
            return true;
        case PROP_offset_anchor:
            cs->offset_anchored = p->offset_anchored;
            cs->offset_anchor_x = p->offset_anchor_x;
            cs->offset_anchor_y = p->offset_anchor_y;
            return true;
        default:
            cs->offset_fixed = p->offset_fixed;
            cs->offset_angle = p->offset_angle;
            return true;
        }
    if (s != SRC_VALUE)
        return true;
    if (prop == PROP_offset_position) {
        cs->offset_at = val_kw(v, KW_normal) ? 0 : val_kw(v, KW_auto) ? 1 : 2;
        if (cs->offset_at == 2)
            position(c, v, &cs->offset_x, &cs->offset_y, a);
    } else if (prop == PROP_offset_anchor) {
        cs->offset_anchored = !val_kw(v, KW_auto);
        if (cs->offset_anchored)
            position(c, v, &cs->offset_anchor_x, &cs->offset_anchor_y, a);
    } else if (prop == PROP_offset_rotate) {
        const Val *way = v->t == VT_SEQ ? v->v[0] : v, *turn = v->t == VT_SEQ ? v->v[1] : NULL;
        cs->offset_fixed = !way;
        cs->offset_angle = (turn ? num1(c, turn) : 0) + (val_kw(way, KW_reverse) ? 180 : 0);
    } else if (!val_kw(v, KW_none)) {
        Motion* m    = arena_new(a, Motion);
        const Val* f = v->t == VT_SEQ ? v->v[0] : v;
        if (f && f->t == VT_FN && f->kw == KW_ray) {
            static const u16 sizes[] = {KW_closest_side, KW_closest_corner, KW_farthest_side,
                                        KW_farthest_corner, KW_sides},
                             boxes[] = {KW_border_box, KW_padding_box, KW_content_box,
                                        KW_margin_box, KW_fill_box,    KW_stroke_box,
                                        KW_view_box};
            m->angle                 = num1(c, f->v[0]);
            if (f->v[1])
                m->size = kw_pos(f->v[1], sizes, 5);
            m->contain = f->v[2] != NULL;
            m->centred = f->v[3] != NULL;
            if (m->centred)
                position(c, f->v[3]->v[1], &m->path.v[0], &m->path.v[1], a);
            if (v->t == VT_SEQ && v->v[1])
                m->path.box = kw_pos(v->v[1], boxes, 7);
        } else {
            m->path    = clip_path(c, v, a);
            m->centred = f && f->t == VT_FN && (f->kw == KW_circle || f->kw == KW_ellipse) &&
                         f->n > 1 && f->v[1];
        }
        cs->motion = m;
    }
    return true;
}

/**
 * shape-*: the text is what the style reports, these fields are what layout uses.
 * @param c (Comp*)
 * @param prop (int)
 * @param s (Src)
 * @param v (const Val*)
 * @return (void)
 */
static void shape_fields(Comp* c, int prop, Src s, const Val* v) {
    ComputedStyle* cs      = c->cs;
    const ComputedStyle* p = c->parent;
    if (s == SRC_INHERIT) {
        const f32 k = (f32)zoom_ratio(cs->zoom, p->zoom);
        if (prop == PROP_shape_outside) {
            cs->shape_outside = p->shape_outside;
            if (k != 1 && cs->shape_outside) {
                ShapeOutside* o   = arena_new(&c->priv->a, ShapeOutside);
                *o                = *cs->shape_outside;
                o->path           = scaled_path(o->path, k, &c->priv->a);
                cs->shape_outside = o;
            }
        } else if (prop == PROP_object_view_box) {
            cs->view_box = p->view_box;
            if (k != 1 && cs->view_box) {
                ClipPath* o  = arena_new(&c->priv->a, ClipPath);
                *o           = scaled_path(*cs->view_box, k, &c->priv->a);
                cs->view_box = o;
            }
        } else if (prop == PROP_border_shape) {
            cs->border_shape = p->border_shape;
            if (k != 1 && cs->border_shape) {
                ClipPath* o = arena_array(&c->priv->a, ClipPath, 2);
                for (int i = 0; i < 2; i++)
                    o[i] = scaled_path(p->border_shape[i], k, &c->priv->a);
                cs->border_shape = o;
            }
        } else if (prop == PROP_shape_margin)
            cs->shape_margin = scaled(p->shape_margin, k);
        else
            cs->shape_threshold = p->shape_threshold;
    } else if (s != SRC_VALUE)
        return;
    else if (prop == PROP_shape_margin)
        cs->shape_margin = lenv(c, v, &c->priv->a);
    else if (prop == PROP_shape_image_threshold)
        cs->shape_threshold = CLAMP(num1(c, v), 0, 1);
    else if (prop == PROP_border_shape) {
        if (v->t != VT_SEQ || !v->v[0])
            return;
        ClipPath* o    = arena_array(&c->priv->a, ClipPath, 2);
        const bool two = v->n > 1 && v->v[1];
        for (int i = 0; i <= two; i++) {
            o[i] = clip_path(c, v->v[i], &c->priv->a);
            if (!v->v[i]->v[1])
                o[i].box = !two ? 7 : i;
        }
        if (o[0].kind != CLIP_NONE)
            cs->border_shape = o;
    } else if (prop == PROP_object_view_box) {
        if (val_kw(v, KW_none))
            return;
        ClipPath* o = arena_new(&c->priv->a, ClipPath);
        *o          = clip_path(c, v, &c->priv->a);
        if (o->kind == CLIP_INSET)
            cs->view_box = o;
    } else if (!val_kw(v, KW_none)) {
        ShapeOutside* o = arena_new(&c->priv->a, ShapeOutside);
        if (v->t == VT_SEQ) {
            o->path = clip_path(c, v, &c->priv->a);
            if (!v->v[1])
                o->path.box = 3;
        } else
            o->img = imagev(c, v, &c->priv->a);
        cs->shape_outside = o;
    }
}

/**
 * Compute a font-palette value, with the weights of palette-mix() as plain percentages.
 * @param c (Comp*)
 * @param v (const Val*)
 * @return (const Val*)
 */
static const Val* palettev(Comp* c, const Val* v) {
    if (v->t != VT_FN || v->kw != KW_palette_mix)
        return v;
    const Val *pal[PALETTES_MAX], *pc[PALETTES_MAX];
    int n = 0;
    for (u32 i = 1; i < v->n && n < PALETTES_MAX; i += 2, n++) {
        pal[n] = palettev(c, v->v[i]->v[0]);
        pc[n]  = v->v[i]->v[1];
        if (pc[n] && pc[n]->t != VT_PCT)
            pc[n] = val_new_dim(&c->tmp, CLAMP(numv(c, pc[n], 100), 0, 100), U_PCT);
    }
    return css_palette_mix(&c->tmp, v->v[0], pal, pc, n);
}

/**
 * Return the computed value of position-area, or that of another property as it is.
 * @param c (Comp*)
 * @param prop (int)
 * @param v (const Val*)
 * @return (const Val*)
 */
static const Val* areav(Comp* c, int prop, const Val* v) {
    return prop == PROP_position_area ? css_area_computed(v, &c->tmp) : v;
}

/**
 * Compute one property that others do not depend on, whether inherited, initial or set.
 * @param c (Comp*)
 * @param prop (int)
 * @return (void)
 */
static void apply(Comp* c, int prop) {
    const PropDef* d  = &css_props[prop];
    ComputedStyle* cs = c->cs;
    const Val* v;
    Src s = source(c, prop, &v);
    if (prop == PROP_shape_outside || prop == PROP_shape_margin ||
        prop == PROP_shape_image_threshold || prop == PROP_object_view_box ||
        prop == PROP_border_shape)
        shape_fields(c, prop, s, v);
    const bool moves = motion_fields(c, prop, s, v);
    if (s == SRC_INHERIT) {
        if (d->flags & PI_INHERITED)
            return;
        copy_fields(cs, c->parent, prop);
        if (prop == PROP_outline_color && (cs->outline_is = c->parent->outline_is) != 2)
            cs->outline_c = cs->color;
        if (cs->zoom != c->parent->zoom)
            rescale(c, prop, (f32)zoom_ratio(cs->zoom, c->parent->zoom));
        c->priv->uses |= SU_EXPLICIT_INHERIT;
        c->priv->inherits |= prop_bit(prop);
        if (d->flags & PI_POINTER || d->kind == PK_LEN || d->kind == PK_CUSTOM ||
            prop == PROP_shape_outside || prop == PROP_object_view_box ||
            prop == PROP_border_shape || prop == PROP_shape_margin || moves)
            hold_parent(c, prop_bit(prop));
        const PropText* t = style_text_of(c->parent, prop);
        if (t)
            put_text(c, prop, t->text);
        return;
    }
    if (prop == PROP_zoom)
        return;
    if (d->kind == PK_TEXT) {
        bool plain = s == SRC_INITIAL || val_eq(v, css_initial_val[prop]);
        if (!plain) {
            if (prop == PROP_shape_image_threshold) {
                char z[32];
                snprintf(z, sizeof z, "%g", (double)CLAMP(num1(c, v), 0, 1));
                put_text(c, prop, str_c(z));
            } else if (prop == PROP_text_size_adjust && val_kw(v, KW_none))
                put_text(c, prop, S("100%"));
            else if (prop == PROP_text_justify && val_kw(v, KW_distribute))
                put_text(c, prop, S("inter-character"));
            else if (prop == PROP_text_emphasis_style && v->t == VT_SEQ && !v->v[1]) {
                const Val* k[2] = {val_kw(v->v[0], KW_open) ? v->v[0] : NULL,
                                   val_new_kw(&c->tmp, cs->writing_mode ? KW_sesame : KW_circle)};
                keep_text(c, prop, val_new_list(&c->tmp, VT_SEQ, 0, k, 2));
            } else if ((prop == PROP_offset_position || prop == PROP_offset_anchor) &&
                       v->t != VT_KW)
                keep_text(c, prop, place(c, v));
            else if ((prop == PROP_shape_outside || prop == PROP_offset_path) && v->t == VT_SEQ &&
                     v->v[0] && v->v[0]->t == VT_FN)
                shape_text(c, prop, v);
            else if (prop == PROP_text_stroke_width) {
                char z[32];
                snprintf(z, sizeof z, "%gpx", (double)line_width(c, v));
                put_text(c, prop, str_c(z));
            } else
                keep_text(c, prop, prop == PROP_font_palette ? palettev(c, v) : areav(c, prop, v));
        } else if (style_text_of(cs, prop))
            put_text(c, prop, (Str){"", 0});
        return;
    }
    if (s == SRC_INITIAL) {
        if (d->kind == PK_COLOR || prop == PROP_text_fill_color || prop == PROP_fill ||
            prop == PROP_stroke)
            v = css_initial_val[prop];
        else {
            copy_fields(cs, style_initial(), prop);
            if (cs->zoom != 1 && d->kind == PK_PX)
                rescale(c, prop, cs->zoom);
            if ((d->flags & PI_INHERITED) && style_text_of(cs, prop))
                put_text(c, prop, (Str){"", 0});
            return;
        }
    }
    void* f = (char*)cs + d->f[0].off;
    switch (d->kind) {
    case PK_ENUM:
        *(u8*)f = (u8)MAX(grammar_kw_index(prop_grammar(prop), v->kw), 0);
        if (v->kw == KW_inline_start || v->kw == KW_inline_end)
            keep_text(c, prop, v);
        break;
    case PK_LEN:
        *(Len*)f =
            lenv(c, v,
                 d->flags & PI_INHERITED && (v->t == VT_CALC || v->t == VT_FN) ? arena_for(c, prop)
                                                                               : &c->priv->a);
        break;
    case PK_COLOR:
        *(Color*)f = v->t == VT_COLOR ? colp(c, prop, v) : cs->color;
        if (prop == PROP_flood_color)
            cs->flood_current = uses_current(v);
        if (prop == PROP_outline_color)
            cs->outline_is = val_kw(v, KW_auto)                               ? 1
                             : v->t == VT_COLOR && v->col->kind != CK_CURRENT ? 2
                                                                              : 0;
        break;
    case PK_NUM:
        *(f32*)f = num1(c, v);
        break;
    case PK_PX:
        *(f32*)f = prop == PROP_outline_offset ? val_kw(v, KW_inset) ? -INFINITY : pxv(c, v)
                                               : line_width(c, v);
        break;
    case PK_INT:
        *(i32*)f = intv(c, v);
        break;
    default:
        apply_custom(c, prop, v);
    }
}

static struct {
    struct {
        u16 off, size;
    } r[128];

    int n;
} inh_runs;

/**
 * Find the byte ranges of ComputedStyle that hold inherited properties.
 * @return (void)
 */
static void init_inherited_runs(void) {
    u8* m = xcalloc(1, sizeof(ComputedStyle));
#define MARK(f) memset(m + offsetof(ComputedStyle, f), 1, sizeof(((ComputedStyle*)0)->f))
    for (int p = 0; p < PROP_FIRST_LOGICAL; p++)
        if (css_props[p].flags & PI_INHERITED)
            for (int i = 0; i < 4 && css_props[p].f[i].size; i++)
                memset(m + css_props[p].f[i].off, 1, css_props[p].f[i].size);
    MARK(white_space);
    MARK(text_wrap);
    MARK(lang);
    for (size_t i = 0; i < sizeof(ComputedStyle);) {
        if (!m[i]) {
            i++;
            continue;
        }
        size_t j = i;
        while (j < sizeof(ComputedStyle) && m[j])
            j++;
        if (inh_runs.n == ARRAY_LEN(inh_runs.r))
            panic("css: too many inherited runs");
        inh_runs.r[inh_runs.n].off    = (u16)i;
        inh_runs.r[inh_runs.n++].size = (u16)(j - i);
        i                             = j;
    }
    free(m);
}

/**
 * Copy all inherited fields from the parent style.
 * @param cs (ComputedStyle*)
 * @param p (const ComputedStyle*)
 * @return (void)
 */
static void inherit_from(ComputedStyle* cs, const ComputedStyle* p) {
    for (int i = 0; i < inh_runs.n; i++)
        memcpy((char*)cs + inh_runs.r[i].off, (const char*)p + inh_runs.r[i].off,
               inh_runs.r[i].size);
}

/**
 * Return the style of initial values, built once and never freed.
 * @return (const ComputedStyle*)
 */
const ComputedStyle* style_initial(void) {
    static ComputedStyle* init;
    if (init)
        return init;
    css_init();
    init                   = xcalloc(1, sizeof *init);
    init->refs             = 1u << 30;
    init->priv             = xcalloc(1, sizeof(StylePriv));
    cs_priv(init)->kw_size = 16;
    init_inherited_runs();
    static Atom serif;
    serif                    = ATOM("serif");
    init->families           = &serif;
    init->nfamilies          = 1;
    init->font_size          = 16;
    init->font_weight        = 400;
    init->zoom               = 1;
    init->font_stretch       = 100;
    init->line_height_normal = true;
    init->line_height_num    = -1;
    init->color              = (Color){0, 0, 0, 1};
    static const u64 none[(PROP_LONGHANDS + 63) / 64];
    ComputeIn in   = {.set = none, .pseudo = -1};
    Comp c         = {.in = &in, .cs = init, .priv = init->priv, .parent = init};
    c.cx.current.a = 1;
    c.ue           = (UnitEnv){.font = init, .root_size = 16, .uses = &c.priv->uses};
    c.env          = unit_env(&c.ue);
    c.cx.env       = &c.env;
    InhData* inh   = xcalloc(1, sizeof *inh);
    inh->refs      = 1u << 30;
    c.priv->inh = c.own_inh = inh;
    for (int p = PROP_color + 1; p < PROP_FIRST_LOGICAL; p++) {
        const Val* v     = css_initial_val[p];
        const PropDef* d = &css_props[p];
        void* f          = (char*)init + d->f[0].off;
        if (d->kind == PK_TEXT || (!d->f[0].size && d->kind == PK_CUSTOM))
            continue;
        switch (d->kind) {
        case PK_ENUM:
            *(u8*)f = (u8)MAX(grammar_kw_index(prop_grammar(p), v->kw), 0);
            break;
        case PK_LEN:
            *(Len*)f = lenv(&c, v, &c.priv->a);
            break;
        case PK_COLOR:
            *(Color*)f = colv(&c, v);
            break;
        case PK_NUM:
            *(f32*)f = num1(&c, v);
            break;
        case PK_PX:
            *(f32*)f = val_kw(v, KW_inset) ? -INFINITY : v->t == VT_KW ? 3 : pxv(&c, v);
            break;
        case PK_INT:
            *(i32*)f = intv(&c, v);
            break;
        default:
            apply_custom(&c, p, v);
        }
    }
    init->white_space = WS_NORMAL;
    arena_free(&c.tmp);
    return init;
}

/**
 * Combine the longhands of white-space and text-wrap into the enums that layout reads.
 * @param cs (ComputedStyle*)
 * @return (void)
 */
static void finish_wrapping(ComputedStyle* cs) {
    static const u8 ws[4][2] = {{WS_NORMAL, WS_NOWRAP},
                                {WS_PRE_WRAP, WS_PRE},
                                {WS_PRE_LINE, WS_PRE_LINE},
                                {WS_BREAK_SPACES, WS_BREAK_SPACES}};
    cs->white_space          = ws[MIN(cs->white_space_collapse, 3)][cs->text_wrap_mode & 1];
    cs->text_wrap            = cs->text_wrap_mode         ? 1
                               : cs->text_wrap_style == 1 ? 2
                               : cs->text_wrap_style == 2 ? 3
                                                          : 0;
}

/**
 * Compute text-align where it depends on the parent: match-parent, and the default of th.
 * @param c (Comp*)
 * @return (void)
 */
static void finish_text_align(Comp* c) {
    ComputedStyle* cs = c->cs;
    if (!is_set(c, PROP_text_align) && c->in->el && c->in->pseudo < 0 &&
        el_is(&c->in->el->n, T_th) && c->parent->text_align == TA_START)
        cs->text_align = TA_CENTER;
    if (cs->text_align == TA_MATCH_PARENT) {
        u8 p           = c->parent->text_align;
        bool prtl      = c->parent->direction == 1;
        cs->text_align = p == TA_START ? (prtl ? TA_RIGHT : TA_LEFT)
                         : p == TA_END ? (prtl ? TA_LEFT : TA_RIGHT)
                                       : p;
    }
}

/**
 * Make -webkit-box a block container when it clamps lines, otherwise an old flexbox.
 * @param c (Comp*)
 * @return (void)
 */
static void finish_old_box(Comp* c) {
    ComputedStyle* cs = c->cs;
    cs->clamps        = cs->line_clamp < 0;
    const Val* v      = is_set(c, PROP_display) ? c->in->win[PROP_display].v : NULL;
    bool inl          = v && v->t == VT_KW && v->kw == KW__webkit_inline_box;
    if (!inl && !(v && v->t == VT_KW && v->kw == KW__webkit_box))
        return;
    bool vertical    = cs->box_orient == 1 || cs->box_orient == 3;
    cs->flex_wrap    = 0;
    cs->flex_balance = false;
    if (cs->line_clamp && vertical) {
        cs->clamps  = true;
        cs->display = cs->orig_display = inl ? DISP_INLINE_BLOCK : DISP_FLOW_ROOT;
    } else if (vertical && !is_set(c, PROP_flex_direction))
        cs->flex_dir = 2;
}

/**
 * Adjust display, position and float to each other and to the parent.
 * @param c (Comp*)
 * @return (void)
 */
static void finish_box_type(Comp* c) {
    ComputedStyle* cs = c->cs;
    if (c->in->el && (c->in->pseudo < 0 || c->in->pseudo == PSEUDO_BACKDROP) &&
        c->in->el->state & EL_ON_TOP) {
        if (cs->position != POS_ABSOLUTE && cs->position != POS_FIXED)
            cs->position = POS_ABSOLUTE;
        if (cs->display == DISP_CONTENTS)
            cs->display = DISP_BLOCK;
    }
    bool out = cs->position == POS_ABSOLUTE || cs->position == POS_FIXED;
    if (out)
        cs->float_ = FLOAT_NONE;
    finish_old_box(c);
    if (c->in->el && c->in->pseudo < 0 && el_is(&c->in->el->n, T_noscript) &&
        c->in->el->n.doc->scripting)
        cs->display = DISP_NONE;
    if (c->in->parent && cs->display == DISP_INLINE &&
        !cs->writing_mode != !c->parent->writing_mode)
        cs->display = DISP_INLINE_BLOCK;
    if (c->in->blockify || cs->float_ || out)
        cs->display = blockified(cs->display);
    else if (c->in->parent &&
             (c->parent->display == DISP_RUBY || c->parent->display == DISP_RUBY_TEXT))
        cs->display = inlinified(cs->display);
}

/**
 * Take padding and border from a check box or radio button that the browser draws: resets for all
 * inputs would blow it up.
 * @param c (Comp*)
 * @return (void)
 */
static void finish_check(Comp* c) {
    ComputedStyle* cs = c->cs;
    if (!cs->appearance || !c->in->el || c->in->pseudo >= 0 || !el_is(&c->in->el->n, T_input))
        return;
    const Str t = el_get(c->in->el, A_type);
    if (!str_ieq(t, S("checkbox")) && !str_ieq(t, S("radio")))
        return;
    for (int i = 0; i < 4; i++) {
        cs->padding[i]  = (Len){.kind = LEN_PX};
        cs->border_s[i] = BS_NONE;
        cs->border_w[i] = 0;
    }
}

/**
 * Lengths that only an anchor could resolve are not set in boxes that have none: those in the flow.
 * @param cs (ComputedStyle*)
 * @return (void)
 */
static void finish_anchors(ComputedStyle* cs) {
    if (cs->position == POS_ABSOLUTE || cs->position == POS_FIXED)
        return;
    const ComputedStyle* dflt = style_initial();
    Len* const own[]          = {&cs->width,     &cs->height,   &cs->min_w,     &cs->min_h,
                                 &cs->max_w,     &cs->max_h,    &cs->inset[0],  &cs->inset[1],
                                 &cs->inset[2],  &cs->inset[3], &cs->margin[0], &cs->margin[1],
                                 &cs->margin[2], &cs->margin[3]};
    for (size_t i = 0; i < ARRAY_LEN(own); i++)
        if (own[i]->calc && calc_needs_anchor(own[i]->calc))
            *own[i] = *(const Len*)((const char*)dflt + ((char*)own[i] - (char*)cs));
}

/**
 * Apply the rules by which properties change each other, once all of them are computed.
 * @param c (Comp*)
 * @return (void)
 */
static void finish(Comp* c) {
    ComputedStyle* cs = c->cs;
    finish_wrapping(cs);
    finish_check(c);
    finish_anchors(cs);
    bool sx = cs->overflow_x != OVF_VISIBLE && cs->overflow_x != OVF_CLIP,
         sy = cs->overflow_y != OVF_VISIBLE && cs->overflow_y != OVF_CLIP;
    if (sx && cs->overflow_y == OVF_VISIBLE)
        cs->overflow_y = OVF_AUTO;
    if (sy && cs->overflow_x == OVF_VISIBLE)
        cs->overflow_x = OVF_AUTO;
    for (int i = 0; i < 4; i++)
        if (cs->border_s[i] <= BS_HIDDEN)
            cs->border_w[i] = 0;
    if (cs->col_rule_s <= BS_HIDDEN)
        cs->col_rule_w = 0;
    bool rtl = cs->direction == 1;
    if (cs->float_ > FLOAT_RIGHT)
        cs->float_ = (cs->float_ == 3) != rtl ? FLOAT_LEFT : FLOAT_RIGHT;
    if (cs->clear > 3)
        cs->clear = (cs->clear == 4) != rtl ? 1 : 2;
    finish_text_align(c);
    if (is_set(c, PROP_continue_) && !cs->line_clamp && style_text(cs, PROP_continue_).n &&
        !str_eq(style_text(cs, PROP_continue_), S("normal")))
        cs->line_clamp = -1;
    finish_box_type(c);
}

/**
 * Shadows that came from the parent, in the colour of this element.
 * @param c (Comp*)
 * @param prop (int)
 * @param list (const Shadow**)
 * @param n (int)
 * @return (void)
 */
static void recolour(Comp* c, int prop, const Shadow** list, int n) {
    bool any = false;
    for (int i = 0; i < n; i++)
        any |= (*list)[i].current && memcmp(&(*list)[i].c, &c->cs->color, sizeof(Color));
    if (!any)
        return;
    Shadow* s = arena_array(arena_for(c, prop), Shadow, n);
    memcpy(s, *list, sizeof *s * (size_t)n);
    for (int i = 0; i < n; i++)
        if (s[i].current)
            s[i].c = c->cs->color;
    *list = s;
}

/**
 * Allocate a style with the inherited values of a parent, the others initial.
 * @param parent (const ComputedStyle*)
 * @return (ComputedStyle*)
 */
static ComputedStyle* style_begin(const ComputedStyle* parent) {
    const ComputedStyle* init = style_initial();
    ComputedStyle* cs         = style_pool_get();
    memcpy(cs, init, sizeof *cs);
    StylePriv* priv = xcalloc(1, sizeof *priv);
    arena_start(&priv->a, 480);
    cs->priv = priv;
    cs->refs = 1;
    if (parent)
        inherit_from(cs, parent);
    priv->inh = cs_priv(parent ? parent : init)->inh;
    priv->inh->refs++;
    return cs;
}

/**
 * Compute color-scheme and whether the element uses the dark one of its schemes.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_scheme(Comp* c) {
    static const u16 k[] = {KW_light, KW_dark};
    ComputedStyle* cs    = c->cs;
    const Val* v;
    Src s = is_set(c, PROP_color_scheme) ? source(c, PROP_color_scheme, &v) : SRC_INHERIT;
    if (s != SRC_INHERIT)
        cs->color_scheme = 0;
    if (s == SRC_VALUE) {
        for (u32 i = 0; v->t == VT_SEQ && i < v->v[0]->n; i++)
            for (int j = 0; j < 2; j++)
                if (val_kw(v->v[0]->v[i], k[j]))
                    cs->color_scheme |= (u8)(1 << j);
        keep_text(c, PROP_color_scheme, v);
    }
    const MediaEnv* me = c->in->se ? engine_env(c->in->se) : NULL;
    u8 scheme          = cs->color_scheme || !me ? cs->color_scheme : me->page_scheme;
    c->cx.dark         = scheme == 2 || (scheme == 3 && me && me->dark);
    cs->dark           = c->cx.dark;
}

/**
 * Compute color, where currentcolor is the parent's, then the initial colours that follow it.
 * @param c (Comp*)
 * @return (void)
 */
static void compute_text_color(Comp* c) {
    ComputedStyle* cs = c->cs;
    const Val* v;
    c->cx.current = color_from_srgb(c->parent->color);
    if (is_set(c, PROP_color)) {
        Src s = source(c, PROP_color, &v);
        if (s == SRC_INITIAL)
            v = css_initial_val[PROP_color];
        if (s != SRC_INHERIT)
            cs->color = colp(c, PROP_color, v);
    } else if (!c->in->parent)
        cs->color = colv(c, css_initial_val[PROP_color]);
    c->cx.current = color_from_srgb(cs->color);
    for (int i = 0; i < 4; i++)
        cs->border_c[i] = cs->color;
    cs->outline_c = cs->deco_color = cs->col_rule_c = cs->color;
}

/**
 * Apply all set properties that have no code of their own in style_compute(), in id order.
 * @param c (Comp*)
 * @return (void)
 */
static void apply_rest(Comp* c) {
    for (size_t w = 0; w < (PROP_FIRST_LOGICAL + 63) / 64; w++)
        for (u64 m = c->in->set[w]; m; m &= m - 1) {
            int p = (int)(w * 64) + __builtin_ctzll(m);
            if (p <= PROP_color || p >= PROP_FIRST_LOGICAL)
                continue;
            if (css_props[p].kind == PK_CUSTOM &&
                ((p >= PROP_background_image && p <= PROP_background_blend_mode) ||
                 (p >= PROP_mask_image && p <= PROP_mask_composite) ||
                 (p >= PROP_transition_property && p <= PROP_animation_composition) ||
                 p == PROP_font_feature_settings))
                continue;
            apply(c, p);
        }
}

/**
 * Compute a style from winning declarations; the caller owns a reference to it.
 * @param in (const ComputeIn*)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_compute(const ComputeIn* in) {
    const ComputedStyle* parent = in->parent ? in->parent : style_initial();
    ComputedStyle* cs           = style_begin(in->parent);
    StylePriv* priv             = cs_priv(cs);
    Comp* c                     = &(Comp){.in = in, .cs = cs, .priv = priv, .parent = parent};
    VarSet* pv                  = in->parent ? cs_priv(parent)->vars : NULL;
    c->ue                       = (UnitEnv){.se        = in->se,
                                            .el        = in->el,
                                            .self      = in->pseudo >= 0,
                                            .font      = parent,
                                            .root      = in->root,
                                            .root_size = 16,
                                            .uses      = &priv->uses};
    c->env                      = unit_env(&c->ue);
    c->cx.env                   = &c->env;
    c->cx.current               = color_from_srgb(parent->color);
    priv->vars =
        vars_compute(in->se, in->el, pv, in->customs, in->ncustoms, &priv->uses, &c->env, &c->cx);
    cs->vars = (const Map*)priv->vars;
    c->sx    = (SubstCtx){.vars   = priv->vars,
                          .parent = pv,
                          .el     = in->el,
                          .se     = in->se,
                          .uses   = &priv->uses,
                          .env    = &c->env,
                          .cx     = &c->cx};

    static const u16 flow[] = {PROP_direction, PROP_writing_mode, PROP_text_orientation};
    for (size_t i = 0; i < ARRAY_LEN(flow); i++)
        if (is_set(c, flow[i]))
            apply(c, flow[i]);
    c->ue.wm = cs->writing_mode;
    c->ue.upright =
        cs->writing_mode && str_ieq(style_text(cs, PROP_text_orientation), S("upright"));
    compute_scheme(c);
    if (in->el && in->pseudo < 0) {
        const Attr* lang = el_attr_ns(in->el, ATOM("http://www.w3.org/XML/1998/namespace"), A_lang);
        if (!lang)
            lang = el_attr(in->el, A_lang);
        if (lang)
            cs->lang = atom_lower(lang->value);
    }
    compute_zoom(c);
    compute_font(c);
    if (!in->root)
        c->ue.root_size = cs->font_size;
    compute_text_color(c);
    vars_compute_registered(in->se, &priv->vars, pv, in->customs, in->ncustoms, &c->env, &c->cx);
    cs->vars   = (const Map*)priv->vars;
    c->sx.vars = priv->vars;
    if (cs->zoom != 1) {
        for (int i = 0; i < 4; i++)
            cs->border_w[i] *= cs->zoom;
        cs->outline_w *= cs->zoom;
        cs->col_rule_w *= cs->zoom;
    }
    apply_rest(c);
    if (cs->ntext_shadow)
        recolour(c, PROP_text_shadow, &cs->text_shadow, cs->ntext_shadow);
    if (cs->nbox_shadow)
        recolour(c, PROP_box_shadow, &cs->box_shadow, cs->nbox_shadow);
    compute_features(c);
    compute_layers(c, bg_props, 9, &cs->bg, &cs->nbg, priv->bg_len, parent->bg,
                   cs_priv(parent)->bg_len);
    compute_layers(c, mask_props, 7, &cs->mask, &cs->nmask, priv->mask_len, parent->mask,
                   cs_priv(parent)->mask_len);
    compute_transitions(c);
    compute_animations(c);
    finish(c);
    arena_free(&c->tmp);
    return cs;
}

/**
 * Make the style of an anonymous box: inherited values and the given display.
 * @param parent (const ComputedStyle*)
 * @param d (Display)
 * @return (ComputedStyle*)
 */
ComputedStyle* style_anonymous(const ComputedStyle* parent, Display d) {
    static const u64 none[(PROP_LONGHANDS + 63) / 64];
    ComputeIn in      = {.parent = parent, .root = parent, .set = none, .pseudo = -1};
    ComputedStyle* cs = style_compute(&in);
    cs->display = cs->orig_display = (u8)d;
    cs->dark                       = parent && parent->dark;
    return cs;
}

/**
 * Take font-size-adjust into the description of a font.
 * @param cs (const ComputedStyle*)
 * @param o (FontDesc*)
 * @return (void)
 */
static void size_adjust_of(const ComputedStyle* cs, FontDesc* o) {
    static const char* const by[] = {[FONT_BY_CAP]       = "cap-height ",
                                     [FONT_BY_CH]        = "ch-width ",
                                     [FONT_BY_IC_WIDTH]  = "ic-width ",
                                     [FONT_BY_IC_HEIGHT] = "ic-height "};
    Str s                         = style_text(cs, PROP_font_size_adjust);
    int kind                      = FONT_BY_EX;
    if (str_eq(s, S("none")))
        return;
    for (int i = FONT_BY_CAP; i <= FONT_BY_IC_HEIGHT; i++)
        if (str_starts(s, str_c(by[i]))) {
            kind = i;
            s    = str_sub(s, strlen(by[i]), s.n);
        }
    const bool own = str_eq(s, S("from-font"));
    if (!s.n || !(own || ch_digit(s.p[0]) || s.p[0] == '.'))
        return;
    o->adjust_by = (u8)kind;
    o->adjust    = own ? -1 : MIN(strtof(s.p, NULL), 100);
}

/**
 * Describe the font a style asks for; the pointers are borrowed from the style.
 * @param cs (const ComputedStyle*)
 * @param o (FontDesc*)
 * @return (void)
 */
void font_desc_of(const ComputedStyle* cs, FontDesc* o) {
    *o = (FontDesc){.families     = cs->families,
                    .nfamilies    = cs->nfamilies,
                    .size         = cs->font_size,
                    .weight       = cs->font_weight,
                    .stretch      = cs->font_stretch,
                    .style        = cs->font_style,
                    .lang         = cs->lang,
                    .vars         = cs->font_vars,
                    .nvars        = cs->nfont_vars,
                    .plain_size   = str_eq(style_text(cs, PROP_font_optical_sizing), S("none")),
                    .no_synthesis = cs->font_synthesis & 3};
    size_adjust_of(cs, o);
}

/**
 * Whether the layers are the same bit for bit.
 * @param a (const BgLayer*)
 * @param b (const BgLayer*)
 * @param n (int) layers to look at
 * @return (bool) false may also mean "cannot tell": the caller then compares texts
 */
static bool layers_same(const BgLayer* a, const BgLayer* b, int n) {
    if (!a || !b)
        return false;
    for (int i = 0; i < n; i++) {
        BgLayer x = a[i], y = b[i];
        if (x.img.nstops != y.img.nstops || !str_eq(x.img.url, y.img.url))
            return false;
        if (x.img.nstops &&
            memcmp(x.img.stops, y.img.stops, (size_t)x.img.nstops * sizeof *x.img.stops))
            return false;
        if (x.img.space != y.img.space || x.img.hue != y.img.hue || !x.img.abs != !y.img.abs ||
            (x.img.abs && memcmp(x.img.abs, y.img.abs, (size_t)x.img.nstops * sizeof *x.img.abs)))
            return false;
        x.img.stops  = y.img.stops;
        x.img.abs    = y.img.abs;
        x.img.url    = y.img.url;
        x.img.res    = y.img.res;
        x.img.vector = y.img.vector;
        if (memcmp(&x, &y, sizeof x))
            return false;
    }
    return true;
}

/**
 * Report whether two styles share the list a property is kept in, or name the same fonts.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param prop (int)
 * @return (bool) false also when only the text of the property can tell
 */
static bool list_same(const ComputedStyle* a, const ComputedStyle* b, int prop) {
    if (prop >= PROP_transition_property && prop <= PROP_transition_behavior)
        return a->transitions == b->transitions;
    if (prop >= PROP_animation_name && prop <= PROP_animation_composition)
        return a->animations == b->animations;
    return prop == PROP_font_family && a->nfamilies == b->nfamilies && !style_text_of(a, prop) &&
           !style_text_of(b, prop) &&
           (!a->nfamilies || a->families == b->families ||
            !memcmp(a->families, b->families, (size_t)a->nfamilies * sizeof *a->families));
}

/**
 * Report whether a property that leads elsewhere says the same in both styles, by its text.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param prop (int)
 * @return (bool)
 */
static bool written_same(const ComputedStyle* a, const ComputedStyle* b, int prop) {
    if (prop == PROP_transform)
        return style_transform_same(a, b);
    Buf x = {0}, y = {0};
    style_put_prop(a, prop, NULL, &x);
    style_put_prop(b, prop, NULL, &y);
    const bool same = str_eq(buf_str(&x), buf_str(&y));
    buf_free(&x);
    buf_free(&y);
    return same;
}

/**
 * Report whether a property has the same computed value in both styles.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param prop (int)
 * @return (bool)
 */
bool style_prop_eq(const ComputedStyle* a, const ComputedStyle* b, int prop) {
    const PropDef* d = &css_props[prop];
    bool same        = true;
    for (int i = 0; i < 4 && d->f[i].size && same; i++)
        same = !memcmp((const char*)a + d->f[i].off, (const char*)b + d->f[i].off, d->f[i].size);
    if (prop == PROP_font_synthesis_weight || prop == PROP_font_synthesis_style)
        same = !((a->font_synthesis ^ b->font_synthesis) &
                 (prop == PROP_font_synthesis_weight ? 1 : 2));
    if (prop >= PROP_background_image && prop <= PROP_background_blend_mode) {
        if (a->bg == b->bg)
            return true;
        same  = false;
        int i = prop - PROP_background_image;
        int n = cs_priv(a)->bg_len[i];
        if (n == cs_priv(b)->bg_len[i] && !style_text_of(a, prop) && !style_text_of(b, prop) &&
            a->nbg == b->nbg && layers_same(a->bg, b->bg, MAX(n, a->nbg)))
            return true;
    } else if (prop >= PROP_mask_image && prop <= PROP_mask_composite) {
        if (a->mask == b->mask)
            return true;
        same = false;
    } else if (list_same(a, b, prop))
        return true;
    else if ((prop >= PROP_transition_property && prop <= PROP_transition_behavior) ||
             (prop >= PROP_animation_name && prop <= PROP_animation_composition))
        same = false;
    if (d->kind == PK_TEXT)
        return str_eq(style_text(a, prop), style_text(b, prop));
    if (same) {
        const PropText *x = style_text_of(a, prop), *y = style_text_of(b, prop);
        return x == y || (x && y && str_eq(x->text, y->text));
    }
    bool ptr = d->flags & PI_POINTER;
    if (d->kind == PK_LEN) {
        const Len *x = (const void*)((const char*)a + d->f[0].off),
                  *y = (const void*)((const char*)b + d->f[0].off);
        ptr          = x->calc && y->calc;
    }
    if (!ptr && d->kind != PK_CUSTOM)
        return false;
    if (!ptr)
        for (int i = 0; i < 4 && d->f[i].size; i++)
            if (d->f[i].size == sizeof(Len))
                ptr = true;
    if (!ptr)
        return false;
    return written_same(a, b, prop);
}

enum { CS_WORDS = (offsetof(ComputedStyle, box_orient) + 8) / 8, WORD_PROPS = 16 };

static struct {
    u16 p[WORD_PROPS];
    u8 n;
    u64 mask;
} word_props[CS_WORDS];

/**
 * Return the property whose field entry in css_props covers this one.
 * @param p (int)
 * @return (int)
 */
static int fields_of(int p) {
    if (p >= PROP_background_image && p <= PROP_background_blend_mode)
        return PROP_background_image;
    if (p >= PROP_mask_image && p <= PROP_mask_composite)
        return PROP_mask_image;
    if (p >= PROP_transition_property && p <= PROP_transition_behavior)
        return PROP_transition_property;
    if (p >= PROP_animation_name && p <= PROP_animation_composition)
        return PROP_animation_name;
    if (p == PROP_font_synthesis_weight || p == PROP_font_synthesis_style)
        return PROP_font_synthesis_small_caps;
    return p;
}

/**
 * Index the properties by the 64-bit words of ComputedStyle they live in.
 * @return (void)
 */
static void init_word_props(void) {
    for (int p = 0; p < PROP_FIRST_LOGICAL; p++)
        for (int i = 0; i < 4 && css_props[fields_of(p)].f[i].size; i++) {
            const PropDef* d = &css_props[fields_of(p)];
            size_t at = d->f[i].off, end = at + d->f[i].size;
            for (size_t w = at / 8; w * 8 < end && w < CS_WORDS; w++) {
                for (size_t k = MAX(at, w * 8); k < MIN(end, w * 8 + 8); k++)
                    ((u8*)&word_props[w].mask)[k % 8] = 0xFF;
                if (word_props[w].n && word_props[w].p[word_props[w].n - 1] == p)
                    continue;
                if (word_props[w].n == WORD_PROPS)
                    panic("css: too many properties share a word");
                word_props[w].p[word_props[w].n++] = (u16)p;
            }
        }
}

enum { WORDS_STEP = 8 };

/**
 * Return the first word from w on that is in a group of WORDS_STEP where two styles differ.
 * @param x (const u64*)
 * @param y (const u64*)
 * @param w (size_t)
 * @return (size_t) CS_WORDS or more when there is none
 */
static size_t next_change(const u64* x, const u64* y, size_t w) {
    for (; w % WORDS_STEP == 0 && w + WORDS_STEP <= CS_WORDS; w += WORDS_STEP) {
        u64 d = 0;
        for (size_t i = 0; i < WORDS_STEP; i++)
            d |= x[w + i] ^ y[w + i];
        if (d)
            break;
    }
    return w;
}

/**
 * Mark the longhands that may differ between two styles, by comparing whole words.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param look (u64[(PROP_FIRST_LOGICAL+63)/64])
 * @return (void)
 */
void style_changed(const ComputedStyle* a, const ComputedStyle* b,
                   u64 look[(PROP_FIRST_LOGICAL + 63) / 64]) {
    static bool ready;
    if (!ready) {
        init_word_props();
        ready = true;
    }
#define LOOK(p) (look[(p) / 64] |= 1ull << ((p) % 64))
    const u64 *x = (const void*)a, *y = (const void*)b;
    _Static_assert(offsetof(ComputedStyle, display) == 4, "refs is the low half of the first word");
    for (size_t w = 0; (w = next_change(x, y, w)) < CS_WORDS; w++)
        if (w ? x[w] != y[w] : x[w] >> 32 != y[w] >> 32)
            for (int i = 0; i < word_props[w].n; i++)
                LOOK(word_props[w].p[i]);
    for (int i = 0; i < 2; i++)
        for (const PropText* t = cs_priv(i ? b : a)->texts; t; t = t->next)
            LOOK(t->prop);
    if (cs_priv(a)->inh != cs_priv(b)->inh)
        for (int i = 0; i < 2; i++)
            for (const InhData* h = cs_priv(i ? b : a)->inh; h; h = h->base)
                for (const PropText* t = h->texts; t; t = t->next)
                    LOOK(t->prop);
#undef LOOK
}

/**
 * Report whether two styles differ in a field that no property covers, custom properties aside.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @return (bool)
 */
static bool differ_beside(const ComputedStyle* a, const ComputedStyle* b) {
    const u64 *x = (const void*)a, *y = (const void*)b;
    for (size_t w = 1; (w = next_change(x, y, w)) < CS_WORDS; w++)
        if ((x[w] ^ y[w]) & ~word_props[w].mask && w != offsetof(ComputedStyle, priv) / 8 &&
            w != offsetof(ComputedStyle, vars) / 8)
            return true;
    return a->orig_display != b->orig_display ||
           memcmp(x + CS_WORDS, y + CS_WORDS, sizeof *a - CS_WORDS * 8);
}

/**
 * Report whether a box of this style contains positioned descendants whatever its position.
 * @param a (const ComputedStyle*)
 * @return (bool)
 */
static bool contains_positioned(const ComputedStyle* a) {
    return a->motion || a->ntransform || a->nfilter || a->perspective.kind != LEN_NONE ||
           a->indiv_transform[0] || a->indiv_transform[1] || a->indiv_transform[2] ||
           a->will_change & 8 || a->contain & 20;
}

/**
 * Tell whether two styles agree in everything but the longhands props.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param props (const u16*)
 * @param n (int)
 * @return (bool)
 */
bool style_same_but(const ComputedStyle* a, const ComputedStyle* b, const u16* props, int n) {
    u64 look[(PROP_FIRST_LOGICAL + 63) / 64] = {0};
    if (a->lang != b->lang)
        return false;
    style_changed(a, b, look);
    for (int i = 0; i < n; i++)
        look[props[i] / 64] &= ~(1ull << props[i] % 64);
    for (size_t w = 0; w < ARRAY_LEN(look); w++)
        for (u64 m = look[w]; m; m &= m - 1)
            if (!style_prop_eq(a, b, (int)(w * 64) + __builtin_ctzll(m)))
                return false;
    return true;
}

/**
 * Return the DAMAGE_* bits of a style change; tells whether an inherited value changed.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param inherited (bool*)
 * @param moved (u64*) gets the prop_bit() of all that may have changed
 * @return (int)
 */
int style_diff(const ComputedStyle* a, const ComputedStyle* b, bool* inherited, u64* moved) {
    int dmg = 0;
    *moved  = 0;
    if (inherited)
        *inherited = false;
    if (a == b)
        return 0;
    if (a->lang != b->lang) {
        dmg |= DAMAGE_LAYOUT;
        if (inherited)
            *inherited = true;
    }
    u64 look[(PROP_FIRST_LOGICAL + 63) / 64] = {0};
    style_changed(a, b, look);
    if (a->zoom != b->zoom || differ_beside(a, b))
        *moved = ANY_PROP;
    for (size_t w = 0; w < ARRAY_LEN(look); w++)
        for (u64 m = look[w]; m; m &= m - 1) {
            int p            = (int)(w * 64) + __builtin_ctzll(m);
            const PropDef* d = &css_props[p];

            bool known = (*moved & prop_bit(p) || d->flags & PI_POINTER) &&
                         (dmg & d->damage) == d->damage &&
                         !(inherited && !*inherited && (d->flags & PI_INHERITED));
            if (!known && style_prop_eq(a, b, p))
                continue;
            *moved |= prop_bit(p);
            dmg |= d->damage;
            if (inherited && (d->flags & PI_INHERITED))
                *inherited = true;
        }
    const StylePriv *p = cs_priv(a), *q = cs_priv(b);
    if (inherited && !*inherited &&
        (p->kw_size != q->kw_size || p->fixed_size != q->fixed_size ||
         !varset_eq(p->vars, q->vars)))
        *inherited = true;
    return contains_positioned(a) != contains_positioned(b) ? dmg | DAMAGE_LAYOUT : dmg;
}

/**
 * Report whether a style can stand for a newer one, saying the same about everything and depending
 * on no less.
 * @param a (const ComputedStyle*)
 * @param b (const ComputedStyle*)
 * @param compared (bool): style_diff() has found no property that differs
 * @return (bool) false when that is not certain
 */
bool style_same(const ComputedStyle* a, const ComputedStyle* b, bool compared) {
    const StylePriv *p = cs_priv(a), *q = cs_priv(b);
    if (a->lang != b->lang || q->uses & ~p->uses || (p->uses ^ q->uses) & SU_BLOCKIFIED ||
        q->inherits & ~p->inherits || p->pseudos != q->pseudos || p->kw_size != q->kw_size ||
        p->fixed_size != q->fixed_size || !varset_eq(p->vars, q->vars))
        return false;
    if (compared)
        return true;
    u64 look[(PROP_FIRST_LOGICAL + 63) / 64] = {0};
    style_changed(a, b, look);
    if (differ_beside(a, b))
        return false;
    for (size_t w = 0; w < ARRAY_LEN(look); w++)
        for (u64 m = look[w]; m; m &= m - 1)
            if (!style_prop_eq(a, b, (int)(w * 64) + __builtin_ctzll(m)))
                return false;
    return true;
}

/**
 * Look up a custom property or a registered initial value; false when it has none.
 * @param se (StyleEngine*)
 * @param cs (const ComputedStyle*)
 * @param name (Str)
 * @param out (Str*)
 * @return (bool)
 */
bool style_var(StyleEngine* se, const ComputedStyle* cs, Str name, Str* out) {
    Atom a          = atom_find(name);
    const VarEnt* e = a ? varset_find(cs_priv(cs)->vars, a) : NULL;
    const VarVal* v = e ? e->v : NULL;
    if (!e && a && se) {
        const PropReg* r = engine_registered(se, a);
        if (r)
            v = r->initial_text;
    }
    if (!v)
        return false;
    *out = v->text;
    return true;
}
