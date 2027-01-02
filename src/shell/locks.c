#include "marks.h"
#include "live.h"
#include "shelf.h"
#include "vault.h"
#include "pages_priv.h"
#include "window_priv.h"
#include "os.h"
#include <math.h>
#include <stdio.h>

#define MINUTE 60000.

static struct {
    int ask;
    bool all;
    bool asking;
} todo;

static const CRule rules[] = {
    R(SEL(CLASS("shut")), D(max_width, PX(420)), D(padding, PX(110), PX(24), PX(40)),
      D(text_align, KW(center))),
    R(SEL(CLASS("shut"), DESC, TAG(svg)), D(display, KW(block)), D(margin, PX(0), KW(auto)),
      D(color, GREY)),
    R(SEL(CLASS("shut"), DESC, TAG(h1)), D(margin, PX(14), PX(0), PX(6)),
      D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("shut"), DESC, TAG(p)), D(margin, PX(0)), D(color, GREY)),
    R(SEL(CLASS("shut"), DESC, TAG(form)), D(margin, PX(22), PX(0), PX(0)), D(display, KW(flex)),
      D(justify_content, KW(center))),
    R(SEL(CLASS("shut"), DESC, TAG(button)), D(font, KW(inherit)), D(border, NUM(0)),
      D(font_weight, NUM(500)), D(height, PX(34)), D(padding, PX(0), PX(18))),
    R(SEL(TAG(button), IS_(focus_visible)), D(outline, PX(3), KW(solid), RGBA(58, 139, 255, .45)),
      D(outline_offset, PX(2))),
};

static const u32 RECORDED =
    PERM_BIT(PERM_CAMERA) | PERM_BIT(PERM_MICROPHONE) | PERM_BIT(PERM_SCREEN);

/**
 * Return a space that can be locked.
 * @param i (int)
 * @return (Space*) NULL when it does not exist or has no lock
 */
static Space* locked(int i) {
    Settings* s = &app.prof.set;
    return i >= 0 && (size_t)i < s->spaces.n && s->spaces.p[i].lock ? &s->spaces.p[i] : NULL;
}

/**
 * Tell whether a space hides what it holds now.
 * @param i (int)
 * @return (bool)
 */
bool space_shut(int i) {
    const Space* s = locked(i);
    return s && !s->open;
}

/**
 * Tell whether what a space holds is to leave no trace in files and lists.
 * @param i (int)
 * @return (bool)
 */
bool space_quiet(int i) { return locked(i) != NULL; }

/**
 * Tell whether all spaces with some sign-ins have a property.
 * @param jar (int)
 * @param shut (bool) that they are shut, not only that they have a lock
 * @return (bool) false when no space has these sign-ins
 */
bool locks_hold(int jar, bool shut) {
    int n = 0;
    for (int i = 0; i < space_count(); i++) {
        if (space_jar(i) != jar)
            continue;
        if (shut ? !space_shut(i) : !locked(i))
            return false;
        n++;
    }
    return n > 0;
}

/**
 * Tell whether a tab may not be named now.
 * @param t (const Tab*)
 * @return (bool)
 */
bool tab_shut(const Tab* t) {
    return t->fav ? !t->jar_own && locks_hold(t->jar, true) : space_shut(t->space);
}

/**
 * Tell whether what a tab shows is to leave no trace in lists that any space can see.
 * @param t (const Tab*)
 * @return (bool)
 */
bool tab_quiet(const Tab* t) { return t->fav ? locks_hold(t->jar, false) : space_quiet(t->space); }

/**
 * Find a space that is not shut, for what has to open somewhere.
 * @param near (int) the last space before this one is best
 * @return (int) -1 when there is none
 */
int locks_elsewhere(int near) {
    for (int by = 1; by < space_count(); by++) {
        int i = (near + space_count() - by) % space_count();
        if (!space_shut(i))
            return i;
    }
    return -1;
}

/**
 * Take the page that stands in for a tab away.
 * @param w (Win*)
 * @return (void)
 */
void locks_uncover(Win* w) {
    Tab* t   = w->cover;
    w->cover = NULL;
    if (t)
        tab_bury(t);
}

/**
 * Put the page that stands in for a tab over a window, if the space on show is shut.
 * @param w (Win*)
 * @return (void)
 */
void locks_cover(Win* w) {
    if (!space_shut(w->space) || w->cover)
        return;
    w->drag.on    = false;
    w->tip_on     = false;
    Tab* t        = tab_make(w, S("about:locked"), S("Locked"));
    t->jar        = 0;
    t->jar_own    = true;
    t->fresh      = false;
    t->focus_page = true;
    w->cover      = t;
    w->tab_scroll = 0;
    w->press      = (HitId){0, 0};
}

/**
 * Find what is to be active behind the page once a hidden tab has closed itself, making an empty
 * tab if it was alone in its space.
 * @param w (Win*)
 * @param i (int) index of the tab that goes
 * @return (int) index of another one
 */
int locks_next(Win* w, int i) {
    for (int k = 0; k < (int)w->tabs.n; k++)
        if (k != i && w->tabs.p[k]->space == w->space && !w->tabs.p[k]->leaving)
            return k;
    const Tab* going = w->tabs.p[i];
    Tab* t           = tab_make(w, S("about:newtab"), S(""));
    tab_insert(w, t, -1);
    w->active = tabs_find(w, going);
    return tabs_find(w, t);
}

/**
 * Stop what a space that is shut shows, plays and records: nobody can see who is listening, and
 * videos in the small window would still show.
 * @param i (int)
 * @return (void)
 */
static void hush(int i) {
    for (size_t k = 0; space_shut(i) && k < app.wins.n; k++) {
        const Win* w = app.wins.p[k];
        for (size_t j = 0; j < w->tabs.n; j++) {
            Tab* t = w->tabs.p[j];
            AvInfo in;
            const u32 records = t->permits ? t->permits->recording & RECORDED : 0;
            if (records && tab_shut(t) && t->page)
                PG(page_stop_capture(tab_web_page(t), records));
            for (int left = 8; left > 0 && tab_shut(t) && playing_in(t, &in); left--) {
                if (in.pip)
                    player_do(t, NULL, AV_PIP, 0);
                if (in.paused)
                    break;
                player_do(t, NULL, AV_PAUSE, 0);
                if (w->closing || j >= w->tabs.n || w->tabs.p[j] != t)
                    return;
            }
        }
    }
}

/**
 * Show the windows of a space as it is now: shut or open.
 * @param i (int)
 * @return (void)
 */
static void show(int i) {
    archive_touch();
    if (app.live) {
        app.live->stale = true;
        app.live->told  = NULL;
    }
    for (size_t k = 0; k < app.wins.n; k++) {
        Win* w = app.wins.p[k];
        swipe_drop(w);
        if (w->peek && w->peek->space == i && space_shut(i))
            peek_expand(w, false);
        for (size_t j = 0; j < w->tabs.n; j++) {
            Tab* t = w->tabs.p[j];
            if (!tab_shut(t))
                continue;
            surface_free(t->thumb);
            surface_free(t->still);
            t->thumb = t->still = NULL;
        }
        if (w->space != i)
            continue;
        if (w->sw.on)
            switch_end(w, false);
        folder_edited(w);
        win_select(w, w->active);
        chrome_layout(w);
        chrome_settle(w);
        w->toast.until = MIN(w->toast.until, now_ms());
        win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    }
    hush(i);
    Win* f = app.wins.n ? app_front() : NULL;
    if (f && f->space == i && win_tab(f) && win_tab(f)->away)
        win_select(f, f->active);
}

/**
 * Shut a space that has a lock.
 * @param i (int)
 * @return (void)
 */
void locks_shut(int i) {
    Space* s = locked(i);
    if (!s || !s->open)
        return;
    s->open = false;
    marks_changed();
    show(i);
    app.seal_at = now_ms();
}

/**
 * Shut all spaces that have a lock, at once or as soon as no page is on the stack.
 * @return (void)
 */
void locks_all(void) {
    KEEP_APP;
    app_enter(app_home());
    todo.all = app.in_page > 0;
    for (int i = 0; !todo.all && i < (int)app.prof.set.spaces.n; i++)
        locks_shut(i);
    for (size_t i = 0; !todo.all && i < app.wins.n; i++)
        plat_window_flush(app.wins.p[i]);
    plat_wake();
}

/**
 * Have the owner of the computer asked, and open the space if the answer is right.
 * @param i (int)
 * @return (void)
 */
static void open_up(int i) {
    if (!space_shut(i) || todo.asking)
        return;
    char why[160];
    snprintf(why, sizeof why, tr("show the space \xE2\x80\x9C" STR_FMT "\xE2\x80\x9D"),
             STR_ARG(str_cut(space_name(i), 100)));
    todo.asking = true;
    bool ok     = secret_owner(why);
    todo.asking = false;
    Space* s    = locked(i);
    if (!ok || !s)
        return;
    s->open = true;
    marks_changed();
    s->used = wall_ms();
    show(i);
}

/**
 * Have a space opened by the next pump, which asks for the owner.
 * @param i (int)
 * @return (void)
 */
void locks_ask(int i) {
    todo.ask = i + 1;
    plat_wake();
}

/**
 * Shut the space that a window shows, or ask to open it.
 * @param w (Win*)
 * @return (void)
 */
void locks_toggle(Win* w) {
    if (w->cover)
        locks_ask(w->space);
    else
        locks_shut(w->space);
}

/**
 * Give a space a lock, or take it away.
 * @param w (Win*) for the message
 * @param i (int)
 * @param minutes (int) without use until it is shut; 0: no lock
 * @return (void)
 */
void locks_set(Win* w, int i, int minutes) {
    Settings* set = &app.prof.set;
    if (i < 0 || (size_t)i >= set->spaces.n || space_shut(i))
        return;
    Space* s  = &set->spaces.p[i];
    bool news = !s->lock != !minutes;
    s->lock   = (u16)CLAMP(minutes, 0, LOCK_MAX);
    s->open   = true;
    s->used   = wall_ms();
    spaces_changed();
    if (news) {
        archive_lock_changed();
        win_toast(w,
                  minutes ? "This space locks when it is not used, and when the Mac sleeps"
                          : "This space has no lock any more",
                  0);
    }
}

/**
 * Note that the user does something in a window, which keeps the space on show open.
 * @param w (const Win*)
 * @return (void)
 */
void locks_touch(const Win* w) {
    Space* s = w ? locked(w->space) : NULL;
    if (s)
        s->used = wall_ms();
}

/**
 * Do what was asked for, and shut what was not used for long enough.
 * @param now (f64) now_ms
 * @return (f64) when to look again
 */
f64 locks_pump(f64 now) {
    f64 next = INFINITY, wall = wall_ms();
    if (app.prof.incognito)
        return next;
    if (todo.all)
        locks_all();
    int ask  = todo.ask - 1;
    todo.ask = 0;
    if (ask >= 0)
        open_up(ask);
    for (int i = 0; i < (int)app.prof.set.spaces.n; i++) {
        hush(i);
        Space* s = locked(i);
        if (!s || !s->open)
            continue;
        s->used  = MIN(s->used, wall);
        f64 left = s->used + s->lock * MINUTE - wall;
        if (left <= 0)
            locks_shut(i);
        else
            next = MIN(next, now + left + 1);
    }
    next = MIN(next, jars_seal(now));
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        if (w->tabs.n && !w->closing && (w->cover != NULL) != space_shut(w->space))
            win_select(w, w->active);
    }
    return next;
}

/**
 * Tell whether a command makes sense while the space on show is shut.
 * @param cmd (int)
 * @return (bool)
 */
bool locks_allow(int cmd) {
    static const int fine[] = {CMD_NEW_WINDOW, CMD_NEW_PRIVATE,  CMD_CLOSE_WINDOW, CMD_QUIT,
                               CMD_ABOUT,      CMD_SPACE_NEXT,   CMD_SPACE_PREV,   CMD_SPACE_NEW,
                               CMD_SIDEBAR,    CMD_SIDEBAR_MODE, CMD_COMPACT,      CMD_LOCK_SPACE,
                               CMD_THEME_AUTO, CMD_THEME_LIGHT,  CMD_THEME_DARK,   CMD_UPDATE,
                               CMD_BAR,        CMD_FULL_PAGE};
    for (size_t i = 0; i < ARRAY_LEN(fine); i++)
        if (cmd == fine[i])
            return true;
    return cmd >= CMD_SPACE_1 && cmd < CMD_SPACE_1 + SPACE_MAX;
}

/**
 * Turn a command down in a window whose space is shut, and say why.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false: it can go on
 */
bool locks_refuse(Win* w, int cmd) {
    if (!w->cover || locks_allow(cmd))
        return false;
    win_toast(w, "This space is locked", 0);
    return true;
}

/**
 * Build the page that is shown in the place of a locked space, or note that it is to be opened.
 * @param act (bool) its button was pressed
 * @param o (Doc*)
 * @return (void)
 */
void page_locked(bool act, Doc* o) {
    const Win* w = NULL;
    for (size_t i = 0; i < app.wins.n && !w; i++)
        if (app.wins.p[i]->cover && app.wins.p[i]->cover->page == o->page)
            w = app.wins.p[i];
    int i = w ? w->space : app_front() ? app_front()->space : 0;
    if (!space_shut(i)) {
        pages_message(o->page, o->d, S("Nothing is locked here"),
                      S("This page stands in for a space while it is locked."));
        return;
    }
    if (act && w)
        locks_ask(i);
    o->more    = rules;
    o->nmore   = ARRAY_LEN(rules);
    Element* m = page_head(o, S("Locked"));
    el_set(m, A_class, S("shut"));
    glyph(m, IC_LOCK, 34);
    Buf b = {0};
    buf_printf(&b, tr("\xE2\x80\x9C" STR_FMT "\xE2\x80\x9D is locked"), STR_ARG(space_name(i)));
    say(m, T_h1, NULL, buf_str(&b));
    buf_free(&b);
    say(m, T_p, NULL,
        os_brand.meta_keys ? S("Its tabs are hidden until you unlock it with Touch ID or your "
                               "password.")
                           : S("Its tabs are hidden until you unlock it."));
    Element* form = add(m, T_form, NULL);
    el_set(form, A_action, S("about:locked"));
    act_form(form);
    Element* go = say(form, T_button, "btn", S("Unlock"));
    el_set(go, A_type, S("submit"));
    el_set(go, A_autofocus, S(""));
}
