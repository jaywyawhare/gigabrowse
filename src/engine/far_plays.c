#include "far.h"
#include "livemedia.h"

typedef struct Plays {
    f64 time, duration, volume, rate, buffered;
    i32 w, h;
    u32 flags, captions;
} Plays;

enum { WORDS_MOST = 500, PIP_SIDE = 960, PIP_SIDE_MOST = 4096, PIP_ACT_MS = 10000 };

#define FLAGS(X)                                                                                   \
    X(video)                                                                                       \
    X(audio)                                                                                       \
    X(paused)                                                                                      \
    X(ended)                                                                                       \
    X(waiting)                                                                                     \
    X(muted)                                                                                       \
    X(failed)                                                                                      \
    X(locked) X(started) X(audible) X(live) X(next) X(previous) X(pip) X(may_pip) X(again) X(loop)

/**
 * PageHost.media in a renderer: tell the browser what the page plays now.
 * @param ud (void*) FarView
 * @return (void)
 */
void far_plays_tell(void* ud) {
    const FarView* v = ud;
    AvInfo a         = {0};
    Buf b = {0}, hold = {0};
    const bool on     = page_media_info(v->p, &a, NULL);
    const Str words[] = {a.title, a.artist, a.album};
    Plays n           = {a.time, a.duration, a.volume, a.rate, a.buffered, a.w, a.h, 0, a.captions};
    int bit           = 0;
#define PUT(name) n.flags |= (u32)a.name << bit++;
    FLAGS(PUT)
#undef PUT
    n.flags |= (u32)page_media_live(v->p) << bit;
    buf_put(&b, &n, sizeof n);
    for (size_t i = 0; i < ARRAY_LEN(words); i++) {
        hold.n      = 0;
        const Str s = far_clean(str_sub(words[i], 0, WORDS_MOST), &hold);
        for (size_t k = 0; k < s.n; k++)
            buf_putc(&b, s.p[k] == '\n' ? ' ' : s.p[k]);
        buf_putc(&b, '\n');
    }
    far_child_tell(v, FAR_PLAYS, (u32)on | (u32)page_holds_pace(v->p) << 1, S(""), buf_str(&b));
    buf_free(&b);
    buf_free(&hold);
}

/**
 * Note what a renderer says that its page plays.
 * @param f (Far*)
 * @param m (const FmAsk*) whose block is in the `now` of the process
 * @return (void)
 */
void far_plays(Far* f, const FmAsk* m) {
    const Str s = buf_str(&f->pr->now);
    f->plays.n  = 0;
    f->plays_at = now_ms();
    f->paced    = m->n & 2;
    if (m->n & 1 && s.n >= sizeof(Plays) && s.n < sizeof(Plays) + 4 * WORDS_MOST &&
        utf8_valid(str_sub(s, sizeof(Plays), s.n)))
        buf_puts(&f->plays, s);
    far_pace(root_of(f->p));
    if (far_host(f)->media)
        far_host(f)->media(far_host(f)->ud);
}

/**
 * Stop at the first page of a tab that says it needs the pace kept.
 * @param f (Far*)
 * @param ud (void*) unused
 * @return (bool)
 */
static bool not_paced(Far* f, void* ud) {
    UNUSED(ud);
    return !f->paced;
}

/**
 * Tell every renderer of a tab when one of them begins or ceases to need the pace of the timers.
 * @param top (Page*)
 * @return (void)
 */
void far_pace(Page* top) {
    if (top->dead || !top->far)
        return;
    const bool paced = !far_each(top, not_paced, NULL);
    if (paced == top->paced)
        return;
    top->paced = paced;
    far_view(top);
}

/**
 * Return a number of a renderer that is one, at least 0; else 0.
 * @param v (f64)
 * @return (f64)
 */
static f64 plain(f64 v) { return isfinite(v) && v > 0 ? v : 0; }

/**
 * page_media_info of a page that is far.
 * @param p (const Page*)
 * @param out (AvInfo*) its strings last until the page says something else
 * @return (bool)
 */
bool far_media_info(const Page* p, AvInfo* out) {
    const Far* f = p->far;
    Str left     = str_sub(buf_str(&f->plays), sizeof(Plays), f->plays.n);
    Str* words[] = {&out->title, &out->artist, &out->album};
    Plays n;
    if (f->plays.n < sizeof n)
        return false;
    memcpy(&n, f->plays.p, sizeof n);
    *out    = (AvInfo){.time     = plain(n.time),
                       .duration = n.duration > 0 ? n.duration : 0,
                       .volume   = MIN(plain(n.volume), 1),
                       .rate     = MIN(plain(n.rate), 16),
                       .buffered = plain(n.buffered),
                       .w        = CLAMP(n.w, 0, 16384),
                       .h        = CLAMP(n.h, 0, 16384),
                       .captions = (u8)MIN(n.captions, 2)};
    int bit = 0;
#define GET(name) out->name = n.flags >> bit++ & 1;
    FLAGS(GET)
#undef GET
    if (!out->paused && !out->waiting && !out->ended)
        out->time += (now_ms() - f->plays_at) / 1000 * out->rate;
    if (out->duration > 0)
        out->time = MIN(out->time, out->duration);
    for (size_t i = 0; i < ARRAY_LEN(words); i++) {
        const ptrdiff_t end = str_find_ch(left, '\n');
        *words[i]           = str_sub(left, 0, end < 0 ? left.n : (size_t)end);
        left                = str_sub(left, words[i]->n + 1, left.n);
    }
    return true;
}

/**
 * page_media_live of a page that is far.
 * @param p (const Page*)
 * @return (bool)
 */
bool far_media_live(const Page* p) {
    enum {

#define COUNT(name) HAS_##name,
        FLAGS(COUNT)
#undef COUNT
            LIVE
    };

    Plays n;
    if (p->far->plays.n < sizeof n)
        return false;
    memcpy(&n, p->far->plays.p, sizeof n);
    return n.flags >> LIVE & 1;
}

/**
 * page_media_do of a page that is far.
 * @param p (Page*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void far_media_do(Page* p, AvDo what, f64 v) {
    if (what == AV_PIP)
        p->far->pip_asked = now_ms();
    far_call(p, (FmCall){.what = FAR_PLAYER, .a = what, .b = far_bits((f32)v)}, NULL, NULL, 0);
}

/**
 * PageHost.pip in a renderer: send the picture for the small window, no larger than that needs it.
 * @param ud (void*) FarView
 * @param e (Element*)
 * @param f (struct MediaFrame*) NULL: it is over
 * @return (void)
 */
void far_pip(void* ud, Element* e, struct MediaFrame* f) {
    UNUSED(e);
    const Surface* s = f ? f->s : NULL;
    if (!s || s->w < 1 || s->h < 1) {
        if (!f)
            far_child_tell(ud, FAR_PIP, 0, S(""), S(""));
        return;
    }
    const int step = (MAX(s->w, s->h) + PIP_SIDE - 1) / PIP_SIDE;
    const int w = MAX(s->w / step, 1), h = MAX(s->h / step, 1);
    Buf b = {0};
    for (int y = 0; y < h; y++) {
        const u32* from = s->px + (size_t)(y * step) * (size_t)s->stride;
        if (step == 1)
            buf_put(&b, from, (size_t)w * 4);
        for (int x = 0; step > 1 && x < w; x++)
            buf_put(&b, &from[x * step], 4);
    }
    far_child_tell(ud, FAR_PIP, (u32)w << 16 | (u32)h, S(""), buf_str(&b));
    buf_free(&b);
}

/**
 * Close the small window that a page has.
 * @param f (Far*)
 * @return (void)
 */
void far_pip_end(Far* f) {
    if (f->pip && far_host(f)->pip)
        far_host(f)->pip(far_host(f)->ud, (Element*)(void*)f->p, NULL);
    f->pip = false;
}

/**
 * A renderer has a picture for the small window, which its page must have from the user.
 * @param f (Far*)
 * @param m (const FmAsk*) whose block is in the `now` of the process
 * @return (void)
 */
void far_pip_said(Far* f, const FmAsk* m) {
    PageHost* h = far_host(f);
    const u32 w = m->n >> 16, high = m->n & 0xffff;
    const Str px   = buf_str(&f->pr->now);
    const f64 last = MAX(f->acted, f->pip_asked);
    Element* id    = (Element*)(void*)f->p;
    if (!h->pip)
        return;
    if (!m->n) {
        far_pip_end(f);
        return;
    }
    if (w > PIP_SIDE_MOST || high > PIP_SIDE_MOST || !high || px.n != (size_t)w * high * 4 ||
        (!f->pip &&
         (now_ms() - last > PIP_ACT_MS || !page_feature_open(f->p, S("picture-in-picture")))))
        return;
    Surface* s = surface_new((int)w, (int)high);
    if (!s)
        return;
    for (u32 y = 0; y < high; y++)
        memcpy(s->px + (size_t)y * (size_t)s->stride, px.p + (size_t)y * w * 4, (size_t)w * 4);
    MediaFrame* now = live_frame_new(s, 0);
    f->pip          = true;
    h->pip(h->ud, id, now);
    media_frame_unref(now);
}
