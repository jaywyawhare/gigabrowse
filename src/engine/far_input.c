#include "far.h"

/**
 * Tell whether a page has the keys, or a frame somewhere in it.
 * @param f (const Far*)
 * @return (bool)
 */
bool far_on_path(const Far* f) {
    const Far* root = far_root(f);
    if (!root->tab)
        return f == root;
    for (const Page* p = far_typing(root->p); p; p = p->parent)
        if (p->far == f)
            return true;
    return false;
}

typedef struct Wanted {
    u32 number;
    Far* f;
} Wanted;

/**
 * Stop at the page with a number.
 * @param f (Far*)
 * @param ud (void*) Wanted
 * @return (bool)
 */
static bool is_wanted(Far* f, void* ud) {
    Wanted* w = ud;
    if (f->number == w->number)
        w->f = f;
    return !w->f;
}

/**
 * Find a page of a tab by its number.
 * @param top (const Page*)
 * @param number (u32)
 * @return (Far*) or NULL
 */
Far* far_numbered(const Page* top, u32 number) {
    Wanted w = {.number = number};
    far_each(top, is_wanted, &w);
    return w.f;
}

/**
 * Return the page of a tab, or of a frame in it, that has the keys.
 * @param top (Page*) that is far
 * @return (Page*)
 */
Page* far_typing(Page* top) {
    const FarTab* t = top->far->tab;
    const Far* f    = t && t->focus != top->far->number ? far_numbered(top, t->focus) : NULL;
    return f ? f->p : top;
}

/**
 * Find the hole that a frame shows in.
 * @param f (const Far*) in the frame
 * @return (const FarHole*) or NULL
 */
static const FarHole* hole_of(const Far* f) {
    const Far* up = far_up(f);
    for (u32 i = 0; up && i < up->holes.n; i++)
        if (up->holes.p[i].serial == f->frame)
            return &up->holes.p[i];
    return NULL;
}

/**
 * Turn a place in a page into one in its tab, by where its frame was seen last.
 * @param f (const Far*)
 * @param x (f32*) points of the view
 * @param y (f32*)
 * @return (void)
 */
void far_place(const Far* f, f32* x, f32* y) {
    const FarHole* h = hole_of(f);
    const f32 dpr    = f->p->dpr;
    if (!h)
        return;
    const f32 px = *x * dpr, py = *y * dpr;
    *x = (h->at.a * px + h->at.c * py + h->at.e) / dpr;
    *y = (h->at.b * px + h->at.d * py + h->at.f) / dpr;
    far_place(far_up(f), x, y);
}

/**
 * Turn a rectangle in a page into one in its tab, by where its frame was seen last, and cut it to
 * what is seen of each frame around it.
 * @param f (const Far*)
 * @param r (Rect*) points of the view
 * @return (bool) false: none of it is seen
 */
bool far_place_seen(const Far* f, Rect* r) {
    for (; far_up(f); f = far_up(f)) {
        const FarHole* h = hole_of(f);
        const f32 dpr    = f->p->dpr;
        if (!h)
            return false;
        const f32 px = r->x * dpr, py = r->y * dpr;
        const f32 x  = h->at.a * px + h->at.c * py + h->at.e;
        const f32 y  = h->at.b * px + h->at.d * py + h->at.f;
        const f32 x0 = MAX(x, h->clip.x), y0 = MAX(y, h->clip.y),
                  x1 = MIN(x + r->w * dpr, h->clip.x + h->clip.w),
                  y1 = MIN(y + r->h * dpr, h->clip.y + h->clip.h);
        if (!(x1 > x0 && y1 > y0))
            return false;
        *r = (Rect){x0 / dpr, y0 / dpr, (x1 - x0) / dpr, (y1 - y0) / dpr};
    }
    return true;
}

/**
 * Send an event to a page and remember it, as the page may say that it is for a frame.
 * @param f (Far*)
 * @param m (FmMouse)
 * @return (void)
 */
void far_mouse_send(Far* f, FmMouse m) {
    m.number                                   = ++f->nevents ? f->nevents : ++f->nevents;
    f->events[m.number % ARRAY_LEN(f->events)] = m;
    if (m.what == FAR_DOWN && f->pr->b->apart && far_has_frames(top_of(f->p)))
        far_tab(f)->clicked = true;
    far_send(f, FM_MOUSE, &m);
}

/**
 * Tell whether the user sees a frame in some place, by the picture that is on the screen.
 * @param f (const Far*) in the frame
 * @param m (const FmMouse*) in points of the page around it
 * @return (bool)
 */
static bool is_seen_at(const Far* f, const FmMouse* m) {
    const FarHole* h = hole_of(f);
    const f32 x = far_real(m->x) * f->p->dpr, y = far_real(m->y) * f->p->dpr;
    return h && x >= h->clip.x - 1 && y >= h->clip.y - 1 && x <= h->clip.x + h->clip.w + 1 &&
           y <= h->clip.y + h->clip.h + 1;
}

/**
 * The mouse is on another page of the tab than before: the one that it was on hears that it has
 * left, and the host sees the pointer that the new one wants.
 * @param f (Far*) where it is now
 * @return (void)
 */
static void moved_to(Far* f) {
    FarTab* t         = far_tab(f);
    const PageHost* h = far_host(f);
    Far* was          = far_numbered(top_of(f->p), t->over);
    if (was == f)
        return;
    if (was && far_up(was) && !was->pr->lost) {
        const Far* in = f;
        while (in && in != was)
            in = far_up(in);
        if (!in)
            far_send(was, FM_MOUSE, &(FmMouse){.what = FAR_LEAVE});
    }
    t->over = f->number;
    if (h->cursor)
        h->cursor(h->ud, (int)f->state.cursor);
}

/**
 * Return the frame of another process that a page says the mouse is on, if the user sees it there.
 * @param f (const Far*) the page around it
 * @param frame (u32)
 * @param m (const MouseInfo*) in points of f
 * @return (Far*) or NULL
 */
Far* far_under(const Far* f, u32 frame, const MouseInfo* m) {
    Far* c          = far_in(f, frame);
    const FmMouse e = {.x = far_bits(m->x), .y = far_bits(m->y)};
    return c && !c->leaving && is_seen_at(c, &e) ? c : NULL;
}

/**
 * Note which page of a tab a drag is over now; the one that it was over hears that it has left.
 * @param top (Far*)
 * @param f (Far*) or NULL: none
 * @return (void)
 */
void far_drag_over(Far* top, Far* f) {
    FarTab* t = f || top->tab ? far_tab(top) : NULL;
    if (!t)
        return;
    Far* was   = far_numbered(top->p, t->dragged);
    t->dragged = f ? f->number : 0;
    if (was && was != f && !was->pr->lost)
        far_post(was, (FmCall){.what = FAR_DRAG, .a = 1, .text = S("0\n")});
}

/**
 * A page says which of its frames an event is for.
 * @param f (Far*)
 * @param frame (u32) 0: the mouse is on the page itself
 * @param bytes (Str) FarPass
 * @return (bool) false: that is no answer
 */
bool far_passed(Far* f, u32 frame, Str bytes) {
    Pack p    = {.in = bytes};
    FarPass x = {0};
    far_pack_pass(&p, &x);
    if (p.bad)
        return false;
    if (!frame) {
        moved_to(f);
        return true;
    }
    Far* c       = far_in(f, frame);
    FmMouse* had = &f->events[x.event % ARRAY_LEN(f->events)];
    if (!c || c->leaving || !x.event || had->number != x.event)
        return true;
    FmMouse m   = *had;
    had->number = 0;
    if (m.what == FAR_DOWN && !is_seen_at(c, &m))
        return true;
    if (m.what == FAR_DOWN || (m.what == FAR_UP && is_seen_at(c, &m)))
        c->acted = now_ms();
    m.x = far_bits(x.x);
    m.y = far_bits(x.y);
    moved_to(c);
    far_mouse_send(c, m);
    return true;
}

/**
 * Give the keys to a page of a tab.
 * @param f (Far*)
 * @return (void)
 */
static void focus(Far* f) {
    const Page* was   = far_typing(top_of(f->p));
    far_tab(f)->focus = f->number;
    for (; was && was->parent && was->far && !far_on_path(was->far); was = was->parent)
        far_post(was->far, (FmCall){.what = FAR_TAB, .c = TAB_CLEAR});
    far_frames_view(top_of(f->p));
}

/**
 * Tell whether a page may take the keys: it has them, is that of the tab, or was used last.
 * @param f (const Far*)
 * @return (bool)
 */
static bool may_take_keys(const Far* f) {
    const Page* has = far_typing(top_of(f->p));
    return !far_up(f) || far_on_path(f) ||
           (far_acted(f) && (!has->far || f->acted >= has->far->acted));
}

/**
 * A page says that a frame of it has the focus now, or it itself.
 * @param f (Far*)
 * @param frame (u32) 0: itself
 * @param bytes (Str) u32: 0, or 1 + forward when the Tab key brings it there
 * @return (bool) false: that is not what a page says
 */
bool far_focused(Far* f, u32 frame, Str bytes) {
    Far* to = frame ? far_in(f, frame) : f;
    u32 how;
    if (bytes.n != sizeof how)
        return false;
    memcpy(&how, bytes.p, sizeof how);
    if (!to || to->leaving || how > 2)
        return true;
    const bool had = far_on_path(f);
    if (frame && far_on_path(to) && !how)
        return true;
    if (!may_take_keys(f)) {
        if (frame)
            far_post(f, (FmCall){.what = FAR_TAB, .c = TAB_CLEAR});
        return true;
    }
    focus(to);
    for (const Far* c = f; !had && far_up(c); c = far_up(c))
        far_post(far_up(c), (FmCall){.what = FAR_FRAME, .a = c->frame, .b = NEWS_FOCUS});
    if (how)
        far_post(to, (FmCall){.what = FAR_TAB_IN, .a = how - 1});
    return true;
}

/**
 * Wait until all pages have said where a click went, so that the keys after it follow.
 * @param top (Page*) that is far
 * @return (void)
 */
void far_keys_wait(Page* top) {
    enum { DEEP = 12 };

    FarTab* t = top->far ? top->far->tab : NULL;
    if (!t || !t->clicked)
        return;
    t->clicked = false;
    engine_enter(top->b);
    const Page* before = NULL;
    for (int i = 0; i < DEEP && top->far && !top->dead; i++) {
        Page* p = i ? far_typing(top) : top;
        if (p == before || !far_call(p, (FmCall){.what = FAR_KEY_TAKEN}, NULL, NULL, 0))
            break;
        before = p;
    }
    engine_leave(top->b);
}

/**
 * Ask a page about the Tab key.
 * @param f (Far*)
 * @param frame (u32) that has the focus, or 0
 * @param forward (bool)
 * @param what (FarTabDo)
 * @return (bool) the focus goes on outside of it; false also when there is no answer
 */
static bool tab(Far* f, u32 frame, bool forward, FarTabDo what) {
    FmResult r;
    return far_call(f->p, (FmCall){.what = FAR_TAB, .a = frame, .b = forward, .c = what}, &r, NULL,
                    0) &&
           r.a;
}

/**
 * page_tab_out of a tab that is far.
 * @param top (Page*)
 * @param forward (bool)
 * @return (bool)
 */
bool far_tab_out(Page* top, bool forward) {
    FmResult r;
    far_keys_wait(top);
    Page* p = top->far ? far_typing(top) : top;
    if (p == top)
        return far_call(top, (FmCall){.what = FAR_TAB_OUT, .a = forward}, &r, NULL, 0) && r.a;
    bool out = true;
    engine_enter(top->b);
    for (u32 frame = 0; out && p && !p->dead && p->far; p = p->parent) {
        const u32 own = p->far->frame;
        out           = tab(p->far, frame, forward, TAB_LOOK);
        frame         = own;
    }
    p = top->far ? far_typing(top) : NULL;
    if (out && p && p->far)
        tab(p->far, 0, forward, TAB_CLEAR);
    if (out && top->far) {
        tab(top->far, 0, forward, TAB_CLEAR);
        if (top->far)
            focus(top->far);
    }
    engine_leave(top->b);
    return out;
}

/**
 * Go to the next stop of a tab whose keys are in a frame, or to that before it.
 * @param top (Page*)
 * @param forward (bool)
 * @return (void)
 */
void far_tab_step(Page* top, bool forward) {
    const Str cmd = forward ? S("insertTab") : S("insertBacktab");
    Page* p       = far_typing(top);
    bool out      = true;
    engine_enter(top->b);
    if (!tab(p->far, 0, forward, TAB_LOOK)) {
        if (p->far)
            far_call(p, (FmCall){.what = FAR_EDIT, .text = cmd}, NULL, NULL, 0);
        out = false;
    }
    while (out && p->parent && !p->dead && p->far) {
        const u32 frame = p->far->frame;
        tab(p->far, 0, forward, TAB_CLEAR);
        p = p->parent;
        if (!p->far)
            break;
        focus(p->far);
        out = tab(p->far, frame, forward, TAB_GO);
    }
    engine_leave(top->b);
}

/**
 * page_edit_command of a tab that is far.
 * @param top (Page*)
 * @param cmd (Str)
 * @return (bool) false when it is cancelOperation and there was nothing to cancel
 */
bool far_command(Page* top, Str cmd) {
    FmResult r;
    const bool on = str_eq(cmd, S("insertTab"));
    far_keys_wait(top);
    if (!top->far)
        return true;
    Page* p       = far_typing(top);
    p->far->acted = now_ms();
    if (p != top && (on || str_eq(cmd, S("insertBacktab")))) {
        far_tab_step(top, on);
        return true;
    }
    return !far_call(p, (FmCall){.what = FAR_EDIT, .text = cmd}, &r, NULL, 0) || r.a;
}

typedef struct Search {
    VEC(Page*) p;
    Str text;
    u32 how;
} Search;

/**
 * Note a page to be searched.
 * @param f (Far*)
 * @param ud (void*) Search
 * @return (bool)
 */
static bool note_page(Far* f, void* ud) {
    vec_push(&((Search*)ud)->p, f->p);
    return true;
}

enum { FIND_FORWARD = 1 };

/**
 * Search a page.
 * @param s (const Search*)
 * @param i (size_t)
 * @param how (u32) of FAR_FIND
 * @param index (int*) from 1 on
 * @return (int) how many matches it has
 */
static int find_in(const Search* s, size_t i, u32 how, int* index) {
    FmResult r;
    Page* p = s->p.p[i];
    const bool ok =
        !p->dead && p->far &&
        far_call(p, (FmCall){.what = FAR_FIND, .a = how, .text = s->text}, &r, NULL, 2000);
    *index = ok ? (int)MIN(r.b, 1000000) : 0;
    return ok ? (int)MIN(r.a, 1000000) : 0;
}

/**
 * page_find of a tab that is far: from the last match of one page it goes on to the next page that
 * has any.
 * @param top (Page*)
 * @param text (Str)
 * @param how (u32) of FAR_FIND
 * @param index (int*)
 * @return (int)
 */
int far_find(Page* top, Str text, u32 how, int* index) {
    Search s = {.text = text, .how = how};
    int none = 0, was, at, total = 0, before = 0;
    index  = index ? index : &none;
    *index = 0;
    if (!far_has_frames(top)) {
        vec_push(&s.p, top);
        total = find_in(&s, 0, how, index);
        vec_free(&s.p);
        return total;
    }
    engine_enter(top->b);
    far_each(top, note_page, &s);
    FarTab* t   = far_tab(top->far);
    const int n = (int)s.p.n, step = how & FIND_FORWARD ? 1 : n - 1;
    int now     = CLAMP(t->found, 0, n - 1);
    int* counts = xcalloc((size_t)n, sizeof *counts);
    find_in(&s, (size_t)now, how | FAR_FIND_COUNT, &was);
    for (int i = 0; i < n; i++) {
        counts[i] = find_in(&s, (size_t)i, how | FAR_FIND_COUNT, &at);
        total += counts[i];
    }
    if (total && top->far) {
        const bool ends = !counts[now] || (how & FIND_FORWARD ? was == counts[now] : was == 1);
        if (ends) {
            const int from = now;
            do
                now = (now + step) % n;
            while (!counts[now] && now != from);
            if (now != from && s.p.p[from]->far)
                far_post(s.p.p[from]->far, (FmCall){.what = FAR_FIND_CLEAR});
        }
        find_in(&s, (size_t)now, how, &at);
        for (int i = 0; i < now; i++)
            before += counts[i];
        *index = before + at;
        if (top->far && top->far->tab)
            top->far->tab->found = now;
    }
    free(counts);
    vec_free(&s.p);
    engine_leave(top->b);
    return total;
}

/**
 * End the search in a page.
 * @param f (Far*)
 * @param ud (void*)
 * @return (bool)
 */
bool far_find_clear(Far* f, void* ud) {
    UNUSED(ud);
    if (f->tab)
        f->tab->found = 0;
    far_post(f, (FmCall){.what = FAR_FIND_CLEAR});
    return true;
}
