#include "internal.h"

typedef enum {
    OP_NONE,
    OP_SAVE,
    OP_RESTORE,
    OP_CLIP_PX,
    OP_CLIP_PATH,
    OP_PUSH,
    OP_POP,
    OP_CLEAR,
    OP_RECT,
    OP_PATH,
    OP_IMAGE,
    OP_SHADOW,
    OP_GLYPHS,
    OP_BACKDROP
} OpKind;

typedef struct Op {
    OpKind kind;
    IRect box, cover;
    const void* d;
} Op;

typedef struct Ink {
    Mat ctm;
    f32 alpha;
    Blend blend;
} Ink;

typedef struct PushOp {
    Ink ink;
    Rect bounds;
    f32 opacity;
    Blend blend;
    const Filter* f;
    int nf;
} PushOp;

typedef struct PopOp {
    const Surface* mask;
    Rect dst;
    bool luminance;
} PopOp;

typedef struct PathOp {
    Ink ink;
    Path path;
    Mat m;
    bool evenodd;
    Paint paint;
} PathOp;

typedef struct RectOp {
    Ink ink;
    Rect r;
    Paint paint;
} RectOp;

typedef struct ImageOp {
    Ink ink;
    const Surface* img;
    Rect src, dst;
    bool smooth;
} ImageOp;

typedef struct ShadowOp {
    Ink ink;
    ShadowArgs a;
    Path shape, hole;
    SharedMask* shared;
} ShadowOp;

typedef struct GlyphOp {
    Ink ink;
    const GlyphRef* v;
    size_t n;
    Paint paint;
} GlyphOp;

typedef struct BackdropOp {
    Ink ink;
    const Surface* s;
    IRect box, held;
    const Filter* f;
    int n;
} BackdropOp;

struct Recorder {
    Surface* target;
    IRect part;
    Arena mem;
    VEC(Op) ops;
    VEC(Surface*) held;
    size_t weight;
    Canvas** bands;
    int nbands, rows, most;
    bool loose;
    bool fluid;
    VEC(State) states;
};

enum { MIN_PIXELS = 65536, MIN_ROWS = 64, BANDS_PER_THREAD = 2, MAX_WEIGHT = 64 << 20 };

static _Thread_local bool recording;
static _Thread_local Canvas* lent;

/**
 * Return the device pixels that band i paints.
 * @param r (const Recorder*)
 * @param i (int)
 * @return (IRect)
 */
static IRect band_rect(const Recorder* r, int i) {
    const IRect all = r->part;
    const i32 y     = all.y0 + i * r->rows;
    return (IRect){all.x0, y, all.x1, MIN(y + r->rows, all.y1)};
}

/**
 * Set the state an operation was recorded with.
 * @param c (Canvas*)
 * @param ink (const Ink*)
 * @return (void)
 */
static void use_ink(Canvas* c, const Ink* ink) {
    State* s = cv_state(c);
    s->ctm   = ink->ctm;
    s->alpha = ink->alpha;
    s->blend = ink->blend;
}

/**
 * Carry out an operation that changes the states or layers of a band.
 * @param c (Canvas*)
 * @param op (const Op*)
 * @return (void)
 */
static void play_state(Canvas* c, const Op* op) {
    switch (op->kind) {
    case OP_SAVE:
        canvas_save(c);
        break;
    case OP_RESTORE:
        canvas_restore(c);
        break;
    case OP_CLIP_PX:
        cv_state(c)->clip  = ir_and(cv_state(c)->clip, op->box);
        cv_state(c)->whole = *(const IRect*)op->d;
        break;
    case OP_CLIP_PATH: {
        const PathOp* d = op->d;
        cv_clip_path(c, &d->path, d->m, d->evenodd, false);
        break;
    }
    case OP_PUSH: {
        const PushOp* d = op->d;
        use_ink(c, &d->ink);
        canvas_push_layer(c, d->bounds, d->opacity, d->blend, d->f, d->nf);
        break;
    }
    case OP_POP: {
        const PopOp* d = op->d;
        canvas_pop_layer_masked(c, d->mask, d->dst, d->luminance);
        break;
    }
    default:
        break;
    }
}

/**
 * Carry out an operation that draws.
 * @param c (Canvas*)
 * @param op (const Op*)
 * @return (void)
 */
static void play_drawing(Canvas* c, const Op* op) {
    use_ink(c, op->d);
    switch (op->kind) {
    case OP_CLEAR:
        canvas_clear(c, ((const RectOp*)op->d)->paint.color);
        break;
    case OP_RECT: {
        const RectOp* d = op->d;
        canvas_fill_rect(c, d->r, &d->paint);
        break;
    }
    case OP_PATH: {
        const PathOp* d = op->d;
        cv_fill_path(c, &d->path, d->m, d->evenodd, &d->paint);
        break;
    }
    case OP_IMAGE: {
        const ImageOp* d = op->d;
        canvas_draw_image(c, d->img, d->src, d->dst, d->smooth);
        break;
    }
    case OP_SHADOW: {
        const ShadowOp* d = op->d;
        const Path* hole  = d->a.hole ? &d->hole : NULL;
        c->shared         = d->shared;
        if (d->a.shape)
            canvas_draw_path_shadow(c, &d->shape, d->a.sigma, d->a.col, hole, d->a.inset);
        else
            canvas_draw_shadow(c, d->a.r, d->a.radii, d->a.sigma, d->a.col, hole, d->a.inset);
        break;
    }
    case OP_GLYPHS: {
        const GlyphOp* d = op->d;
        glyph_refs_draw(c, d->v, d->n, op->box, &d->paint);
        break;
    }
    case OP_BACKDROP: {
        const BackdropOp* d = op->d;
        backdrop_draw(c, d->s, d->held.x0, d->held.y0, d->box, d->f, d->n);
        break;
    }
    default:
        break;
    }
    c->shared = NULL;
}

/**
 * Play the noted operations on band i.
 * @param ctx (void*)
 * @param i (int)
 * @return (void)
 */
static void play_band(void* ctx, int i) {
    const Recorder* r = ctx;
    const IRect me    = band_rect(r, i);
    Canvas* c         = r->bands[i];
    const Op* ops     = r->ops.p;
    size_t first      = r->ops.n;
    while (first > 0 && !(ops[first - 1].cover.y0 <= me.y0 && ops[first - 1].cover.y1 >= me.y1 &&
                          ops[first - 1].cover.x0 <= me.x0 && ops[first - 1].cover.x1 >= me.x1))
        first--;
    for (size_t k = 0; k < r->ops.n; k++) {
        const Op* op = &ops[k];
        if (op->kind < OP_CLEAR)
            play_state(c, op);
        else if (k + 1 >= first && !ir_empty(ir_and(op->box, cv_state(c)->clip)))
            play_drawing(c, op);
    }
}

/**
 * Return how many pixels a rect holds.
 * @param r (IRect)
 * @return (i64)
 */
static i64 pixels(IRect r) { return ir_empty(r) ? 0 : (i64)(r.x1 - r.x0) * (r.y1 - r.y0); }

/**
 * Return how many pixels n bands filter together.
 * @param r (const Recorder*)
 * @param n (int)
 * @return (i64)
 */
static i64 filtered(const Recorder* r, int n) {
    const int rows = (r->part.y1 - r->part.y0 + n - 1) / n;
    i64 sum        = 0;
    for (size_t i = 0; i < r->ops.n; i++) {
        const Op* op = &r->ops.p[i];
        IRect a      = op->box;
        int ox = 0, oy = 0;
        if (op->kind == OP_PUSH) {
            const PushOp* d = op->d;
            filter_outset(d->f, d->nf, d->ink.ctm, &ox, &oy);
        } else if (op->kind == OP_BACKDROP) {
            const BackdropOp* d = op->d;
            a                   = d->held;
            filter_outset(d->f, d->n, d->ink.ctm, &ox, &oy);
        }
        for (int y = r->part.y0; oy > 0 && y < r->part.y1; y += rows)
            if (y < a.y1 && y + rows > a.y0)
                sum += ((i64)MIN(a.y1, y + rows + oy) - MAX(a.y0, y - oy)) * (a.x1 - a.x0);
    }
    return sum;
}

/**
 * Return how many bands to play the operations in: fewer when filters that reach far would undo the
 * gain.
 * @param r (const Recorder*)
 * @return (int)
 */
static int bands_for(const Recorder* r) {
    const i64 least = filtered(r, 1), more = least + pixels(r->part) / 8;
    int n = r->most;
    while (n > 1 && filtered(r, n) - least > more)
        n /= 2;
    return n < 2 ? 1 : n;
}

/**
 * Free the canvases of the bands.
 * @param r (Recorder*)
 * @return (void)
 */
static void free_bands(Recorder* r) {
    for (int i = 0; r->bands && i < r->nbands; i++)
        canvas_free(r->bands[i]);
    free(r->bands);
    r->bands = NULL;
}

/**
 * Create canvases for n bands, with the states that the operations begin with.
 * @param whole (const Canvas*)
 * @param n (int)
 * @return (void)
 */
static void cut_bands(const Canvas* whole, int n) {
    Recorder* r = whole->rec;
    free_bands(r);
    r->nbands = n;
    r->rows   = (r->part.y1 - r->part.y0 + n - 1) / n;
    r->bands  = xcalloc((size_t)n, sizeof(Canvas*));
    for (int i = 0; i < n; i++) {
        Canvas* c   = canvas_new(r->target);
        r->bands[i] = c;
        c->ax       = whole->ax;
        c->ay       = whole->ay;
        c->states.n = 0;
        for (size_t k = 0; k < r->states.n; k++) {
            State s = r->states.p[k];
            s.clip  = ir_and(s.clip, band_rect(r, i));
            s.tone  = TONE_NONE;
            vec_push(&c->states, s);
        }
    }
}

/**
 * Tell whether no layer is open and no clip soft where operations are to begin, and keep the states
 * if so.
 * @param c (Canvas*)
 * @return (bool)
 */
static bool begin_loose(Canvas* c) {
    Recorder* r = c->rec;
    if (c->layers.n > 1 || cv_state(c)->soft)
        return false;
    r->states.n = 0;
    for (size_t i = 0; i < c->states.n; i++)
        vec_push(&r->states, c->states.p[i]);
    return true;
}

/**
 * Paint what was noted so far and let go of all that it needed.
 * @param c (Canvas*)
 * @return (void)
 */
static void play_all(Canvas* c) {
    Recorder* r       = c->rec;
    Canvas* const was = lent;
    lent              = NULL;
    if (r->loose && (r->ops.n || !r->bands)) {
        const int n = bands_for(r);
        if (!r->bands || n != r->nbands)
            cut_bands(c, n);
    }
    if (r->ops.n)
        par_run(r->nbands, play_band, r);
    for (size_t i = 0; i < r->ops.n; i++)
        if (r->ops.p[i].kind == OP_SHADOW)
            free(((const ShadowOp*)r->ops.p[i].d)->shared->a.p);
    r->ops.n  = 0;
    r->weight = 0;
    arena_free(&r->mem);
    for (size_t i = 0; i < r->held.n; i++) {
        Surface* s       = r->held.p[i];
        const bool freed = s->held == HELD_FREED;
        s->held          = 0;
        if (freed)
            surface_free(s);
    }
    r->held.n = 0;
    for (size_t i = 0; i < c->states.n; i++)
        c->states.p[i].op = -1;
    for (size_t i = 0; i < c->layers.n; i++)
        c->layers.p[i].op = -1;
    r->loose = begin_loose(c);
    r->fluid = false;
    lent     = was;
    glyph_hold(-1);
    glyph_hold(1);
}

/**
 * Make a canvas note what is drawn.
 * @param c (Canvas*)
 * @param target (Surface*)
 * @param part (IRect) all of it that may change
 * @return (void)
 */
static void rec_begin(Canvas* c, Surface* target, IRect part) {
    recording         = true;
    Recorder* r       = xcalloc(1, sizeof *r);
    r->target         = target;
    r->part           = part;
    r->most           = CLAMP((part.y1 - part.y0) / MIN_ROWS, 1, par_width() * BANDS_PER_THREAD);
    c->rec            = r;
    c->layers.p[0].s  = NULL;
    c->layers.p[0].op = -1;
    for (size_t i = 0; i < c->states.n; i++)
        c->states.p[i].op = -1;
    r->loose = begin_loose(c);
    glyph_hold(1);
}

/**
 * Create a canvas that paints into a large target on several threads; a small one gets a plain
 * canvas, and so does one that is begun while another records.
 * @param target (Surface*)
 * @return (Canvas*)
 */
Canvas* canvas_new_recorded(Surface* target) {
    return canvas_new_recorded_part(
        target, (Rect){0, 0, target ? (f32)target->w : 0, target ? (f32)target->h : 0});
}

/**
 * Create a canvas that paints on several threads and only inside r, where that is large.
 * @param target (Surface*)
 * @param part (Rect)
 * @return (Canvas*)
 */
Canvas* canvas_new_recorded_part(Surface* target, Rect part) {
    canvas_settle();
    Canvas* c      = canvas_new_part(target, part);
    const IRect in = cv_state(c)->clip;
    if (pixels(in) >= MIN_PIXELS && in.y1 - in.y0 >= 2 * MIN_ROWS && par_width() > 1 && !recording)
        rec_begin(c, target, in);
    return c;
}

/**
 * Tell whether a clip of a canvas, or one to go back to, is not made of whole pixels.
 * @param c (const Canvas*)
 * @return (bool)
 */
static bool masked(const Canvas* c) {
    for (size_t i = 0; i < c->states.n; i++)
        if (c->states.p[i].mask)
            return true;
    return false;
}

/**
 * Let a plain canvas with a large target take notes from here on, to paint them on several threads
 * later, when canvas_settle is called or another canvas is made.
 * @param c (Canvas*)
 * @return (bool) false: it goes on painting at once
 */
bool canvas_defer(Canvas* c) {
    if (c->rec)
        return true;
    Surface* s = c->layers.p[0].s;
    if (!s || c->sum || c->sink || c->layers.n > 1 || masked(c) || (i64)s->w * s->h < MIN_PIXELS ||
        s->h < 2 * MIN_ROWS || par_width() < 2 || (recording && !lent))
        return false;
    canvas_settle();
    if (recording)
        return false;
    rec_begin(c, s, (IRect){0, 0, s->w, s->h});
    lent = c;
    return true;
}

/**
 * Paint what the canvas of this thread that defers its work has noted; it paints at once again.
 * @return (void)
 */
void canvas_settle(void) {
    Canvas* c = lent;
    if (!c)
        return;
    if (c->layers.n > 1) {
        play_all(c);
        return;
    }
    Surface* s = c->rec->target;
    lent       = NULL;
    rec_free(c);
    c->layers.p[0].s = s;
}

/**
 * Paint what is left and free the recorder of a canvas.
 * @param c (Canvas*)
 * @return (void)
 */
void rec_free(Canvas* c) {
    Recorder* r = c->rec;
    if (c == lent)
        lent = NULL;
    play_all(c);
    free_bands(r);
    glyph_hold(-1);
    vec_free(&r->states);
    vec_free(&r->ops);
    vec_free(&r->held);
    free(r);
    c->rec    = NULL;
    recording = false;
}

/**
 * Pictures of this thread that are not frozen are about to change: paint what needs them as they
 * are.
 * @return (void)
 */
void canvas_settle_fluid(void) {
    if (lent && lent->rec->fluid)
        canvas_settle();
}

/**
 * Tell whether a canvas defers its work, so that its target is out of date.
 * @param c (const Canvas*) or NULL
 * @return (bool)
 */
bool canvas_deferred(const Canvas* c) { return c && c == lent; }

/**
 * Tell whether a canvas notes clips to paths.
 * @param c (Canvas*)
 * @return (bool)
 */
bool rec_clips(Canvas* c) {
    if (c == lent && c->layers.n == 1)
        canvas_settle();
    return c->rec != NULL;
}

/**
 * Allocate memory that lasts until the operations are played.
 * @param r (Recorder*)
 * @param size (size_t)
 * @return (void*)
 */
static void* take(Recorder* r, size_t size) {
    r->weight += size;
    return arena_alloc(&r->mem, size);
}

/**
 * Play the operations so far when they keep too much memory; before a new one is noted.
 * @param c (Canvas*)
 * @return (void)
 */
static void relieve(Canvas* c) {
    if (c->rec->weight > MAX_WEIGHT)
        play_all(c);
}

/**
 * Note an operation.
 * @param c (Canvas*)
 * @param kind (OpKind)
 * @param box (IRect)
 * @param d (const void*)
 * @return (Op*) valid until the next one
 */
static Op* note(Canvas* c, OpKind kind, IRect box, const void* d) {
    vec_push(&c->rec->ops, (Op){.kind = kind, .box = box, .d = d});
    return &vec_last(&c->rec->ops);
}

/**
 * Allocate the data of an operation, which begins with the current state.
 * @param c (Canvas*)
 * @param size (size_t)
 * @return (void*)
 */
static void* with_ink(Canvas* c, size_t size) {
    const State* s = cv_state(c);
    Ink* d         = take(c->rec, size);
    *d             = (Ink){s->ctm, s->alpha, s->blend};
    return d;
}

/**
 * Note a drawing operation that can change the pixels of box; its data comes back zeroed, to be
 * filled in, or NULL when all is clipped away.
 * @param c (Canvas*)
 * @param kind (OpKind)
 * @param box (IRect)
 * @param how (int) SUM_LIGHT: it may draw light pixels
 * @param size (size_t)
 * @return (void*)
 */
static void* drawing(Canvas* c, OpKind kind, IRect box, int how, size_t size) {
    State* s = cv_state(c);
    box      = ir_and(box, s->clip);
    if (ir_empty(box))
        return NULL;
    relieve(c);
    light_note(c, box, how);
    cv_layer(c)->dirty = ir_or(cv_layer(c)->dirty, box);
    s->drew            = true;
    void* d            = with_ink(c, size);
    note(c, kind, box, d);
    return d;
}

/**
 * Copy an array into the memory of the recorder.
 * @param r (Recorder*)
 * @param p (const void*)
 * @param n (size_t)
 * @param size (size_t)
 * @return (void*)
 */
static void* keep(Recorder* r, const void* p, size_t n, size_t size) {
    void* q = take(r, n * size + 1);
    if (n)
        memcpy(q, p, n * size);
    return q;
}

/**
 * Copy a path into the memory of the recorder; it is not to be freed.
 * @param r (Recorder*)
 * @param p (const Path*)
 * @return (Path)
 */
static Path keep_path(Recorder* r, const Path* p) {
    Path q    = {0};
    q.verbs.p = keep(r, p->verbs.p, p->verbs.n, sizeof *p->verbs.p);
    q.pts.p   = keep(r, p->pts.p, p->pts.n, sizeof *p->pts.p);
    q.verbs.n = p->verbs.n;
    q.pts.n   = p->pts.n;
    return q;
}

/**
 * Put off the freeing of a surface until it has been drawn from.
 * @param r (Recorder*)
 * @param img (const Surface*)
 * @return (void)
 */
static void hold(Recorder* r, const Surface* img) {
    Surface* s = (Surface*)img;
    if (!s)
        return;
    r->fluid |= !s->frozen;
    if (s->held)
        return;
    s->held   = HELD;
    s->frames = (u8)MIN(s->frames + 1, 255);
    if (s->frames == 1)
        r->weight += (size_t)s->w * (size_t)s->h * 4;
    vec_push(&r->held, s);
}

/**
 * Copy a paint with its colour stops, as they are in a tone, and hold its image.
 * @param r (Recorder*)
 * @param p (const Paint*)
 * @param tone (Tone)
 * @return (Paint)
 */
static Paint keep_paint(Recorder* r, const Paint* p, Tone tone) {
    Toned t;
    p       = toned_paint(tone, p, &t);
    Paint q = *p;
    if (p->kind == PAINT_IMAGE)
        hold(r, p->image);
    else if (p->kind != PAINT_COLOR && p->stops && p->nstops > 0)
        q.stops = keep(r, p->stops, (size_t)p->nstops, sizeof *p->stops);
    toned_free(&t);
    return q;
}

/**
 * Note that the state was saved, after it was pushed.
 * @param c (Canvas*)
 * @return (void)
 */
void rec_save(Canvas* c) {
    State* s = cv_state(c);
    s->drew = s->clipped = false;
    s->op                = (i32)c->rec->ops.n;
    note(c, OP_SAVE, (IRect){0}, NULL);
}

/**
 * Note that the state is about to be restored.
 * @param c (Canvas*)
 * @return (void)
 */
void rec_restore(Canvas* c) {
    const State* s = cv_state(c);
    Recorder* r    = c->rec;
    if (s->op >= 0 && !s->drew)
        r->ops.n = (size_t)s->op;
    else if (s->op >= 0 && !s->clipped)
        r->ops.p[s->op].kind = OP_NONE;
    else
        note(c, OP_RESTORE, (IRect){0}, NULL);
    c->states.p[c->states.n - 2].drew |= s->drew;
}

/**
 * Note that the clip became a smaller rect of whole pixels.
 * @param c (Canvas*)
 * @return (void)
 */
void rec_clip_px(Canvas* c) {
    State* s     = cv_state(c);
    IRect* whole = take(c->rec, sizeof *whole);
    *whole       = s->whole;
    s->clipped   = true;
    note(c, OP_CLIP_PX, s->clip, whole);
}

/**
 * Note a clip to a path that m maps to device space.
 * @param c (Canvas*)
 * @param p (const Path*)
 * @param m (Mat)
 * @param evenodd (bool)
 * @return (void)
 */
void rec_clip_path(Canvas* c, const Path* p, Mat m, bool evenodd) {
    relieve(c);
    State* s   = cv_state(c);
    PathOp* d  = take(c->rec, sizeof *d);
    d->path    = keep_path(c->rec, p);
    d->m       = m;
    d->evenodd = evenodd;
    s->clipped = s->soft = true;
    note(c, OP_CLIP_PATH, s->clip, d);
}

/**
 * Note the start of a layer.
 * @param c (Canvas*)
 * @param bounds (Rect)
 * @param l (const Layer*)
 * @return (i32) the operation, for Layer.op
 */
i32 rec_push(Canvas* c, Rect bounds, const Layer* l) {
    Recorder* r = c->rec;
    int ox, oy;
    filter_outset(l->filters, l->nfilters, cv_state(c)->ctm, &ox, &oy);
    if (oy > 0 && r->bands && !r->loose && c->layers.n == 1 && !cv_state(c)->soft)
        play_all(c);
    PushOp* d  = with_ink(c, sizeof *d);
    d->bounds  = bounds;
    d->opacity = l->opacity;
    d->blend   = l->blend;
    d->nf      = l->nfilters;
    d->f       = keep(c->rec, l->filters, (size_t)l->nfilters, sizeof *l->filters);
    note(c, OP_PUSH, l->area, d);
    return (i32)c->rec->ops.n - 1;
}

/**
 * Note the end of the top layer; one that shows nothing is taken back.
 * @param c (Canvas*)
 * @param mask (const Surface*)
 * @param dst (Rect)
 * @param luminance (bool)
 * @return (void)
 */
void rec_pop(Canvas* c, const Surface* mask, Rect dst, bool luminance) {
    const Layer* l = cv_layer(c);
    bool drew      = l->nfilters || blend_unbounded(l->blend);
    for (size_t i = l->base; i < c->states.n; i++)
        drew |= c->states.p[i].drew;
    if (l->op >= 0 && (!drew || ir_empty(l->out))) {
        c->rec->ops.n = (size_t)l->op;
        return;
    }
    c->states.p[l->base - 1].drew = true;
    PopOp* d                      = take(c->rec, sizeof *d);
    *d                            = (PopOp){mask, dst, luminance};
    hold(c->rec, mask);
    note(c, OP_POP, l->out, d);
}

/**
 * Tell whether a paint hides all beneath it: an opaque colour or a proper linear gradient of them.
 * @param p (const Paint*)
 * @param alpha (f32)
 * @return (bool)
 */
static bool is_opaque(const Paint* p, f32 alpha) {
    if (p->kind == PAINT_COLOR)
        return color_premul(p->color, alpha) >> 24 == 255;
    Mat back;
    const f32 dx = p->p1.x - p->p0.x, dy = p->p1.y - p->p0.y, len = dx * dx + dy * dy;
    if (p->kind != PAINT_LINEAR || !(alpha >= 1) || !(len > 1e-3f && len < 1e9f) ||
        !mat_invert(p->xf, &back))
        return false;
    for (int i = 0; i < p->nstops; i++)
        if (!(p->stops[i].c.a >= 1))
            return false;
    return p->nstops > 0;
}

/**
 * Return the pixels inside the clip on which nothing beneath r can be seen when p fills it.
 * @param c (const Canvas*)
 * @param r (DRect)
 * @param p (const Paint*)
 * @return (IRect)
 */
static IRect hidden_by(const Canvas* c, DRect r, const Paint* p) {
    const State* s = cv_state(c);
    if (s->soft || c->layers.n > 1 || (s->blend != BLEND_SRC_OVER && s->blend != BLEND_SRC) ||
        !is_opaque(p, s->alpha))
        return (IRect){0};
    return ir_and(s->clip, (IRect){ceil_i(r.x0), ceil_i(r.y0), floor_i(r.x1), floor_i(r.y1)});
}

/**
 * Note canvas_clear().
 * @param c (Canvas*)
 * @param col (Color)
 * @return (void)
 */
void rec_clear(Canvas* c, Color col) {
    RectOp* d = drawing(c, OP_CLEAR, cv_state(c)->clip, tone_light(TONE_KEEP, col) ? SUM_LIGHT : 0,
                        sizeof *d);
    if (!d)
        return;
    d->paint = paint_color(col);
    if (!cv_state(c)->soft && c->layers.n == 1)
        vec_last(&c->rec->ops).cover = cv_state(c)->clip;
}

/**
 * Note a filled rect that the transform keeps upright.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param p (const Paint*)
 * @return (void)
 */
void rec_rect(Canvas* c, Rect r, const Paint* p) {
    const DRect at = mat_drect(cv_state(c)->ctm, r);
    RectOp* d = drawing(c, OP_RECT, drect_out(at), sum_how(c, p, cv_rect_tone(c, r)), sizeof *d);
    if (!d)
        return;
    d->r                         = r;
    d->paint                     = keep_paint(c->rec, p, cv_rect_tone(c, r));
    vec_last(&c->rec->ops).cover = hidden_by(c, at, p);
}

/**
 * Note a filled path that m maps to device space.
 * @param c (Canvas*)
 * @param p (const Path*)
 * @param m (Mat)
 * @param evenodd (bool)
 * @param paint (const Paint*)
 * @return (void)
 */
void rec_path(Canvas* c, const Path* p, Mat m, bool evenodd, const Paint* paint) {
    PathOp* d =
        drawing(c, OP_PATH, path_dev_bounds(p, m), sum_how(c, paint, cv_state(c)->tone), sizeof *d);
    if (!d)
        return;
    d->path    = keep_path(c->rec, p);
    d->m       = m;
    d->evenodd = evenodd;
    d->paint   = keep_paint(c->rec, paint, cv_state(c)->tone);
}

/**
 * Note canvas_draw_image(), which reaches the device pixels box.
 * @param c (Canvas*)
 * @param img (const Surface*)
 * @param src (Rect)
 * @param dst (Rect)
 * @param smooth (bool)
 * @param box (IRect)
 * @return (void)
 */
void rec_image(Canvas* c, const Surface* img, Rect src, Rect dst, bool smooth, IRect box) {
    ImageOp* d = drawing(c, OP_IMAGE, box, SUM_LIGHT, sizeof *d);
    if (!d)
        return;
    d->img    = img;
    d->src    = src;
    d->dst    = dst;
    d->smooth = smooth;
    hold(c->rec, img);
}

/**
 * Note glyphs that are in the cache.
 * @param c (Canvas*)
 * @param v (const GlyphRef*)
 * @param n (size_t)
 * @param box (IRect)
 * @param paint (const Paint*)
 * @return (void)
 */
void rec_glyphs(Canvas* c, const GlyphRef* v, size_t n, IRect box, const Paint* paint) {
    int how = sum_how(c, paint, TONE_KEEP);
    for (size_t i = 0; i < n; i++)
        how |= v[i].px || v[i].colored ? SUM_LIGHT : 0;
    GlyphOp* d = drawing(c, OP_GLYPHS, box, how, sizeof *d);
    if (!d)
        return;
    d->v     = keep(c->rec, v, n, sizeof *v);
    d->n     = n;
    d->paint = keep_paint(c->rec, paint, TONE_KEEP);
    for (size_t i = 0; i < n; i++)
        c->rec->weight += v[i].px ? (size_t)v[i].px->w * (size_t)v[i].px->h * 4
                                  : (size_t)v[i].mask->stride * (size_t)v[i].mask->h;
}

/**
 * Note a shadow, which reaches the device pixels box.
 * @param c (Canvas*)
 * @param a (const ShadowArgs*)
 * @param box (IRect)
 * @return (void)
 */
void rec_shadow(Canvas* c, const ShadowArgs* a, IRect box) {
    ShadowOp* d =
        drawing(c, OP_SHADOW, box, tone_light(TONE_KEEP, a->col) ? SUM_LIGHT : 0, sizeof *d);
    if (!d)
        return;
    d->a      = *a;
    d->shared = take(c->rec, sizeof *d->shared);
    *d->shared =
        (SharedMask){.lock = PTHREAD_MUTEX_INITIALIZER, .area = vec_last(&c->rec->ops).box};
    if (a->shape || d->ink.ctm.b != 0 || d->ink.ctm.c != 0) {
        const IRect r = vec_last(&c->rec->ops).box;
        c->rec->weight += (size_t)(r.x1 - r.x0) * (size_t)(r.y1 - r.y0);
    }
    if (a->shape)
        d->shape = keep_path(c->rec, a->shape);
    if (a->hole)
        d->hole = keep_path(c->rec, a->hole);
}

/**
 * Paint what was noted and copy the pixels r of a layer; NULL without memory.
 * @param c (Canvas*)
 * @param layer (size_t)
 * @param r (IRect)
 * @return (Surface*) the caller frees it
 */
Surface* rec_read(Canvas* c, size_t layer, IRect r) {
    play_all(c);
    Surface* t     = surface_new(r.x1 - r.x0, r.y1 - r.y0);
    const int last = c->rec->nbands - 1;
    for (int i = 0; t && i <= last; i++) {
        IRect part = band_rect(c->rec, i);
        part       = (IRect){r.x0, i ? part.y0 : r.y0, r.x1, i < last ? part.y1 : r.y1};
        layer_read(&c->rec->bands[i]->layers.p[layer], ir_and(r, part), t, r.x0, r.y0);
    }
    return t;
}

/**
 * Paint what was noted, so that rec_pixel tells the truth until more is drawn.
 * @param c (Canvas*)
 * @return (void)
 */
void rec_play(Canvas* c) {
    if (c->rec->ops.n || !c->rec->bands)
        play_all(c);
}

/**
 * Return a pixel of a layer, 0 outside of it.
 * @param c (const Canvas*)
 * @param layer (size_t)
 * @param x (int) device pixels
 * @param y (int)
 * @return (u32)
 */
u32 rec_pixel(const Canvas* c, size_t layer, int x, int y) {
    const Recorder* r = c->rec;
    const Canvas* b   = r->bands[CLAMP((y - r->part.y0) / r->rows, 0, r->nbands - 1)];
    return layer_pixel(&b->layers.p[layer], x, y);
}

/**
 * Note a filtered backdrop: the pixels want of a layer are copied now, box is what it covers.
 * @param c (Canvas*)
 * @param layer (size_t)
 * @param box (IRect)
 * @param want (IRect)
 * @param f (const Filter*)
 * @param n (int)
 * @return (void)
 */
void rec_backdrop(Canvas* c, size_t layer, IRect box, IRect want, const Filter* f, int n) {
    Surface* s = rec_read(c, layer, want);
    if (!s)
        return;
    BackdropOp* d = drawing(c, OP_BACKDROP, box, SUM_LIGHT, sizeof *d);
    hold(c->rec, s);
    surface_free(s);
    if (!d)
        return;
    d->s    = s;
    d->box  = box;
    d->held = want;
    d->f    = keep(c->rec, f, (size_t)n, sizeof *f);
    d->n    = n;
}
