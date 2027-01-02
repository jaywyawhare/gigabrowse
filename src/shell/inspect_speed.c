#include "inspect.h"
#include "kit.h"
#include "words.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { FLAMES_MAX = 300000, STACK_DEEP = 64, FNS_SHOWN = 300, LONG_SHOWN = 100 };

#define LONG_MS 50.0
#define PAUSE_MS 1.0
#define SAMPLE_MS 4.0
#define RULER 20.f
#define BAND 17.f
#define BANDS 3

typedef struct Span {
    int kind;
    int depth;
    f64 from, to;
} Span;

typedef struct Fn {
    char *name, *where;
    int up;
    f64 self;
} Fn;

typedef struct Flame {
    int fn, depth;
    f64 from, to;
} Flame;

typedef struct Task {
    f64 from, to;
} Task;

typedef struct Class {
    char* name;
    f64 count, size, was;
    bool old;
} Class;

typedef enum { OWED_NONE, OWED_PROFILE, OWED_COUNT } Owed;

typedef struct Speed {
    bool on, done;
    u8 owed;
    bool heap;
    VEC(Span) spans;
    VEC(Fn) fns;
    VEC(Flame) flames;
    VEC(Task) tasks;
    VEC(Class) classes;
    f64 used, used_before;
    f64 length, from, to;
    f64 document, largest, shift, reply;
    char* largest_name;
    bool cut;
    f32 deep;
    char* wrong;
} Speed;

typedef enum { DO_RECORD, DO_RELOAD, DO_COUNT, DO_BACK } Doing;

static const struct {
    const char *kind, *name;
    u32 color;
} kinds[] = {{"other", "Other", 0x9a9a9a},         {"network", "Network", 0x5b9bf0},
             {"parse", "HTML", 0x5b9bf0},          {"script", "Script", 0xe9b949},
             {"style", "Style", 0xa98bea},         {"layout", "Layout", 0x8f6fe0},
             {"sheets", "Sheets", 0xa98bea},       {"images", "Images", 0x5fb878},
             {"fonts", "Fonts", 0x5fb878},         {"scan", "New boxes", 0x9a9a9a},
             {"observers", "Observers", 0xe9b949}, {"paint", "Paint", 0x5fb878}};

/**
 * Return what the panel has.
 * @param v (Inspect*)
 * @return (Speed*)
 */
static Speed* own(Inspect* v) {
    if (!v->own[INSPECT_SPEED])
        v->own[INSPECT_SPEED] = xcalloc(1, sizeof(Speed));
    return v->own[INSPECT_SPEED];
}

/**
 * Forget a recording.
 * @param s (Speed*)
 * @return (void)
 */
static void drop_record(Speed* s) {
    for (size_t i = 0; i < s->fns.n; i++) {
        free(s->fns.p[i].name);
        free(s->fns.p[i].where);
    }
    vec_free(&s->spans);
    vec_free(&s->fns);
    vec_free(&s->flames);
    vec_free(&s->tasks);
    free(s->largest_name);
    s->largest_name = NULL;
    s->done = s->cut = false;
    s->deep          = 0;
}

/**
 * Forget what was counted.
 * @param s (Speed*)
 * @return (void)
 */
static void drop_classes(Speed* s) {
    for (size_t i = 0; i < s->classes.n; i++)
        free(s->classes.p[i].name);
    vec_free(&s->classes);
}

/**
 * Find a kind of work by its name.
 * @param name (Str)
 * @return (int)
 */
static int kind_of(Str name) {
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++)
        if (str_eq(name, str_c(kinds[i].kind)))
            return (int)i;
    return 0;
}

/**
 * Take the sections, and find the tasks that hold the page up.
 * @param s (Speed*)
 * @param l (const Json*)
 * @return (void)
 */
static void take_spans(Speed* s, const Json* l) {
    Task now = {-1, -1};
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        const Json *kind = e->child, *depth = kind ? kind->next : NULL,
                   *from = depth ? depth->next : NULL, *took = from ? from->next : NULL;
        if (!took)
            continue;
        const f64 at = from->number / 1000, to = at + took->number / 1000;
        vec_push(&s->spans, (Span){kind_of(kind->text), (int)depth->number, at, to});
        if (depth->number > 0)
            continue;
        if (now.from >= 0 && at - now.to > PAUSE_MS) {
            if (now.to - now.from >= LONG_MS)
                vec_push(&s->tasks, now);
            now.from = -1;
        }
        if (now.from < 0)
            now.from = at;
        now.to = to;
    }
    if (now.from >= 0 && now.to - now.from >= LONG_MS)
        vec_push(&s->tasks, now);
}

/**
 * Take the functions of a profile.
 * @param s (Speed*)
 * @param l (const Json*) nodes
 * @return (void)
 */
static void take_fns(Speed* s, const Json* l) {
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        const Json* f   = json_get(e, "callFrame");
        const Str url   = json_text(f, "url");
        const int line  = (int)json_num(f, "lineNumber", -1) + 1;
        char place[120] = "";
        if (url.n)
            snprintf(place, sizeof place, STR_FMT ":%d", STR_ARG(str_cut(itext_name(url), 80)),
                     line);
        vec_push(&s->fns, (Fn){.name  = str_dupz(json_text(f, "functionName")),
                               .where = str_dupz(str_c(place)),
                               .up    = -1});
    }
    int at = 0;
    for (const Json* e = l ? l->child : NULL; e; e = e->next, at++) {
        const Json* kids = json_get(e, "children");
        for (const Json* k = kids ? kids->child : NULL; k; k = k->next)
            if (k->number >= 1 && k->number <= (f64)s->fns.n && (int)k->number - 1 > at)
                s->fns.p[(int)k->number - 1].up = at;
    }
}

/**
 * Make bars of the samples: a function that is in several in a row is one bar.
 * @param s (Speed*)
 * @param samples (const Json*)
 * @param deltas (const Json*)
 * @return (void)
 */
static void take_samples(Speed* s, const Json* samples, const Json* deltas) {
    size_t open[STACK_DEEP];
    int nopen       = 0;
    f64 at          = 0;
    const Json* gap = deltas ? deltas->child : NULL;
    for (const Json* e = samples ? samples->child : NULL; e && gap; e = e->next, gap = gap->next) {
        const f64 step  = gap->number / 1000,
                  next  = gap->next ? gap->next->number / 1000 : SAMPLE_MS;
        const f64 lasts = next < SAMPLE_MS ? next : 1;
        int way[STACK_DEEP], n = 0, same = 0;
        at += step;
        const int fn = (int)CLAMP(e->number, 1, (f64)MAX(s->fns.n, 1)) - 1;
        for (int f = fn; f > 0 && n < STACK_DEEP && f < (int)s->fns.n; f = s->fns.p[f].up)
            way[n++] = f;
        if (n)
            s->fns.p[fn].self += lasts;
        if (step > SAMPLE_MS)
            nopen = 0;
        while (same < n && same < nopen && s->flames.p[open[same]].fn == way[n - 1 - same])
            s->flames.p[open[same++]].to = at + lasts;
        for (nopen = same; nopen < n && s->flames.n < FLAMES_MAX; nopen++) {
            open[nopen] = s->flames.n;
            vec_push(&s->flames, (Flame){way[n - 1 - nopen], nopen, at, at + lasts});
        }
    }
}

/**
 * End the recording and take in what came of it.
 * @param v (Inspect*)
 * @param s (Speed*)
 * @return (void)
 */
static void stop(Inspect* v, Speed* s) {
    const Json* r = inspect_want(v, "Profiler.stop", "{}");
    s->owed       = !r && v->late ? OWED_PROFILE : OWED_NONE;
    if (s->owed)
        return;
    const Json *p = json_get(r, "profile"), *see = json_get(r, "vitals");
    s->on    = false;
    v->stale = true;
    free(s->wrong);
    s->wrong = NULL;
    drop_record(s);
    if (!p) {
        s->wrong = str_dupz(S("The recording was lost: the page went to another process"));
        return;
    }
    s->done   = true;
    s->length = MAX(1, (json_num(p, "endTime", 0) - json_num(p, "startTime", 0)) / 1000);
    s->from   = 0;
    s->to     = s->length;
    s->cut    = json_true(r, "cut");
    take_spans(s, json_get(r, "spans"));
    take_fns(s, json_get(p, "nodes"));
    take_samples(s, json_get(p, "samples"), json_get(p, "timeDeltas"));
    s->document     = json_num(see, "document", 0) / 1000;
    s->largest      = json_num(see, "largest", 0) / 1000;
    s->shift        = json_num(see, "shift", 0);
    s->reply        = json_num(see, "reply", 0);
    s->largest_name = inspect_copy(see, "largestName");
}

/**
 * Begin to record.
 * @param v (Inspect*)
 * @param s (Speed*)
 * @param reload (bool) and load the page again
 * @return (void)
 */
static void start(Inspect* v, Speed* s, bool reload) {
    drop_record(s);
    free(s->wrong);
    s->wrong = NULL;
    s->heap  = false;
    s->on    = inspect_ask(v, "Profiler.start", "{}") != NULL;
    if (!s->on)
        s->wrong = str_dupz(S("Another recording is on"));
    else if (reload)
        inspect_ask(v, "Page.reload", "{}");
    v->stale = true;
}

/**
 * Order kinds of objects: those that have grown most first, then by size.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_growth(const void* a, const void* b) {
    const Class *x = a, *y = b;
    const f64 dx = x->old ? x->count - x->was : 0, dy = y->old ? y->count - y->was : 0;
    if (dx != dy)
        return dx < dy ? 1 : -1;
    return (x->size < y->size) - (x->size > y->size);
}

/**
 * Count what is on the heap, and compare it with the last time.
 * @param v (Inspect*)
 * @param s (Speed*)
 * @return (void)
 */
static void count(Inspect* v, Speed* s) {
    const Json* r = inspect_want(v, "HeapProfiler.getClassCounts", "{}");
    s->owed       = !r && v->late ? OWED_COUNT : OWED_NONE;
    const Json* l = json_get(r, "classes");
    Map before    = {0};
    v->stale      = true;
    if (!l)
        return;
    VEC(Class) now = {0};
    const bool old = s->classes.n > 0;
    for (size_t i = 0; i < s->classes.n; i++)
        map_set(&before, str_c(s->classes.p[i].name), &s->classes.p[i]);
    for (const Json* e = l->child; e; e = e->next) {
        const Class* was = map_get(&before, json_text(e, "name"));
        vec_push(&now, (Class){.name  = str_dupz(json_text(e, "name")),
                               .count = json_num(e, "count", 0),
                               .size  = json_num(e, "size", 0),
                               .was   = was ? was->count : 0,
                               .old   = old});
    }
    map_free(&before);
    drop_classes(s);
    if (now.n)
        qsort(now.p, now.n, sizeof *now.p, by_growth);
    s->classes.p   = now.p;
    s->classes.n   = now.n;
    s->classes.cap = now.cap;
    s->used_before = old ? s->used : 0;
    s->used        = json_num(r, "usedSize", 0);
    s->heap        = true;
}

/**
 * Append a line with a name at the left and a value at the right.
 * @param l (IList*)
 * @param name (Str)
 * @param tone (Ink)
 * @param end (Str)
 * @return (IRow*)
 */
static IRow* pair(IList* l, Str name, Ink tone, Str end) {
    IRow* r  = irow_add(l, IR_NOTE, NULL, 0);
    r->plain = true;
    irow_text(r, name, tone);
    r->end = end;
    return r;
}

/**
 * Append a heading.
 * @param l (IList*)
 * @param name (const char*)
 * @return (void)
 */
static void head(IList* l, const char* name) {
    irow_text(irow_add(l, IR_HEAD, NULL, 0), str_c(name), INK_TEXT);
}

/**
 * Make the lines of what the user saw.
 * @param v (Inspect*)
 * @param s (const Speed*)
 * @return (void)
 */
static void vital_rows(Inspect* v, const Speed* s) {
    Arena* a = &v->rows;
    IList* l = &v->left;
    head(l, "What the user sees");
    if (s->largest > 0) {
        pair(l, tr_text(S("Largest thing painted (LCP)")), s->largest > 2500 ? INK_BAD : INK_TEXT,
             arena_printf(a, tr("%.0f ms"), s->largest));
        if (s->largest_name)
            pair(l, arena_printf(a, "    %s", s->largest_name), INK_DIM, S(""));
    } else
        pair(l, tr_text(S("Largest thing painted (LCP)")), INK_DIM, S("\xE2\x80\x93"));
    pair(l, tr_text(S("Things that jump (CLS)")), s->shift > 0.1 ? INK_BAD : INK_TEXT,
         arena_printf(a, "%.3f", s->shift));
    if (s->reply > 0)
        pair(l, tr_text(S("Click or key to next frame (INP)")), s->reply > 200 ? INK_BAD : INK_TEXT,
             arena_printf(a, tr("%.0f ms"), s->reply));
    else
        pair(l, tr_text(S("Click or key to next frame (INP)")), INK_DIM, S("\xE2\x80\x93"));
}

/**
 * Make the lines about the time that each kind of work took, and of the long tasks.
 * @param v (Inspect*)
 * @param s (const Speed*)
 * @return (void)
 */
static void work_rows(Inspect* v, const Speed* s) {
    f64 took[ARRAY_LEN(kinds)] = {0};
    int open[64]               = {0};
    IList* l                   = &v->left;
    for (size_t i = 0; i < s->spans.n; i++) {
        const Span* x = &s->spans.p[i];
        const int at  = MIN(x->depth, 63);
        took[x->kind] += x->to - x->from;
        open[at] = x->kind;
        if (at)
            took[open[at - 1]] -= x->to - x->from;
    }
    head(l, "Work");
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++)
        if (took[i] >= 0.5) {
            IRow* r = pair(l, tr_text(str_c(kinds[i].name)), INK_TEXT,
                           arena_printf(&v->rows, tr("%.0f ms"), took[i]));
            r->kind = IR_OWN;
            r->id   = -1 - (int)i;
        }
    head(l, "Tasks over 50 ms");
    for (size_t i = 0; i < s->tasks.n && i < LONG_SHOWN; i++) {
        IRow* r =
            pair(l, arena_printf(&v->rows, tr("At %.0f ms"), s->tasks.p[i].from), INK_BAD,
                 arena_printf(&v->rows, tr("%.0f ms"), s->tasks.p[i].to - s->tasks.p[i].from));
        r->kind = IR_OWN;
        r->id   = (int)i;
    }
    if (!s->tasks.n)
        irow_note(l, "None", INK_DIM);
    if (s->cut)
        irow_note(l, "The recording was full: its end is missing", INK_WARN);
}

typedef struct Cost {
    const Fn* f;
    f64 self;
} Cost;

/**
 * Order functions, the most expensive first.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_cost(const void* a, const void* b) {
    const f64 x = ((const Cost*)a)->self, y = ((const Cost*)b)->self;
    return (x < y) - (x > y);
}

/**
 * Make the lines of the functions that took the most time.
 * @param v (Inspect*)
 * @param s (const Speed*)
 * @return (void)
 */
static void fn_rows(Inspect* v, const Speed* s) {
    VEC(Cost) all  = {0};
    Map known      = {0};
    const Str want = buf_str(&v->filter.text);
    for (size_t i = 0; i < s->fns.n; i++) {
        const Fn* f = &s->fns.p[i];
        Buf key     = {0};
        if (!(f->self > 0))
            continue;
        buf_printf(&key, "%s\n%s", f->name, f->where);
        uintptr_t at = (uintptr_t)map_get(&known, buf_str(&key));
        if (!at) {
            vec_push(&all, (Cost){f, 0});
            at = all.n;
            map_set(&known, buf_str(&key), (void*)at);
        }
        all.p[at - 1].self += f->self;
        buf_free(&key);
    }
    map_free(&known);
    if (all.n)
        qsort(all.p, all.n, sizeof *all.p, by_cost);
    head(&v->right, "Functions, by the time they took themselves");
    int listed = 0;
    for (size_t i = 0; i < all.n && listed < FNS_SHOWN; i++) {
        const Fn* f = all.p[i].f;
        if (!itext_has(str_c(f->name), want) && !itext_has(str_c(f->where), want))
            continue;
        IRow* r = irow_add(&v->right, IR_NOTE, NULL, 0);
        irow_text(r, arena_printf(&v->rows, "%6.1f  ", all.p[i].self), INK_VALUE);
        irow_text(r, *f->name ? str_c(f->name) : S("(top level)"), INK_TEXT);
        r->end = str_c(f->where);
        listed++;
    }
    if (!listed)
        irow_note(&v->right, all.n ? "Nothing here has this in it" : "No script ran", INK_DIM);
    vec_free(&all);
}

/**
 * Make the lines about memory.
 * @param v (Inspect*)
 * @param s (const Speed*)
 * @return (void)
 */
static void heap_rows(Inspect* v, const Speed* s) {
    const Str want = buf_str(&v->filter.text);
    const bool old = s->classes.n && s->classes.p[0].old;
    head(&v->left, old ? "Objects, those that have grown most first" : "Objects, by size");
    for (size_t i = 0; i < s->classes.n; i++) {
        const Class* c = &s->classes.p[i];
        const f64 more = c->count - c->was;
        Buf b          = {0};
        if (!itext_has(str_c(c->name), want))
            continue;
        if (old && more != 0)
            buf_printf(&b, "%+.0f     ", more);
        buf_printf(&b, "%.0f     ", c->count);
        size_text(&b, (i64)c->size);
        IRow* r = irow_add(&v->left, IR_NOTE, NULL, 0);
        irow_text(r, str_c(c->name), old && more > 0 ? INK_WARN : INK_TEXT);
        r->end = arena_str(&v->rows, buf_str(&b));
        buf_free(&b);
    }
    Buf b = {0};
    size_text(&b, (i64)s->used);
    head(&v->right, "Memory of scripts");
    pair(&v->right, tr_text(S("In use")), INK_TEXT, arena_str(&v->rows, buf_str(&b)));
    if (s->used_before > 0) {
        b.n = 0;
        buf_putc(&b, s->used < s->used_before ? '-' : '+');
        size_text(&b, (i64)fabs(s->used - s->used_before));
        pair(&v->right, tr_text(S("Since the last count")), INK_TEXT,
             arena_str(&v->rows, buf_str(&b)));
    }
    buf_free(&b);
    irow_note(&v->right, "All tabs of this site are counted together", INK_DIM);
    irow_note(&v->right, "Use the page and count again to see what grows", INK_DIM);
}

/**
 * InspectPanel.rows.
 * @param v (Inspect*)
 * @return (void)
 */
static void rows(Inspect* v) {
    const Speed* s = own(v);
    if (s->wrong)
        irow_note(&v->left, s->wrong, INK_BAD);
    if (s->heap) {
        heap_rows(v, s);
    } else if (s->on) {
        irow_note(&v->left, "Recording. Do in the page what is slow, then stop", INK_TEXT);
        irow_note(&v->left, "It ends by itself after two minutes of script", INK_DIM);
    } else if (s->done) {
        vital_rows(v, s);
        work_rows(v, s);
        fn_rows(v, s);
    } else {
        irow_note(&v->left, "Record to see what the page spends its time with", INK_DIM);
        irow_note(&v->left, "Count objects twice to see what grows in memory", INK_DIM);
    }
}

/**
 * Tell whether there is a recording to be drawn.
 * @param v (const Inspect*)
 * @return (bool)
 */
static bool draws(const Inspect* v) {
    const Speed* s = v->own[INSPECT_SPEED];
    return s && s->done && !s->heap && !s->on;
}

/**
 * InspectPanel.place: the picture is above the lists.
 * @param v (Inspect*)
 * @param r (Rect)
 * @return (void)
 */
static void place(Inspect* v, Rect r) {
    const f32 half = roundf(r.w * .5f);
    if (draws(v)) {
        const f32 high = roundf(MAX(RULER + BAND * (BANDS + 2), r.h * .48f));
        v->code        = (Rect){r.x, r.y, r.w, MIN(high, r.h)};
        r.y += v->code.h;
        r.h = MAX(0, r.h - v->code.h);
    } else if (!(v->own[INSPECT_SPEED] && ((Speed*)v->own[INSPECT_SPEED])->heap)) {
        v->left.r = r;
        return;
    }
    v->left.r  = (Rect){r.x, r.y, half, r.h};
    v->right.r = (Rect){r.x + half, r.y, r.w - half, r.h};
}

/**
 * Return where a time is in the picture.
 * @param s (const Speed*)
 * @param o (Rect)
 * @param at (f64) ms
 * @return (f32)
 */
static f32 x_of(const Speed* s, Rect o, f64 at) {
    return o.x + (f32)((at - s->from) / MAX(s->to - s->from, 1e-6)) * o.w;
}

/**
 * Draw a bar with its name, if there is anything to be seen of it.
 * @param c (Canvas*)
 * @param s (const Speed*)
 * @param o (Rect) the picture
 * @param q (Rect) only y and h count
 * @param from (f64) ms
 * @param to (f64)
 * @param k (Color)
 * @param name (Str)
 * @param last (f32*) how far this row is painted already, so that a thousand tiny bars are few
 * @return (void)
 */
static void bar(Canvas* c, const Speed* s, Rect o, Rect q, f64 from, f64 to, Color k, Str name,
                f32* last) {
    f32 x = MAX(x_of(s, o, from), o.x), end = MIN(x_of(s, o, to), o.x + o.w);
    if (end < o.x || x > o.x + o.w || end < *last + .5f)
        return;
    x                = MAX(x, *last);
    end              = MAX(end, x + 1);
    *last            = end;
    const Paint fill = paint_color(k);
    canvas_fill_rect(c, (Rect){x, q.y, MAX(end - x - .5f, .5f), q.h - 1}, &fill);
    if (end - x > 26)
        ui_text(c, (Rect){x + 4, q.y, end - x - 8, q.h - 1}, name, (TextStyle){11, 400, false},
                (Color){.08f, .08f, .08f, 1}, TX_FADE);
}

/**
 * Draw the ruler: a line at each round time.
 * @param w (const Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param s (const Speed*)
 * @param o (Rect)
 * @return (void)
 */
static void paint_ruler(const Win* w, Canvas* c, const Theme* t, const Speed* s, Rect o) {
    const f64 span = s->to - s->from, least = span / MAX(1, o.w / 90);
    f64 step         = pow(10, floor(log10(MAX(least, 1e-3))));
    const Paint line = paint_color(col_a(t->line, .7f));
    step *= step * 1 >= least ? 1 : step * 2 >= least ? 2 : step * 5 >= least ? 5 : 10;
    for (f64 at = ceil(s->from / step) * step; at <= s->to; at += step) {
        const f32 x = x_of(s, o, at);
        char z[32];
        snprintf(z, sizeof z, step < 1 ? "%.2fms" : "%.0f ms", at);
        canvas_fill_rect(c, (Rect){x, o.y, 1 / w->dpr, o.h}, &line);
        ui_text(c, (Rect){x + 4, o.y, 86, RULER}, str_c(z), (TextStyle){11, 400, false}, t->dim,
                TX_CLIP);
    }
}

/**
 * Write what is below the pointer into the corner of the picture.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param s (const Speed*)
 * @param o (Rect)
 * @param top (f32) where the functions begin
 * @return (void)
 */
static void paint_hint(Win* w, Canvas* c, const Theme* t, const Speed* s, Rect o, f32 top) {
    const f64 at  = s->from + (f64)((w->mx - o.x) / o.w) * (s->to - s->from);
    const int row = (int)((w->my - (w->my < top ? o.y + RULER : top - s->deep)) / BAND);
    char z[300]   = "";
    if (!in(o, w->mx, w->my) || w->hover.kind != H_INSPECT || w->my < o.y + RULER)
        return;
    if (w->my < top)
        for (size_t i = 0; i < s->spans.n; i++) {
            const Span* x = &s->spans.p[i];
            if (x->depth == row && x->from <= at && x->to >= at)
                snprintf(z, sizeof z, "%s  %.1fms", tr(kinds[x->kind].name), x->to - x->from);
        }
    else
        for (size_t i = 0; i < s->flames.n; i++) {
            const Flame* x = &s->flames.p[i];
            const Fn* f    = &s->fns.p[x->fn];
            if (x->depth == row && x->from <= at && x->to >= at)
                snprintf(z, sizeof z, "%s  %s  %.0fms", *f->name ? f->name : "(top level)",
                         f->where, x->to - x->from);
        }
    if (!*z)
        return;
    const f32 wide = MIN(ui_text_w(str_c(z), T_NOTE) + 16, o.w - 12);
    const Rect r   = {MIN(w->mx + 12, o.x + o.w - wide - 6), MIN(w->my + 14, o.y + o.h - 26), wide,
                      22};
    ui_rrect(c, r, 5, t->card);
    ui_border(c, r, 5, 1 / w->dpr, t->card_edge);
    ui_text(c, (Rect){r.x + 8, r.y, r.w - 16, r.h}, str_c(z), T_NOTE, t->text, TX_FADE);
}

/**
 * InspectPanel.paint: sections, long tasks and functions over time.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (Inspect*)
 * @return (void)
 */
static void paint(Win* w, Canvas* c, const Theme* t, Inspect* v) {
    const Rect o = v->code;
    if (!draws(v) || rect_empty(o))
        return;
    const Speed* s = v->own[INSPECT_SPEED];
    const f32 top  = o.y + RULER + BAND * BANDS + 6;
    f32 last[STACK_DEEP];
    const Paint line = paint_color(t->line), bad = paint_color(t->bad),
                seen = paint_color(t->accent);
    canvas_save(c);
    canvas_clip_rect(c, o);
    paint_ruler(w, c, t, s, o);
    for (int i = 0; i < STACK_DEEP; i++)
        last[i] = o.x;
    for (size_t i = 0; i < s->spans.n; i++) {
        const Span* x = &s->spans.p[i];
        if (x->depth < BANDS)
            bar(c, s, o, (Rect){0, o.y + RULER + BAND * (f32)x->depth, 0, BAND}, x->from, x->to,
                col_hex(kinds[x->kind].color), tr_text(str_c(kinds[x->kind].name)),
                &last[x->depth]);
    }
    for (size_t i = 0; i < s->tasks.n; i++) {
        const f32 x = x_of(s, o, s->tasks.p[i].from), end = x_of(s, o, s->tasks.p[i].to);
        canvas_fill_rect(c, (Rect){x, o.y + RULER - 3, MAX(end - x, 2), 2}, &bad);
    }
    if (s->largest > 0) {
        const f32 x = x_of(s, o, s->document + s->largest);
        canvas_fill_rect(c, (Rect){x, o.y, 1.5f, o.h}, &seen);
        ui_text(c, (Rect){x + 4, o.y + o.h - 18, 60, 16}, S("LCP"), T_NOTE, t->link, TX_CLIP);
    }
    canvas_fill_rect(c, (Rect){o.x, top - 3, o.w, 1 / w->dpr}, &line);
    canvas_clip_rect(c, (Rect){o.x, top, o.w, MAX(0, o.y + o.h - top)});
    for (int i = 0; i < STACK_DEEP; i++)
        last[i] = o.x;
    for (size_t i = 0; i < s->flames.n; i++) {
        const Flame* x = &s->flames.p[i];
        const f32 y    = top + BAND * (f32)x->depth - s->deep;
        const Fn* f    = &s->fns.p[x->fn];
        if (y > o.y + o.h || y + BAND < top)
            continue;
        bar(c, s, o, (Rect){0, y, 0, BAND}, x->from, x->to,
            col_hex((str_hash(str_c(f->where)) & 1) ? 0xe9b949 : 0xf0cc78),
            *f->name ? str_c(f->name) : S("(top level)"), &last[x->depth]);
    }
    canvas_restore(c);
    canvas_save(c);
    canvas_clip_rect(c, o);
    paint_hint(w, c, t, s, o, top);
    canvas_restore(c);
    canvas_fill_rect(c, (Rect){o.x, o.y + o.h, o.w, 1 / w->dpr}, &line);
}

/**
 * InspectPanel.paint_row: a kind of work has its color before it.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (const Inspect*)
 * @param r (const IRow*)
 * @param q (Rect)
 * @return (bool)
 */
static bool paint_row(Canvas* c, const Theme* t, const Inspect* v, const IRow* r, Rect q) {
    UNUSED(t);
    UNUSED(v);
    if (r->kind == IR_OWN && r->id < 0)
        ui_rrect(c, (Rect){q.x + 7, q.y + q.h / 2 - 4, 8, 8}, 2, col_hex(kinds[-1 - r->id].color));
    return false;
}

/**
 * Show a part of the recording.
 * @param s (Speed*)
 * @param from (f64) ms
 * @param to (f64)
 * @return (void)
 */
static void show(Speed* s, f64 from, f64 to) {
    const f64 span = CLAMP(to - from, 0.2, s->length);
    s->from        = CLAMP(from, 0, s->length - span);
    s->to          = s->from + span;
}

/**
 * InspectPanel.wheel: up and down over the picture goes into it, at the place of the pointer;
 * sideways goes along.
 * @param v (Inspect*)
 * @param x (f32)
 * @param y (f32)
 * @param dx (f32)
 * @param dy (f32)
 * @return (bool)
 */
static bool wheel(Inspect* v, f32 x, f32 y, f32 dx, f32 dy) {
    if (!draws(v) || !in(v->code, x, y))
        return false;
    Speed* s       = v->own[INSPECT_SPEED];
    const f64 span = s->to - s->from, at = s->from + (f64)((x - v->code.x) / v->code.w) * span;
    if (fabsf(dx) > fabsf(dy))
        show(s, s->from + (f64)(dx / v->code.w) * span, s->to + (f64)(dx / v->code.w) * span);
    else {
        const f64 by = exp((f64)CLAMP(dy, -200, 200) * 0.005);
        show(s, at - (at - s->from) * by, at + (s->to - at) * by);
    }
    return true;
}

/**
 * InspectPanel.row: a long task is shown in the picture.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (IRow)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void row(Win* w, Inspect* v, IRow r, IPart on, int clicks) {
    Speed* s = own(v);
    UNUSED(w);
    UNUSED(on);
    UNUSED(clicks);
    if (r.id < 0 || r.id >= (int)s->tasks.n)
        return;
    const Task* k  = &s->tasks.p[r.id];
    const f64 room = (k->to - k->from) * .1;
    show(s, k->from - room, k->to + room);
}

/**
 * InspectPanel.key: the arrows go along the recording, plus and minus into it and out, Page Up and
 * Page Down through the functions.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param e (const KeyInfo*)
 * @param dn (bool)
 * @return (bool)
 */
static bool key(Win* w, Inspect* v, const KeyInfo* e, bool dn) {
    if (w->focus != FOCUS_INSPECT || v->field != IF_NONE || !draws(v) || e->meta || e->ctrl ||
        e->alt)
        return false;
    Speed* s       = v->own[INSPECT_SPEED];
    const f64 span = s->to - s->from, mid = (s->from + s->to) / 2;
    const f64 along = str_ieq(e->key, S("arrowleft"))    ? -.2
                      : str_ieq(e->key, S("arrowright")) ? .2
                                                         : 0;
    const f64 by    = str_eq(e->key, S("+")) || str_eq(e->key, S("=")) ? .5
                      : str_eq(e->key, S("-"))                         ? 2
                                                                       : 0;
    const f32 deep  = str_ieq(e->key, S("pagedown")) ? BAND * 4
                      : str_ieq(e->key, S("pageup")) ? -BAND * 4
                                                     : 0;
    if (along == 0 && by == 0 && deep == 0)
        return false;
    if (!dn)
        return true;
    if (by > 0)
        show(s, mid - span / 2 * by, mid + span / 2 * by);
    else
        show(s, s->from + along * span, s->to + along * span);
    s->deep = CLAMP(s->deep + deep, 0, BAND * STACK_DEEP);
    win_dirty(w, DIRTY(L_INSPECT));
    return true;
}

/**
 * InspectPanel.tools.
 * @param v (const Inspect*)
 * @param out (ITool*)
 * @return (int)
 */
static int tools(const Inspect* v, ITool* out) {
    const Speed* s = v->own[INSPECT_SPEED];
    const bool on = s && s->on, heap = s && s->heap;
    int n    = 0;
    out[n++] = (ITool){.name = on ? "Stop" : "Record", .id = DO_RECORD, .on = on, .left = true};
    if (!on) {
        out[n++] = (ITool){.name = "Record a reload",
                           .hint = "From the first request on",
                           .id   = DO_RELOAD,
                           .left = true};
        out[n++] = (ITool){.name = heap ? "Count again" : "Count objects",
                           .hint = "What the memory of scripts is made of",
                           .id   = DO_COUNT,
                           .left = true};
    }
    if (heap && s->done)
        out[n++] = (ITool){.name = "Back to the recording", .id = DO_BACK, .left = true};
    return n;
}

/**
 * InspectPanel.act.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param id (int)
 * @return (void)
 */
static void act(Win* w, Inspect* v, int id) {
    Speed* s = own(v);
    UNUSED(w);
    if (id == DO_COUNT)
        count(v, s);
    else if (id == DO_BACK)
        s->heap = false;
    else if (s->on)
        stop(v, s);
    else
        start(v, s, id == DO_RELOAD);
}

/**
 * InspectPanel.end.
 * @param v (Inspect*)
 * @return (void)
 */
static void end(Inspect* v) {
    Speed* s = v->own[INSPECT_SPEED];
    if (!s)
        return;
    drop_record(s);
    drop_classes(s);
    free(s->wrong);
    free(s);
    v->own[INSPECT_SPEED] = NULL;
}

/**
 * InspectPanel.look: take a recording or a count that the page was slow to give.
 * @param v (Inspect*)
 * @return (void)
 */
static void look(Inspect* v) {
    Speed* s = own(v);
    if (s->owed == OWED_PROFILE)
        stop(v, s);
    else if (s->owed == OWED_COUNT)
        count(v, s);
}

const InspectPanel inspect_speed = {.name      = "Performance",
                                    .find      = "Filter",
                                    .tools     = tools,
                                    .act       = act,
                                    .place     = place,
                                    .look      = look,
                                    .rows      = rows,
                                    .paint     = paint,
                                    .paint_row = paint_row,
                                    .row       = row,
                                    .key       = key,
                                    .wheel     = wheel,
                                    .end       = end};
