#include "marks.h"
#include "pick.h"
#include "shelf.h"
#include "window_priv.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>

#define STEP_MAX 20

/**
 * Take down how a window is before something is done to its tabs.
 * @param w (Win*)
 * @return (PickStep*) for step_done or step_free
 */
PickStep* step_take(Win* w) {
    PickStep* s = xcalloc(1, sizeof *s);
    order_take(w, &s->was);
    order_forget(&s->was);
    s->active = win_behind(w) ? win_behind(w)->id : 0;
    return s;
}

/**
 * Keep what is known of a tab that is about to be closed or to lose its page.
 * @param s (PickStep*)
 * @param t (const Tab*)
 * @param shut (bool) it is closed
 * @return (void)
 */
void step_keep(PickStep* s, const Tab* t, bool shut) {
    vec_push(&s->gone, (PickGone){t->id, shut, tab_record(t)});
}

/**
 * Free a step.
 * @param s (PickStep*) or NULL
 * @return (void)
 */
void step_free(PickStep* s) {
    if (!s)
        return;
    step_free(s->before);
    free(s->said);
    order_free(&s->was);
    vec_free(&s->came);
    for (size_t i = 0; i < s->gone.n; i++)
        sess_tab_free(&s->gone.p[i].rec);
    vec_free(&s->gone);
    for (size_t i = 0; i < s->marks.n; i++)
        free(s->marks.p[i]);
    vec_free(&s->marks);
    free(s);
}

/**
 * Give the keyboard back to the page, or to the address of an empty tab, if the list only had it
 * while something was done to its tabs.
 * @param w (Win*)
 * @return (void)
 */
static void hand_back(Win* w) {
    if (!w->closing && pick_quiet(w) && w->focus == FOCUS_CHROME)
        win_focus(w, pages_is_new_tab(tab_url(win_tab(w))) ? FOCUS_ADDR : FOCUS_PAGE);
}

/**
 * Take the steps that a new one comes after, if their message is still there.
 * @param o (Win*) where the new one was done
 * @param w (const Win*) where its message appears
 * @return (PickStep*) or NULL
 */
static PickStep* earlier(Win* o, const Win* w) {
    PickStep* list = o->toast.undo == UNDO_PICK ? o->pick.step : NULL;
    if (!list)
        return NULL;
    o->pick.step = NULL;
    int left     = STEP_MAX - 1;
    for (PickStep* s = list; s; s = s->before) {
        if (o != w && !s->home && !s->window_gone)
            s->home = o;
        if (s->home == w)
            s->home = NULL;
        if (!--left) {
            step_free(s->before);
            s->before = NULL;
        }
    }
    return list;
}

/**
 * Say what was done and offer to take it back.
 * @param w (Win*) where the message appears
 * @param s (PickStep*) the window keeps it; or NULL: it cannot be taken back
 * @param fmt (const char*) as for printf
 * @return (void)
 */
void step_done(Win* w, PickStep* s, const char* fmt, ...) {
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (s)
        s->before = earlier(s->home ? s->home : w, w);
    pick_forget(w);
    if (s && s->home) {
        pick_forget(s->home);
        hand_back(s->home);
        if (s->home->closing) {
            s->home        = NULL;
            s->window_gone = true;
        }
    }
    hand_back(w);
    if (w->closing) {
        step_free(s);
        return;
    }
    const Win* o = s && s->home ? s->home : w;
    if (s)
        s->now = win_behind(o) ? win_behind(o)->id : 0;
    w->pick.step  = s;
    Str whole     = str_cut(str_c(text), sizeof text - 4);
    text[whole.n] = 0;
    if (s)
        s->said = str_dupz(str_c(text));
    win_toast(w, text, s ? UNDO_PICK : 0);
}

/**
 * Drop what could be taken back.
 * @param w (Win*)
 * @return (void)
 */
void pick_forget(Win* w) {
    step_free(w->pick.step);
    w->pick.step = NULL;
    if (w->toast.undo == UNDO_PICK) {
        w->toast.undo = 0;
        win_dirty(w, DIRTY_UI);
    }
}

/**
 * Have Undo leave out a closed tab that has come back in another way.
 * @param tab (int) Tab.id that it had
 * @return (void)
 */
void pick_returned(int tab) {
    for (size_t i = 0; tab && i < app.wins.n; i++) {
        PickStep* s = app.wins.p[i]->pick.step;
        for (; s; s = s->before)
            for (size_t k = s->gone.n; k-- > 0;)
                if (s->gone.p[k].shut && s->gone.p[k].id == tab) {
                    sess_tab_free(&s->gone.p[k].rec);
                    vec_remove(&s->gone, k);
                }
    }
}

/**
 * Have what was moved out of a window that closes go to a new one when that is taken back.
 * @param w (const Win*)
 * @return (void)
 */
void pick_homeless(const Win* w) {
    for (size_t i = 0; i < app.wins.n; i++) {
        for (PickStep* s = app.wins.p[i]->pick.step; s; s = s->before)
            if (s->home == w) {
                s->home        = NULL;
                s->window_gone = true;
            }
    }
}

/**
 * Tell whether a lock covers what a step is about.
 * @param w (const Win*) with the message
 * @param s (const PickStep*)
 * @return (bool)
 */
static bool covered(const Win* w, const PickStep* s) {
    return s->home ? s->home->cover != NULL : w->cover && !s->window_gone;
}

/**
 * Drop it once its message is gone, or when a lock covers what it is about.
 * @param w (Win*)
 * @param now (f64) now_ms()
 * @return (f64) when to look again
 */
f64 pick_expire(Win* w, f64 now) {
    if (!w->pick.step)
        return INFINITY;
    if (w->toast.undo == UNDO_PICK && now < w->toast.until && !covered(w, w->pick.step))
        return w->toast.until + 1;
    pick_forget(w);
    return INFINITY;
}

/**
 * Show a tab that does not go, if the active one is about to: an empty one if none is left in the
 * space.
 * @param w (Win*)
 * @return (void)
 */
void step_other(Win* w) {
    if (w->cover && win_behind(w)->leaving) {
        w->active = locks_next(w, w->active);
        split_lead(win_behind(w));
    }
    for (int i = 0; i < 3 && !w->closing && win_behind(w)->leaving; i++)
        win_step_off(w, true);
}

/**
 * Show a tab that is not chosen, if the active one is and is about to go.
 * @param w (Win*)
 * @param s (PickStep*)
 * @return (void)
 */
void step_aside(Win* w, PickStep* s) {
    Tabs v     = {0};
    int newest = 0;
    for (size_t k = 0; k < w->tabs.n; k++)
        newest = MAX(newest, w->tabs.p[k]->id);
    pick_tabs(w, &v);
    for (size_t k = 0; k < v.v.n; k++)
        v.v.p[k]->leaving = true;
    for (int i = 0; i < 3 && !w->closing && (!i || win_behind(w)->leaving); i++) {
        step_other(w);
        if (!w->closing)
            win_focus(w, FOCUS_CHROME);
    }
    for (size_t k = 0; k < v.v.n; k++)
        v.v.p[k]->leaving = false;
    vec_free(&v.v);
    const Tab* now = win_behind(w);
    if (now && now->id > newest && pages_is_new_tab(tab_url(now)))
        s->filler = now->id;
}

/**
 * Take the focus from the page on the screen of a window that loses all its tabs.
 * @param w (Win*)
 * @return (void)
 */
void step_leave(Win* w) {
    Tab* t = win_behind(w);
    if (t && t->page && !app.in_page)
        PG(page_mouse_leave(t->page); page_focus(t->page, false));
}

/**
 * Show the active tab of a window after its tabs were put in order, if that is another one, or in
 * another space, than what is on the screen, and an empty one when there is none.
 * @param w (Win*)
 * @return (void)
 */
void step_show(Win* w) {
    Tab* t = win_behind(w);
    if (w->closing)
        return;
    if (!t) {
        win_open(w, S(""), true, -1);
        return;
    }
    bool same = t->fav ? tab_shown(w, split_head(t)) : t->space == w->space;
    if (!same || (!t->page && !t->away))
        win_select(w, w->active);
}

/**
 * Order numbers, for qsort and bsearch.
 * @param a (const void*) int*
 * @param b (const void*) int*
 * @return (int)
 */
static int by_number(const void* a, const void* b) {
    int x = *(const int*)a, y = *(const int*)b;
    return (x > y) - (x < y);
}

/**
 * Tell whether an entry of the archive is one of the tabs that come back.
 * @param c (ClosedTab*)
 * @param ud (void*) Ids* of these, in order
 * @return (bool)
 */
static bool comes_back(ClosedTab* c, void* ud) {
    const Ids* ids = ud;
    return c->tab && bsearch(&c->tab, ids->p, ids->n, sizeof *ids->p, by_number);
}

/**
 * Take the tabs that a step has closed out of the archive, as they are back.
 * @param s (const PickStep*)
 * @return (void)
 */
static void not_closed(const PickStep* s) {
    Ids ids        = {0};
    ClosedList out = {0};
    for (size_t i = 0; i < s->gone.n; i++)
        if (s->gone.p[i].shut)
            vec_push(&ids, s->gone.p[i].id);
    if (ids.n) {
        qsort(ids.p, ids.n, sizeof *ids.p, by_number);
        archive_forget(comes_back, &ids, &out);
    }
    archive_drop_list(&out);
    vec_free(&ids);
}

/**
 * Tell whether a tab is among those of a list that stand in another window now.
 * @param l (const Order*)
 * @param w (const Win*) the window of the list
 * @param o (const Win*) the other one
 * @return (bool) and marks them with Tab.leaving
 */
static bool mark_strays(const Order* l, const Win* w, const Win* o) {
    bool any = false;
    for (size_t i = 0; i < l->items.n; i++)
        for (int k = 0; k < l->items.p[i].n; k++) {
            Tab* t = l->items.p[i].page[k].t;
            if (t->win == o && o != w)
                any = t->leaving = true;
        }
    return any;
}

/**
 * Take all marks for leaving from the tabs of a window.
 * @param w (Win*)
 * @return (void)
 */
static void stay(Win* w) {
    for (size_t i = 0; i < w->tabs.n; i++)
        w->tabs.p[i]->leaving = false;
}

/**
 * Tell whether every tab of a window but its favorites leaves it.
 * @param w (const Win*)
 * @return (bool)
 */
static bool all_leave(const Win* w) {
    for (size_t i = 0; i < w->tabs.n; i++)
        if (!w->tabs.p[i]->fav && !w->tabs.p[i]->leaving)
            return false;
    return true;
}

/**
 * Get all windows ready to give tabs of a list back: they show others.
 * @param l (const Order*) with its tabs
 * @param w (const Win*)
 * @return (void)
 */
static void make_way(const Order* l, const Win* w) {
    for (size_t i = app.wins.n; i-- > 0;) {
        Win* o = i < app.wins.n ? app.wins.p[i] : NULL;
        if (!o || !mark_strays(l, w, o))
            continue;
        if (o->peek)
            peek_close(o);
        if (all_leave(o))
            step_leave(o);
        else
            step_other(o);
        stay(o);
    }
}

/**
 * Take the tabs of a list out of all other windows; one that was made for them closes.
 * @param l (const Order*) with its tabs
 * @param w (Win*) gets them next
 * @param s (const PickStep*)
 * @param done (Wins*) those that are empty now
 * @return (void)
 */
static void take_strays(const Order* l, Win* w, const PickStep* s, Wins* done) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* o = app.wins.p[i];
        if (!mark_strays(l, w, o))
            continue;
        stay(o);
        Order left = {0};
        pick_clear(o);
        order_take(o, &left);
        order_drop(&left, l, &s->came);
        order_apply(o, &left);
        order_free(&left);
        if (order_empty(o) && !s->host_stays)
            vec_push(done, o);
    }
}

/**
 * Make closed tabs again and put them at the end of the window for now: they have the ids they had.
 * @param w (Win*)
 * @param s (const PickStep*)
 * @return (void)
 */
static void wake_closed(Win* w, const PickStep* s) {
    Tabs here = {0};
    for (size_t i = 0; i < s->gone.n; i++) {
        const PickGone* g = &s->gone.p[i];
        Tab* t            = g->shut ? NULL : tab_with_id(g->id);
        if (g->shut) {
            t     = tab_from(w, &g->rec);
            t->id = g->id;
            vec_push(&here.v, t);
        } else if (t && tab_off(t)) {
            set_z(&t->url, str_c(g->rec.url));
            set_z(&t->title, str_c(g->rec.title));
            sleep_restore(t, &g->rec);
            t->read_again  = g->rec.reader;
            t->icon_sought = false;
            addr_sync(t);
        }
    }
    not_closed(s);
    if (here.v.n)
        tabs_take(w, here.v.p, here.v.n);
    vec_free(&here.v);
}

/**
 * Remove the bookmarks that a step has added.
 * @param s (const PickStep*)
 * @return (void)
 */
static void drop_marks(const PickStep* s) {
    if (!s->marks.n)
        return;
    Map added = {0};
    size_t n  = 0;
    for (size_t i = 0; i < s->marks.n; i++)
        map_set(&added, str_c(s->marks.p[i]), (void*)1);
    for (size_t i = app.prof.marks.n; i-- > 0;) {
        Bookmark* m = &app.prof.marks.p[i];
        if (*m->url && !m->level && map_has(&added, str_c(m->url))) {
            map_del(&added, str_c(m->url));
            free(m->url);
            free(m->title);
            m->url = NULL;
        }
    }
    for (size_t i = 0; i < app.prof.marks.n; i++)
        if (app.prof.marks.p[i].url)
            app.prof.marks.p[n++] = app.prof.marks.p[i];
    app.prof.marks.n = n;
    map_free(&added);
    profile_save_marks(&app.prof);
    marks_changed();
}

/**
 * Show the tab that was active before the step, if another took its place because of it, and close
 * the empty one that did.
 * @param w (Win*)
 * @param s (const PickStep*)
 * @return (void)
 */
static void show_again(Win* w, const PickStep* s) {
    const Tab *was = tab_with_id(s->active), *on = win_behind(w);
    if (was && was->win == w && (s->window_gone || on->id == s->now))
        win_select(w, tabs_find(w, was));
    else
        step_show(w);
    Tab* f = tab_with_id(s->filler);
    if (!w->closing && f && f->win == w && f != win_behind(w) && w->tabs.n > 1 && !f->addr_dirty &&
        !f->split && pages_is_new_tab(tab_url(f)))
        win_close_tab(w, tabs_find(w, f));
}

/**
 * Put all tabs back to where a step found them.
 * @param w (Win*)
 * @param s (PickStep*)
 * @return (void)
 */
static void stand_again(Win* w, PickStep* s) {
    Wins done   = {0};
    Order first = {0};
    wake_closed(w, s);
    order_copy(&s->was, &first);
    order_find(&first, w, s->folder);
    make_way(&first, w);
    order_free(&first);
    if (order_find(&s->was, w, s->folder)) {
        take_strays(&s->was, w, s, &done);
        order_apply(w, &s->was);
        chrome_layout(w);
        chrome_settle(w);
    }
    for (size_t i = 0; i < done.n; i++)
        plat_window_close(done.p[i]);
    for (size_t i = app.wins.n; s->host_stays && i-- > 0;)
        if (i < app.wins.n && order_empty(app.wins.p[i]))
            step_show(app.wins.p[i]);
    vec_free(&done);
}

/**
 * Offer to take back the step before the one that has just been taken back.
 * @param w (Win*) where that one was done
 * @param s (PickStep*) the one before
 * @param reopened (bool) w is new, in the place of one that had closed
 * @return (void)
 */
static void offer_before(Win* w, PickStep* s, bool reopened) {
    if (w->closing) {
        step_free(s);
        return;
    }
    if (reopened)
        s->window_gone = false;
    if (s->home == w)
        s->home = NULL;
    w->pick.step = s;
    win_toast(w, s->said, UNDO_PICK);
}

/**
 * Take back what was last done to the chosen tabs.
 * @param w (Win*) with the message about it
 * @return (void)
 */
void pick_undo(Win* w) {
    PickStep* s = w->pick.step;
    if (!s || app.in_page || covered(w, s))
        return;
    w->pick.step   = NULL;
    w->toast.undo  = 0;
    w->toast.until = now_ms();
    win_dirty(w, DIRTY_UI);
    pick_clear(w);
    if (w->peek)
        peek_close(w);
    if (s->home) {
        w = s->home;
        pick_clear(w);
        if (w->peek)
            peek_close(w);
    }
    PickStep* before = s->before;
    bool reopened    = false;
    s->before        = NULL;
    if (!w->closing && s->was.items.n) {
        reopened = s->window_gone;
        if (reopened)
            w = win_new(&s->frame, false);
        stand_again(w, s);
        if (w->tabs.n)
            show_again(w, s);
        else if (!w->closing)
            win_open(w, S(""), true, -1);
        favs_fit();
    }
    drop_marks(s);
    if (!w->closing)
        access_say(w, tr("Undone"));
    step_free(s);
    if (before)
        offer_before(w, before, reopened);
}
