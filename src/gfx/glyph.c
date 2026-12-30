#include "internal.h"
#include "os.h"
#include <stdatomic.h>

static GlyphSource source;

/**
 * Install the callbacks that supply glyph outlines and bitmaps; NULL removes them.
 * @param s (const GlyphSource*)
 * @return (void)
 */
void gfx_set_glyph_source(const GlyphSource* s) { source = s ? *s : (GlyphSource){0}; }

/**
 * Return the installed glyph callbacks, all NULL when there are none.
 * @return (const GlyphSource*)
 */
const GlyphSource* gfx_glyph_source(void) { return &source; }

#define CACHE_BYTES (16u << 20)
#define CACHE_MAX 16384
#define BUCKETS 8192
#define SHARDS 64
#define BUCKETS_PER_SHARD (BUCKETS / SHARDS)
#define SHARD_BYTES (CACHE_BYTES / SHARDS)
#define SHARD_MAX (CACHE_MAX / SHARDS)
#define BIG_EM 256
#define MAX_LAYERS 256
static bool smoothing = true;
static _Atomic u64 dropped;

/**
 * Turn emboldening and contrast of text on or off for the whole process.
 * @param on (bool)
 * @return (void)
 */
void gfx_font_smoothing(bool on) { smoothing = on; }

typedef struct GKey {
    Font* font;
    f32 m[4];
    f32 bold;
    u32 gid;
    u8 sx, sy, lum, plain;
    u32 zero;
} GKey;

enum { LUM_RAW = 8 };

typedef enum { G_EMPTY, G_MASK, G_PIXELS, G_LAYERS, G_BIG } GKind;

typedef struct LayerRec {
    u32 gid;
    Color col;
    bool fg;
} LayerRec;
typedef struct GEnt GEnt;

struct GEnt {
    GKey k;
    u32 hash;
    _Atomic(GEnt*) chain;
    GEnt *prev, *next;
    GEnt* dead_next;
    _Atomic bool used;
    GKind kind;
    A8 a;
    Surface* px;
    LayerRec* layers;
    int nlayers;
    size_t bytes;
};

typedef struct Shard {
    pthread_mutex_t lock;
    _Atomic(GEnt*) buckets[BUCKETS_PER_SHARD];
    GEnt lru;
    size_t bytes;
    int n;
} __attribute__((aligned(64))) Shard;

static Shard shards[SHARDS];
static _Atomic size_t total_bytes;
static _Atomic int total_n, holds;
static pthread_mutex_t dead_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic(GEnt*) dead_list;
static pthread_key_t ras_key;
static pthread_once_t cache_once = PTHREAD_ONCE_INIT;
static u8 contrast_lut[8][256];

/**
 * Free a thread's cached rasterizer when the thread exits.
 * @param p (void*)
 * @return (void)
 */
static void tls_raster_free(void* p) {
    if (!p)
        return;
    raster_free(p);
    free(p);
}

/**
 * Re-initialize glyph cache mutexes in a forked child process.
 * @return (void)
 */
static void cache_reset_locks(void) {
    pthread_mutex_init(&dead_lock, NULL);
    for (int i = 0; i < SHARDS; i++)
        pthread_mutex_init(&shards[i].lock, NULL);
}

/**
 * Initialize the shared sharded glyph cache, contrast table, and thread-local rasterizer key.
 * @return (void)
 */
static void cache_init(void) {
    for (int i = 0; i < SHARDS; i++) {
        pthread_mutex_init(&shards[i].lock, NULL);
        shards[i].lru.next = shards[i].lru.prev = &shards[i].lru;
    }
    for (int l = 0; l < 8; l++)
        for (int i = 0; i < 256; i++) {
            f32 a              = (f32)i / 255, k = 0.85f * (f32)l / 7;
            contrast_lut[l][i] = (u8)((a + k * a * (1 - a)) * 255 + 0.5f);
        }
    pthread_key_create(&ras_key, tls_raster_free);
    os_forked(cache_reset_locks);
}

/**
 * Return the calling thread's reusable rasterizer, allocating it on first miss.
 * @return (Raster*)
 */
static Raster* tls_raster(void) {
    Raster* r = pthread_getspecific(ras_key);
    if (!r) {
        r = xcalloc(1, sizeof *r);
        pthread_setspecific(ras_key, r);
    }
    return r;
}

/**
 * Hash a glyph cache key by its bytes.
 * @param k (const GKey*)
 * @return (u32)
 */
static u32 key_hash(const GKey* k) {
    u64 w[sizeof(GKey) / 8], h = 0x9E3779B97F4A7C15ull;
    _Static_assert(sizeof(GKey) == 40, "no padding: keys are compared as bytes");
    memcpy(w, k, sizeof w);
    for (size_t i = 0; i < ARRAY_LEN(w); i++) {
        h = (h ^ w[i]) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    return (u32)h;
}

/**
 * Free a glyph that is in no list any more.
 * @param e (GEnt*)
 * @return (void)
 */
static void ent_destroy(GEnt* e) {
    free(e->a.p);
    surface_free(e->px);
    free(e->layers);
    free(e);
}

/**
 * Free a list of retired glyphs linked via dead_next.
 * @param list (GEnt*)
 * @return (void)
 */
static void ent_destroy_list(GEnt* list) {
    while (list) {
        GEnt* next = list->dead_next;
        ent_destroy(list);
        list = next;
    }
}

/**
 * Retire a list of unlinked glyphs, freeing them immediately when nothing holds references.
 * @param list (GEnt*)
 * @return (void)
 */
static void ent_retire_list(GEnt* list) {
    if (!list)
        return;
    pthread_mutex_lock(&dead_lock);
    if (atomic_load_explicit(&holds, memory_order_seq_cst) == 0) {
        pthread_mutex_unlock(&dead_lock);
        ent_destroy_list(list);
        return;
    }
    GEnt* tail = list;
    while (tail->dead_next)
        tail = tail->dead_next;
    tail->dead_next = atomic_load_explicit(&dead_list, memory_order_relaxed);
    atomic_store_explicit(&dead_list, list, memory_order_release);
    pthread_mutex_unlock(&dead_lock);
}

/**
 * Unlink a glyph from its shard bucket and LRU ring; shard lock must be held.
 * @param sh (Shard*)
 * @param e (GEnt*)
 * @return (void)
 */
static void ent_unlink(Shard* sh, GEnt* e) {
    const u32 bi      = (e->hash >> 6) & (BUCKETS_PER_SHARD - 1);
    _Atomic(GEnt*)* p = &sh->buckets[bi];
    for (GEnt* cur = atomic_load_explicit(p, memory_order_relaxed); cur;
         cur       = atomic_load_explicit(&cur->chain, memory_order_relaxed)) {
        if (cur == e) {
            atomic_store_explicit(p, atomic_load_explicit(&e->chain, memory_order_relaxed),
                                  memory_order_release);
            break;
        }
        p = &cur->chain;
    }
    e->prev->next = e->next;
    e->next->prev = e->prev;
    sh->bytes -= e->bytes;
    sh->n--;
    atomic_fetch_sub_explicit(&total_bytes, e->bytes, memory_order_relaxed);
    atomic_fetch_sub_explicit(&total_n, 1, memory_order_relaxed);
}

/**
 * Evict cold glyphs from a shard using second-chance clock; shard lock must be held.
 * @param sh (Shard*)
 * @param keep (GEnt*) optional entry not to evict
 * @return (GEnt*) unlinked entries to retire after unlocking
 */
static GEnt* shard_evict(Shard* sh, GEnt* keep) {
    GEnt* evicted = NULL;
    while ((sh->bytes > SHARD_BYTES || sh->n > SHARD_MAX) && sh->lru.prev != &sh->lru &&
           sh->lru.prev != keep) {
        GEnt* v = sh->lru.prev;
        if (atomic_load_explicit(&v->used, memory_order_relaxed)) {
            atomic_store_explicit(&v->used, false, memory_order_relaxed);
            v->prev->next     = v->next;
            v->next->prev     = v->prev;
            v->prev           = &sh->lru;
            v->next           = sh->lru.next;
            sh->lru.next->prev = v;
            sh->lru.next      = v;
            continue;
        }
        ent_unlink(sh, v);
        v->dead_next = evicted;
        evicted      = v;
    }
    return evicted;
}

/**
 * Remove every cached glyph of a font from the shared cache, before the font is freed.
 * @param f (Font*)
 * @return (void)
 */
void gfx_drop_font(Font* f) {
    pthread_once(&cache_once, cache_init);
    atomic_fetch_add_explicit(&dropped, 1, memory_order_relaxed);
    GEnt* removed = NULL;
    for (int i = 0; i < SHARDS; i++) {
        Shard* sh = &shards[i];
        pthread_mutex_lock(&sh->lock);
        for (GEnt *e = sh->lru.next, *n; e != &sh->lru; e = n) {
            n = e->next;
            if (e->k.font == f) {
                ent_unlink(sh, e);
                e->dead_next = removed;
                removed      = e;
            }
        }
        pthread_mutex_unlock(&sh->lock);
    }
    ent_retire_list(removed);
}

/**
 * Weight text for a Mac screen: Core Graphics spreads the outlines by up to a third of a device
 * pixel, and the coverage of light text is raised.
 * @param lum (int)
 * @return (const u8*)
 */
static const u8* contrast(int lum) { return contrast_lut[lum]; }

/**
 * Return how far text smoothing moves an outline edge outwards, in device pixels, for an em size.
 * @param em (f32)
 * @return (f32)
 */
static f32 spread(f32 em) { return MIN(em * 0.0036f, 0.24f); }

/**
 * Fonts wind outlines either way; stroking always winds positive.
 * @param p (Path*)
 * @param width (f32)
 * @param scale (f32)
 * @return (void)
 */
static void add_bold(Path* p, f32 width, f32 scale) {
    f64 area = 0;
    size_t k = 0, start = 0;
    for (size_t i = 0; i < p->pts.n; i++) {
        bool move = false;
        while (k < p->verbs.n && p->verbs.p[k] == PATH_CLOSE)
            k++;
        if (k < p->verbs.n)
            move = p->verbs.p[k] == PATH_MOVE;
        if (move)
            start = i;
        size_t cnt = k >= p->verbs.n || move || p->verbs.p[k] == PATH_LINE ? 1
                     : p->verbs.p[k] == PATH_QUAD                          ? 2
                                                                           : 3;
        for (size_t j = i; j < i + cnt && j < p->pts.n; j++) {
            Point a = p->pts.p[start], b = p->pts.p[j ? j - 1 : 0], c = p->pts.p[j];
            if (j > start)
                area += (f64)(b.x - a.x) * (c.y - a.y) - (f64)(c.x - a.x) * (b.y - a.y);
        }
        i += cnt - 1;
        k++;
    }
    Path st = {0};
    path_stroke(p, &(Stroke){.width = width, .miter = 4, .join = JOIN_MITER}, scale, &st);
    if (area < 0) {
        for (size_t i = 0, pt = 0; i < st.verbs.n;) {
            size_t n = 0;
            while (i < st.verbs.n && st.verbs.p[i] != PATH_CLOSE) {
                n++;
                i++;
            }
            i++;
            for (size_t a = pt, b = pt + n; a + 1 < b; a++) {
                b--;
                Point t     = st.pts.p[a];
                st.pts.p[a] = st.pts.p[b];
                st.pts.p[b] = t;
            }
            pt += n;
        }
    }
    path_append(p, &st, MAT_ID);
    path_free(&st);
}

/**
 * Get the outline of a glyph in em units, emboldened as its key asks; false when it has none.
 * @param k (const GKey*)
 * @param p (Path*)
 * @param scale (f32)
 * @return (bool)
 */
static bool outline(const GKey* k, Path* p, f32 scale) {
    if (!source.outline || !source.outline(k->font, k->gid, p))
        return false;
    const f32 more = k->lum == LUM_RAW ? 0 : spread(scale) / scale, bold = k->bold + 2 * more;
    if (bold > 0 && p->pts.n)
        add_bold(p, bold, scale);
    for (size_t i = 0; more > 0 && i < p->pts.n; i++)
        p->pts.p[i].y -= more;
    return true;
}

/**
 * Rasterize the outline of a glyph into its cache entry; huge ones become G_BIG.
 * @param e (GEnt*)
 * @param m (Mat)
 * @return (void)
 */
static void build_mask(GEnt* e, Mat m) {
    Path p = {0};
    if (outline(&e->k, &p, (f32)mat_max_scale(m))) {
        IRect r = path_dev_bounds(&p, m);
        int w = r.x1 - r.x0, h = r.y1 - r.y0;
        Raster* ras = tls_raster();
        if (w > 4 * BIG_EM || h > 4 * BIG_EM)
            e->kind = G_BIG;
        else if (!ir_empty(r) && raster_begin(ras, r)) {
            e->kind  = G_MASK;
            e->a     = (A8){.w = w, .h = h, .stride = (w + 7) & ~7, .ox = r.x0, .oy = r.y0};
            size_t n = (size_t)e->a.stride * (size_t)h;
            e->a.p   = xcalloc(n, 1);
            raster_path(ras, &p, m);
            raster_end(ras, false, a8_sink, &e->a);
            if (e->k.lum != LUM_RAW) {
                const u8* lut = contrast(e->k.lum);
                for (size_t i = 0; i < n; i++)
                    e->a.p[i] = lut[e->a.p[i]];
            }
            e->bytes += n;
        }
    }
    path_free(&p);
}

/**
 * Scale the colour bitmap of a glyph into its cache entry; false when the font has none.
 * @param e (GEnt*)
 * @param m (Mat)
 * @param em (f32)
 * @return (bool)
 */
static bool build_pixels(GEnt* e, Mat m, f32 em) {
    Rect box           = {0};
    const Surface* img = source.bitmap ? source.bitmap(e->k.font, e->k.gid, em, &box) : NULL;
    if (!img)
        return false;
    IRect r = drect_out(mat_drect(m, box));
    int w = r.x1 - r.x0, h = r.y1 - r.y0;
    if (w > 4 * BIG_EM || h > 4 * BIG_EM) {
        e->kind = G_BIG;
        return true;
    }
    e->px = ir_empty(r) ? NULL : surface_new(w, h);
    if (!e->px)
        return true;
    e->kind = G_PIXELS;
    e->a.ox = r.x0;
    e->a.oy = r.y0;
    e->bytes += (size_t)w * (size_t)h * 4;
    Canvas* c = canvas_new(e->px);
    m.e -= (f32)r.x0;
    m.f -= (f32)r.y0;
    canvas_set_transform(c, m);
    canvas_draw_image(c, img, (Rect){0, 0, (f32)img->w, (f32)img->h}, box, true);
    canvas_free(c);
    return true;
}

/**
 * Populate colour layers of a glyph into its cache entry; false when it has none.
 * @param e (GEnt*)
 * @return (bool)
 */
static __attribute__((noinline)) bool build_layers(GEnt* e) {
    u32 gids[MAX_LAYERS];
    Color cols[MAX_LAYERS];
    bool fg[MAX_LAYERS] = {0};
    int n = MIN(source.color_layers(e->k.font, e->k.gid, gids, cols, fg, MAX_LAYERS), MAX_LAYERS);
    if (n <= 0)
        return false;
    e->kind    = G_LAYERS;
    e->nlayers = n;
    e->layers  = xreallocarray(NULL, (size_t)n, sizeof *e->layers);
    for (int i = 0; i < n; i++)
        e->layers[i] = (LayerRec){gids[i], cols[i], fg[i]};
    e->bytes += (size_t)n * sizeof *e->layers;
    return true;
}

/**
 * Rasterize a missing glyph outside the shard lock, then insert it into its shard.
 * @param sh (Shard*)
 * @param bi (u32)
 * @param h (u32)
 * @param k (const GKey*)
 * @param em (f32)
 * @return (GEnt*)
 */
static __attribute__((noinline)) GEnt* lookup_miss(Shard* sh, u32 bi, u32 h, const GKey* k,
                                                   f32 em) {
    GEnt* e  = xcalloc(1, sizeof *e);
    e->k     = *k;
    e->hash  = h;
    e->bytes = sizeof *e;
    atomic_init(&e->used, true);
    Mat m = {k->m[0], k->m[1], k->m[2], k->m[3], k->sx * 0.25f, k->sy * 0.25f};
    if ((k->plain || !source.color_layers || !build_layers(e)) &&
        (k->plain || !build_pixels(e, m, em)))
        build_mask(e, m);
    pthread_mutex_lock(&sh->lock);
    for (GEnt* cur = atomic_load_explicit(&sh->buckets[bi], memory_order_relaxed); cur;
         cur       = atomic_load_explicit(&cur->chain, memory_order_relaxed)) {
        if (cur->hash == h && memcmp(&cur->k, k, sizeof *k) == 0) {
            pthread_mutex_unlock(&sh->lock);
            ent_destroy(e);
            return cur;
        }
    }
    atomic_store_explicit(&e->chain, atomic_load_explicit(&sh->buckets[bi], memory_order_relaxed),
                          memory_order_relaxed);
    atomic_store_explicit(&sh->buckets[bi], e, memory_order_release);
    e->prev            = &sh->lru;
    e->next            = sh->lru.next;
    sh->lru.next->prev = e;
    sh->lru.next       = e;
    sh->bytes += e->bytes;
    sh->n++;
    atomic_fetch_add_explicit(&total_bytes, e->bytes, memory_order_relaxed);
    atomic_fetch_add_explicit(&total_n, 1, memory_order_relaxed);
    GEnt* evicted = atomic_load_explicit(&holds, memory_order_relaxed) == 0 ? shard_evict(sh, e)
                                                                           : NULL;
    pthread_mutex_unlock(&sh->lock);
    ent_retire_list(evicted);
    return e;
}

/**
 * Return the cache entry of a glyph, using a lock-free fast path on hits.
 * @param k (const GKey*)
 * @param em (f32)
 * @return (GEnt*)
 */
static GEnt* lookup(const GKey* k, f32 em) {
    u32 h        = key_hash(k);
    Shard* sh    = &shards[h & (SHARDS - 1)];
    const u32 bi = (h >> 6) & (BUCKETS_PER_SHARD - 1);
    for (GEnt* e = atomic_load_explicit(&sh->buckets[bi], memory_order_acquire); e;
         e       = atomic_load_explicit(&e->chain, memory_order_acquire)) {
        if (e->hash == h && memcmp(&e->k, k, sizeof *k) == 0) {
            if (!atomic_load_explicit(&e->used, memory_order_relaxed))
                atomic_store_explicit(&e->used, true, memory_order_relaxed);
            return e;
        }
    }
    return lookup_miss(sh, bi, h, k, em);
}

/**
 * Keep all glyphs that are cached now or later valid while the sum of all by is above 0.
 * @param by (int)
 * @return (void)
 */
void glyph_hold(int by) {
    pthread_once(&cache_once, cache_init);
    const int prev = atomic_fetch_add_explicit(&holds, by, memory_order_seq_cst);
    if (prev + by != 0)
        return;
    if (atomic_load_explicit(&total_bytes, memory_order_relaxed) > CACHE_BYTES ||
        atomic_load_explicit(&total_n, memory_order_relaxed) > CACHE_MAX) {
        GEnt* evicted = NULL;
        for (int i = 0; i < SHARDS; i++) {
            if (atomic_load_explicit(&holds, memory_order_relaxed) != 0)
                break;
            Shard* sh = &shards[i];
            pthread_mutex_lock(&sh->lock);
            GEnt* part = shard_evict(sh, NULL);
            pthread_mutex_unlock(&sh->lock);
            if (part) {
                GEnt* tail = part;
                while (tail->dead_next)
                    tail = tail->dead_next;
                tail->dead_next = evicted;
                evicted         = part;
            }
        }
        ent_retire_list(evicted);
    }
    if (!atomic_load_explicit(&dead_list, memory_order_acquire))
        return;
    pthread_mutex_lock(&dead_lock);
    GEnt* list = NULL;
    if (atomic_load_explicit(&holds, memory_order_seq_cst) == 0) {
        list = atomic_load_explicit(&dead_list, memory_order_relaxed);
        atomic_store_explicit(&dead_list, NULL, memory_order_relaxed);
    }
    pthread_mutex_unlock(&dead_lock);
    ent_destroy_list(list);
}

typedef struct Text {
    Canvas* c;
    const Paint* paint;
    f32 em, alpha;
    bool free_x, free_y;
    bool measure;
    bool colors;
    VEC(GlyphRef) refs;
    IRect box;
} Text;

/**
 * Draw a cached coverage bitmap inside the clip of the blit.
 * @param b (Blit*)
 * @param g (const GlyphRef*)
 * @param r (IRect)
 * @return (void)
 */
static void draw_mask(Blit* b, const GlyphRef* g, IRect r) {
    const A8* a = g->mask;
    int n       = r.x1 - r.x0;
    const u8* m = a->p + (size_t)(r.y0 - g->y) * (size_t)a->stride + (r.x0 - g->x);
    if (!b->mask && b->blend == BLEND_SRC_OVER && b->sh.kind == SH_SOLID) {
        int up = (n + 7) & ~7;
        if (r.x0 == g->x && n == a->w && up <= a->stride && r.x0 - b->ox + up <= b->s->w)
            n = up;
        u32* d = b->s->px + (size_t)(r.y0 - b->oy) * (size_t)b->s->stride + (r.x0 - b->ox);
        for (int i = r.y0; i < r.y1; i++, d += b->s->stride, m += a->stride)
            solid_over_mask(d, n, b->sh.solid, m);
        return;
    }
    for (int i = r.y0; i < r.y1; i++, m += a->stride)
        blit_run(b, i, r.x0, n, m, 255);
}

/**
 * Return the device pixels of a cached glyph in its place.
 * @param g (const GlyphRef*)
 * @return (IRect)
 */
static IRect ref_rect(const GlyphRef* g) {
    const int w = g->px ? g->px->w : g->mask->w, h = g->px ? g->px->h : g->mask->h;
    return (IRect){g->x, g->y, g->x + w, g->y + h};
}

/**
 * Draw cached glyphs, all inside the device rect box, with a paint in user space.
 * @param c (Canvas*)
 * @param v (const GlyphRef*)
 * @param n (size_t)
 * @param box (IRect)
 * @param paint (const Paint*)
 * @return (void)
 */
void glyph_refs_draw(Canvas* c, const GlyphRef* v, size_t n, IRect box, const Paint* paint) {
    const State* s = cv_state(c);
    const f32 alpha =
        s->alpha * (paint->kind == PAINT_COLOR ? (f32)clampd(paint->color.a, 0, 1) : 1);
    Blit b;
    if (!blit_begin(&b, c, box))
        return;
    b.whole = s->whole;
    if (shader_init(&b.sh, paint, s->ctm, s->alpha, blit_extent(&b)) &&
        !(b.sh.kind == SH_SOLID && !b.sh.solid && !blend_unbounded(b.blend)))
        for (size_t i = 0; i < n; i++) {
            const GlyphRef* g = &v[i];
            const IRect r     = ir_and(ref_rect(g), b.clip);
            if (ir_empty(r))
                continue;
            if (!g->px && !g->colored) {
                draw_mask(&b, g, r);
                continue;
            }
            Blit own = b;
            if (g->px) {
                shader_init_copy(&own.sh, g->px, g->x, g->y, alpha);
                for (int y = r.y0; y < r.y1; y++)
                    blit_run(&own, y, r.x0, r.x1 - r.x0, NULL, 255);
            } else {
                own.sh = (Shader){.kind = SH_SOLID, .solid = g->solid};
                draw_mask(&own, g, r);
            }
            shader_free(&own.sh);
        }
    shader_free(&b.sh);
}

/**
 * Draw the glyphs found so far.
 * @param t (Text*)
 * @return (void)
 */
static void flush_refs(Text* t) {
    if (t->refs.n && t->c->rec)
        rec_glyphs(t->c, t->refs.p, t->refs.n, t->box, t->paint);
    else if (t->refs.n)
        glyph_refs_draw(t->c, t->refs.p, t->refs.n, t->box, t->paint);
    t->refs.n = 0;
    t->box    = (IRect){0};
}

/**
 * Add a glyph to those found, unless it is clipped away.
 * @param t (Text*)
 * @param g (GlyphRef)
 * @return (void)
 */
static void add_ref(Text* t, GlyphRef g) {
    const IRect r = ir_and(ref_rect(&g), cv_state(t->c)->clip);
    if (ir_empty(r))
        return;
    t->box = ir_or(t->box, r);
    t->colors |= g.px || g.colored;
    if (!t->measure)
        vec_push(&t->refs, g);
}

/**
 * Return the colour of a layer of a colour glyph as text of this paint shows it.
 * @param t (const Text*)
 * @param c (Color)
 * @return (Color)
 */
static Color layer_color(const Text* t, Color c) {
    if (t->paint->kind == PAINT_COLOR)
        c.a *= (f32)clampd(t->paint->color.a, 0, 1);
    return c;
}

/**
 * Draw a glyph too large for the cache straight from its bitmap or its outline.
 * @param t (Text*)
 * @param k (const GKey*)
 * @param x (f64)
 * @param y (f64)
 * @param col (const Color*) of a layer; NULL: the paint
 * @return (void)
 */
static __attribute__((noinline)) void draw_big(Text* t, const GKey* k, f64 x, f64 y,
                                               const Color* col) {
    Mat m     = {k->m[0], k->m[1], k->m[2], k->m[3], (f32)x, (f32)y};
    Canvas* c = t->c;
    Rect box  = {0};
    const Surface* img =
        !k->plain && source.bitmap ? source.bitmap(k->font, k->gid, t->em, &box) : NULL;
    if (t->measure) {
        Path p = {0};
        if (img)
            t->box = ir_or(t->box, ir_and(drect_out(mat_drect(m, box)), cv_state(c)->clip));
        else if (outline(k, &p, t->em))
            t->box = ir_or(t->box, ir_and(path_dev_bounds(&p, m), cv_state(c)->clip));
        t->colors |= img || col;
        path_free(&p);
        return;
    }
    flush_refs(t);
    if (img) {
        canvas_save(c);
        State* s = cv_state(c);
        s->ctm   = m;
        s->alpha = t->alpha;
        canvas_draw_image(c, img, (Rect){0, 0, (f32)img->w, (f32)img->h}, box, true);
        canvas_restore(c);
        return;
    }
    Path p      = {0};
    Paint layer = paint_color(col ? layer_color(t, *col) : (Color){0});
    if (outline(k, &p, t->em))
        cv_fill_path(c, &p, m, false, col ? &layer : t->paint);
    path_free(&p);
}

static void draw_one(Text* t, GKey k, f64 x, f64 y, const Color* col);

/**
 * Draw the layers of a colour glyph, each in its own colour or in the text colour.
 * @param t (Text*)
 * @param k (GKey)
 * @param l (const LayerRec*)
 * @param n (int)
 * @param x (f64)
 * @param y (f64)
 * @return (void)
 */
static __attribute__((noinline)) void draw_layers(Text* t, GKey k, const LayerRec* l, int n, f64 x,
                                                  f64 y) {
    k.plain = 1;
    for (int i = 0; i < n; i++) {
        k.gid = l[i].gid;
        draw_one(t, k, x, y, l[i].fg ? NULL : &l[i].col);
    }
}

/**
 * Draw an oversized glyph (em > BIG_EM), resolving any colour layers on a cold stack frame.
 * @param t (Text*)
 * @param k (GKey)
 * @param x (f64)
 * @param y (f64)
 * @param col (const Color*) of a layer; NULL: the paint
 * @return (void)
 */
static __attribute__((noinline)) void draw_over_big(Text* t, GKey k, f64 x, f64 y,
                                                    const Color* col) {
    LayerRec rec[MAX_LAYERS];
    u32 gids[MAX_LAYERS];
    Color cols[MAX_LAYERS];
    bool fg[MAX_LAYERS] = {0};
    int n =
        !k.plain && source.color_layers
            ? MIN(source.color_layers(k.font, k.gid, gids, cols, fg, MAX_LAYERS), MAX_LAYERS)
            : 0;
    for (int i = 0; i < n; i++)
        rec[i] = (LayerRec){gids[i], cols[i], fg[i]};
    if (n > 0)
        draw_layers(t, k, rec, n, x, y);
    else
        draw_big(t, &k, x, y, col);
}

/**
 * Split a position into the returned whole pixel and the quarter q, 0 unless sub is set.
 * @param v (f64)
 * @param sub (bool)
 * @param q (u8*)
 * @return (int)
 */
static int split_pos(f64 v, bool sub, u8* q) {
    v += sub ? 0.125 : 0.5;
    f64 f = floor(v);
    *q    = sub ? (u8)((v - f) * 4) : 0;
    return (int)f;
}

/**
 * Draw one glyph at a device position, from the cache unless the em is over BIG_EM.
 * @param t (Text*)
 * @param k (GKey)
 * @param x (f64)
 * @param y (f64)
 * @param col (const Color*) of a layer; NULL: the paint
 * @return (void)
 */
static void draw_one(Text* t, GKey k, f64 x, f64 y, const Color* col) {
    if (__builtin_expect(t->em > BIG_EM, 0)) {
        draw_over_big(t, k, x, y, col);
        return;
    }
    int ix = split_pos(x, t->free_x, &k.sx), iy = split_pos(y, t->free_y, &k.sy);
    const GEnt* e = lookup(&k, t->em);
    switch (e->kind) {
    case G_EMPTY:
        break;
    case G_MASK:
    case G_PIXELS:
        add_ref(t, (GlyphRef){.mask    = &e->a,
                              .px      = e->px,
                              .x       = ix + e->a.ox,
                              .y       = iy + e->a.oy,
                              .colored = col != NULL,
                              .solid   = col ? color_premul(*col, t->alpha) : 0});
        break;
    case G_BIG:
        draw_big(t, &k, x, y, col);
        break;
    case G_LAYERS:
        draw_layers(t, k, e->layers, e->nlayers, x, y);
        break;
    }
}

/**
 * Go through the glyphs that can reach the clip; k says all of them but the glyph.
 * @param t (Text*)
 * @param k (GKey)
 * @param g (const GlyphPos*)
 * @param n (int)
 * @return (void)
 */
static void draw_run(Text* t, GKey k, const GlyphPos* g, int n) {
    const f64 reach = 16.0 * t->em;
    const DMat d    = dmat(cv_state(t->c)->ctm);
    const IRect r   = cv_state(t->c)->clip;
    for (int i = 0; i < n; i++) {
        f64 x = d.a * g[i].x + d.c * g[i].y + d.e, y = d.b * g[i].x + d.d * g[i].y + d.f;
        if (!(x > r.x0 - reach && x < r.x1 + reach && y > r.y0 - reach && y < r.y1 + reach))
            continue;
        k.gid = g[i].gid;
        draw_one(t, k, x, y, NULL);
    }
}

/**
 * Note text on a canvas that only takes notes.
 * @param t (Text*)
 * @param k (const GKey*)
 * @param g (const GlyphPos*)
 * @param n (int)
 * @return (void)
 */
static void note_run(Text* t, const GKey* k, const GlyphPos* g, int n) {
    State* s           = cv_state(t->c);
    const CanvasSum* q = t->c->sum;
    const u64 drop     = atomic_load_explicit(&dropped, memory_order_relaxed);
    u64 h              = sum_bytes(SUM_GLYPHS + (drop << 8), k, sizeof *k);
    h                  = sum_mat(sum_bytes(h, g, (size_t)n * sizeof *g), q, s->ctm);
    if (!sum_bounds_get(h, &t->box, &t->colors)) {
        const IRect clip = s->clip;
        s->clip          = (IRect){-(1 << 24), -(1 << 24), 1 << 24, 1 << 24};
        t->box           = (IRect){0};
        t->colors        = false;
        t->measure       = true;
        glyph_hold(1);
        draw_run(t, *k, g, n);
        glyph_hold(-1);
        s->clip = clip;
        sum_bounds_put(h, ir_move(t->box, q->ox, q->oy), t->colors);
    } else
        t->box = ir_move(t->box, -q->ox, -q->oy);
    sum_draw(t->c, t->box, sum_paint(h, t->paint),
             sum_how(t->c, t->paint, TONE_KEEP) | (t->colors ? SUM_LIGHT : 0));
}

/**
 * Limit synthetic boldness to an em; a number that is none counts as 0.
 * @param v (f32)
 * @return (f32)
 */
static f32 clamp_bold(f32 v) { return v > 0 && isfinite(v) ? MIN(v, 1) : 0; }

/**
 * Draw positioned glyphs of a font at size px, with synthetic bold (em) and skew.
 * @param c (Canvas*)
 * @param font (Font*)
 * @param size (f32)
 * @param g (const GlyphPos*)
 * @param n (int)
 * @param paint (const Paint*)
 * @param bold (f32)
 * @param skew (f32)
 * @return (void)
 */
void canvas_draw_glyphs(Canvas* c, Font* font, f32 size, const GlyphPos* g, int n,
                        const Paint* paint, f32 bold, f32 skew) {
    const State* s = cv_state(c);
    if (!(size > 0) || !isfinite(size) || n <= 0 || ir_empty(s->clip)) {
        c->text = (GlyphText){0};
        return;
    }
    if (!isfinite(skew))
        skew = 0;
    if (cv_sink(c)) {
        sink_glyphs(c, font, size, g, n, paint, bold, skew);
        return;
    }
    Mat m = mat_mul(s->ctm, (Mat){size, 0, -skew * size, size, 0, 0});
    Toned other;
    paint  = toned_paint(s->tone, paint, &other);
    Text t = {.c     = c,
              .paint = paint,
              .em    = (f32)mat_max_scale(m),
              .alpha =
                  s->alpha * (paint->kind == PAINT_COLOR ? (f32)clampd(paint->color.a, 0, 1) : 1)};
    if (!(t.em > 0.05f) || t.em > 1e6f) {
        toned_free(&other);
        return;
    }
    t.free_x = !(s->ctm.a == 0 && s->ctm.d == 0);
    t.free_y = !(s->ctm.b == 0 && s->ctm.c == 0);
    GKey k   = {.font = font, .m = {m.a, m.b, m.c, m.d}, .bold = clamp_bold(bold), .lum = 3};
    if (paint->kind == PAINT_COLOR)
        k.lum =
            (u8)(clampd(0.2126 * paint->color.r + 0.7152 * paint->color.g + 0.0722 * paint->color.b,
                        0, 1) *
                     7 +
                 0.5);
    if (s->plain_text || !smoothing)
        k.lum = LUM_RAW;
    if (c->sum) {
        note_run(&t, &k, g, n);
        toned_free(&other);
        return;
    }
    const Tone was = canvas_retone(c, TONE_KEEP);
    glyph_hold(1);
    draw_run(&t, k, g, n);
    flush_refs(&t);
    glyph_hold(-1);
    vec_free(&t.refs);
    canvas_set_tone(c, was);
    toned_free(&other);
}
