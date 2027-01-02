#include "danger.h"
#include "permit.h"
#include "sandbox.h"
#include "window_priv.h"
#include "web.h"
#include <math.h>

enum { CONTEXTS_MAX = 64, FIRST_CONTEXT = 2 };

static App apps[FIRST_CONTEXT + CONTEXTS_MAX];
static App* ahead = apps;
App* app_now      = apps;

/**
 * Make an App the one at work; that a page is on the stack goes for both.
 * @param a (App*) NULL or one that has ended: app_home()
 * @return (App*) the one before
 */
App* app_enter(App* a) {
    App* was = app_now;
    if (!a || (a != apps && !a->b))
        a = apps;
    if (a == was)
        return was;
    a->in_page = was->in_page;
    app_now    = a;
    if (a->b)
        web_rt_use(browser_runtime(a->b));
    return was;
}

/**
 * Cleanup function of KEEP_APP.
 * @param a (App**)
 * @return (void)
 */
void app_back(App** a) { app_enter(*a); }

/**
 * Return the App of the ordinary windows.
 * @return (App*)
 */
App* app_home(void) { return apps; }

/**
 * Return the App of the private windows, or NULL when there are none.
 * @return (App*)
 */
App* app_private(void) { return apps[1].b ? &apps[1] : NULL; }

/**
 * Return the App after another one, for EACH_APP.
 * @param a (const App*)
 * @return (App*) or NULL
 */
App* app_next(const App* a) {
    for (size_t i = (size_t)(a - apps) + 1; i < ARRAY_LEN(apps); i++)
        if (apps[i].b)
            return &apps[i];
    return NULL;
}

/**
 * Return the App of the window in front.
 * @return (App*)
 */
App* app_ahead(void) {
    if (ahead != apps && !ahead->wins.n)
        ahead = apps;
    if (ahead == apps && !apps->wins.n)
        EACH_APP(a)
    if (a->wins.n)
        return a;
    return ahead;
}

/**
 * Note that a window of the App at work came to the front.
 * @return (void)
 */
void app_lead(void) { ahead = app_now; }

static void app_over(App* p);

/**
 * Step the pages and timers of all windows, and end private browsing after its last window.
 * @param budget_ms (f64)
 * @return (f64) when to call again, in now_ms() time
 */
f64 apps_pump(f64 budget_ms) {
    f64 next = INFINITY;
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        f64 t = app_pump(budget_ms);
        next  = MIN(next, t);
    }
    for (size_t i = 1; i < ARRAY_LEN(apps); i++) {
        App* p         = &apps[i];
        const bool out = p->b && (!p->context || p->ends);
        if (out && !p->wins.n && !p->dead.n && !p->dead_wins.n && !p->in_page)
            app_over(p);
    }
    handoff_look();
    return next;
}

/**
 * Copy the settings that are about the browser and not about a site.
 * @param to (Settings*)
 * @param from (const Settings*)
 * @return (bool) something was different
 */
static bool settings_copy(Settings* to, const Settings* from) {
    bool changed = false;
#define COPY(field)                                                                                \
    do {                                                                                           \
        changed |= to->field != from->field;                                                       \
        to->field = from->field;                                                                   \
    } while (0)
    COPY(engine);
    COPY(bookmarks_bar);
    COPY(restore);
    COPY(same_tabs);
    COPY(theme);
    COPY(sidebar);
    COPY(side_hidden);
    COPY(side_w);
    COPY(block);
    COPY(tab_recent);
    COPY(text);
    COPY(compact);
    COPY(clock);
    COPY(reader_theme);
    COPY(reader_size);
    COPY(reader_sans);
    COPY(sleep);
    COPY(save_energy);
    COPY(print.paper);
    COPY(print.margins);
    COPY(print.headers);
    COPY(print.grounds);
    COPY(print.two_sided);
    COPY(print.on_paper);
    for (size_t i = 0; i < ARRAY_LEN(to->print.margin); i++)
        COPY(print.margin[i]);
    COPY(archive);
    COPY(tidy_after);
    COPY(danger);
    COPY(danger_fresh);
    COPY(only_encrypted);
    COPY(vault_offer);
    COPY(keep_copies);
    COPY(keep_told);
    COPY(vault_lock);
    COPY(gen_length);
    COPY(gen_kinds);
    COPY(gen_plain);
    COPY(spelling);
    COPY(autofill);
    COPY(autofill_keep);
    COPY(no_follow);
    COPY(webgpu);
    for (size_t i = 0; i < sizeof to->dns; i++)
        COPY(dns[i]);
    for (size_t i = 0; i < sizeof to->proxy; i++)
        COPY(proxy[i]);
#undef COPY
    return changed;
}

/**
 * Lay the windows of the App at work out again.
 * @return (void)
 */
static void windows_refit(void) {
    for (size_t i = 0; i < app.wins.n; i++) {
        app.wins.p[i]->show_active = true;
        chrome_layout(app.wins.p[i]);
        chrome_settle(app.wins.p[i]);
        win_dirty(app.wins.p[i], DIRTY_UI | DIRTY_PAGES);
    }
    start_changed(NULL);
}

/**
 * Return the App of the other kind of windows of the user, or NULL.
 * @return (App*)
 */
static App* other(void) {
    return app_now == apps ? app_private() : app_now == &apps[1] ? apps : NULL;
}

/**
 * Take the settings of the App at work over to the other kind of windows, where they are saved.
 * @return (void)
 */
void private_share_settings(void) {
    App* o = other();
    if (!o || !settings_copy(&o->prof.set, &app.prof.set))
        return;
    KEEP_APP;
    app_enter(o);
    profile_save_settings(&app.prof);
    follow_apply();
    dns_apply();
    proxies_apply();
    windows_refit();
}

/**
 * Tell whether two lists of bookmarks are the same.
 * @param a (const Profile*)
 * @param b (const Profile*)
 * @return (bool)
 */
static bool marks_same(const Profile* a, const Profile* b) {
    bool same = a->marks.n == b->marks.n;
    for (size_t i = 0; same && i < a->marks.n; i++)
        same = !strcmp(a->marks.p[i].url, b->marks.p[i].url) &&
               !strcmp(a->marks.p[i].title, b->marks.p[i].title) &&
               a->marks.p[i].level == b->marks.p[i].level &&
               a->marks.p[i].shut == b->marks.p[i].shut;
    return same;
}

/**
 * Take the bookmarks of the App at work over to the other kind of windows: to set one is to ask for
 * it to be kept.
 * @return (void)
 */
void private_share_marks(void) {
    App* o              = other();
    const Profile* from = &app.prof;
    if (!o || marks_same(from, &o->prof))
        return;
    KEEP_APP;
    app_enter(o);
    for (size_t i = 0; i < app.prof.marks.n; i++) {
        free(app.prof.marks.p[i].url);
        free(app.prof.marks.p[i].title);
    }
    app.prof.marks.n = 0;
    for (size_t i = 0; i < from->marks.n; i++)
        vec_push(&app.prof.marks,
                 (Bookmark){str_dupz(str_c(from->marks.p[i].url)),
                            str_dupz(str_c(from->marks.p[i].title)), from->marks.p[i].level,
                            from->marks.p[i].shut, from->marks.p[i].id});
    profile_save_marks(&app.prof);
    pages_touch(LIB_BOOKMARKS);
    windows_refit();
}

/**
 * Make an App whose data are in memory only, with nothing in it but settings, and bookmarks when it
 * is for the user.
 * @param p (App*) a free place
 * @param context (int) the number that tools know it by, 0: it is that of the private windows
 * @return (App*) or NULL
 */
static App* begin(App* p, int context) {
    KEEP_APP;
    const App* home = app_home();
    *p              = (App){.dark           = home->dark,
                            .context        = context,
                            .own_frame      = home->own_frame,
                            .touch          = home->touch,
                            .accent         = home->accent,
                            .reduce_motion  = home->reduce_motion,
                            .videos_beneath = home->videos_beneath,
                            .part_host      = home->part_host,
                            .more_contrast  = home->more_contrast,
                            .no_color_only  = home->no_color_only,
                            .all_keys       = home->all_keys,
                            .voiceover      = home->voiceover,
                            .in_page        = app.in_page};
    if (!profile_open(&p->prof, NULL, NULL))
        return NULL;
    p->prof.incognito = true;
    p->prof.context   = context != 0;
    settings_copy(&p->prof.set, &home->prof.set);
    app_now = p;
    app_browse();
    if (!p->b) {
        profile_close(&p->prof);
        app_now = apps;
        return NULL;
    }
    plat_net_watch(&p->net_watch, p->b);
    app_enter(app_home());
    if (context) {
        permit_set(&p->prof, ALL_SITES,
                   &(Grant){.what = PERM_POPUPS, .state = PERM_ALLOW, .session = true});
        return p;
    }
    private_share_settings();
    private_share_marks();
    return p;
}

/**
 * Make a context for a tool: cookies, storage, caches and permissions of its own, in memory.
 * @return (App*) NULL: there are too many
 */
App* context_new(void) {
    static int made;
    for (size_t i = FIRST_CONTEXT; i < ARRAY_LEN(apps); i++)
        if (!apps[i].b)
            return begin(&apps[i], ++made);
    return NULL;
}

/**
 * Find a context by its number.
 * @param number (int)
 * @return (App*) or NULL when it has ended, or is about to
 */
App* context_by(int number) {
    EACH_APP(a)
    if (number && a->context == number && !a->ends)
        return a;
    return NULL;
}

/**
 * End a context: its windows close, nothing is asked, and once no page of it is at work all that it
 * had is forgotten.
 * @param a (App*)
 * @return (void)
 */
void context_end(App* a) {
    KEEP_APP;
    a->ends = true;
    app_enter(a);
    while (app.wins.n)
        plat_window_close(vec_last(&app.wins));
    plat_wake();
}

/**
 * Open a private window.
 * @param url (Str) empty: its start page
 * @return (Tab*) of the address or the start page; or NULL
 */
Tab* private_window(Str url) {
    KEEP_APP;
    App* p = app_private();
    if (p && !p->wins.n && !app.in_page) {
        private_end();
        p = NULL;
    }
    if (!p)
        p = begin(&apps[1], 0);
    if (!p) {
        plat_beep();
        return NULL;
    }
    char* u = str_dupz(url);
    app_enter(p);
    Win* w = win_new(NULL, !*u);
    Tab* t = *u ? win_open(w, str_c(u), true, -1) : win_tab(w);
    free(u);
    return t;
}

/**
 * Close the windows of an App that is not that of the ordinary ones, and forget everything about
 * them; never while a page is on the stack.
 * @param p (App*)
 * @return (void)
 */
static void app_over(App* p) {
    KEEP_APP;
    app_enter(p);
    plat_net_watch(&p->net_watch, NULL);
    app_drop();
    danger_forget_private();
    decoder_forget();
    parts_clear();
    free(p->dl_dir);
    free(p->clip);
    *p            = (App){0};
    app_now       = apps;
    apps->in_page = 0;
}

/**
 * Close the private windows and forget everything about them; never while a page is on the stack.
 * @return (void)
 */
void private_end(void) {
    if (app_private())
        app_over(app_private());
}

/**
 * Do the same with all contexts.
 * @return (void)
 */
void contexts_end(void) {
    for (size_t i = FIRST_CONTEXT; i < ARRAY_LEN(apps); i++)
        if (apps[i].b)
            app_over(&apps[i]);
}

/**
 * Count the downloads that end with the windows of an App: running ones, and of private windows
 * also those that wait for Keep or Delete, as their list ends too.
 * @param a (const App*)
 * @param running (int*) grows
 * @param waiting (int*) grows
 * @return (void)
 */
static void count_ending(const App* a, int* running, int* waiting) {
    for (size_t i = 0; a && i < a->prof.dls.n; i++) {
        const u8 state = a->prof.dls.p[i]->state;
        *running += state == DL_ACTIVE;
        *waiting += state == DL_HELD && a->prof.incognito;
    }
}

/**
 * Ask whether downloads may end, if there are any that would.
 * @param w (Win*) to ask in
 * @param all (bool) the browser quits; else the last private window closes
 * @return (bool)
 */
bool downloads_may_end(Win* w, bool all) {
    int run = 0, wait = 0;
    count_ending(app_private(), &run, &wait);
    int lost = run;
    if (all)
        count_ending(app_home(), &run, &wait);
    if (!run && !wait)
        return true;
    Buf b = {0};
    if (!all)
        buf_puts(&b, tr_text(S("This is the last private window. ")));
    if (run)
        buf_puts(&b, run == 1 ? tr_text(S("A download is still in progress. "))
                              : tr_text(S("Some downloads are still in progress. ")));
    if (run > lost)
        buf_puts(
            &b, lost
                    ? tr_text(S("Those of ordinary windows can go on after the next start if their "
                                "site allows that. "))
                    : tr_text(S("If the site allows that, it can go on after the next start. ")));
    if (wait)
        buf_puts(&b,
                 wait == 1
                     ? tr_text(S("A file from a private window still waits for Keep or Delete, "
                                 "and will be deleted."))
                     : tr_text(S("Files from private windows still wait for Keep or Delete, and "
                                 "will be deleted.")));
    const char* ask = run > lost ? "Quit and stop downloads?"
                      : all ? (run ? "Quit and cancel downloads?" : "Quit and delete downloads?")
                            : (run ? "Close and cancel downloads?" : "Close and delete downloads?");
    bool ok         = plat_dialog(w,
                                  run > lost ? 1
                                  : run      ? 5
                                             : 6,
                                  ask, str_trim(buf_str(&b)), S(""), NULL, NULL);
    buf_free(&b);
    return ok;
}

/**
 * Ask whether a window may close although that would end the downloads of private windows, which
 * last as long as those.
 * @param w (Win*)
 * @return (bool)
 */
bool private_may_end(Win* w) {
    return !app.prof.incognito || app.context || app.wins.n > 1 || downloads_may_end(w, false);
}

/**
 * Run a command that opens a private window, or that a private one leaves to an ordinary one.
 * @param cmd (int)
 * @return (bool) false: it is neither
 */
bool private_elsewhere(int cmd) {
    static const int home[] = {
        CMD_NEW_WINDOW, CMD_SETTINGS,  CMD_HISTORY,  CMD_BOOKMARKS, CMD_CLEAR_HISTORY, CMD_IMPORT,
        CMD_WELCOME,    CMD_PASSWORDS, CMD_CRASHES,  CMD_SHORTCUTS, CMD_QUICK,         CMD_LINKS,
        CMD_EXTENSIONS, CMD_PASSKEYS,  CMD_SEARCHES, CMD_AUTOFILL,  CMD_LIVE,          CMD_ARCHIVE,
        CMD_BACKUPS,    CMD_SYNC,      CMD_AGENTS,   CMD_PHONE};
    if (cmd == CMD_NEW_PRIVATE) {
        private_window(S(""));
        return true;
    }
    bool there = false;
    for (size_t i = 0; i < ARRAY_LEN(home); i++)
        there |= cmd == home[i];
    if (!app.prof.incognito || !there)
        return false;
    KEEP_APP;
    app_enter(app_home());
    Win* w = win_main();
    if (w && cmd != CMD_NEW_WINDOW && cmd != CMD_QUICK)
        plat_window_raise(w);
    win_command(w, cmd);
    return true;
}

/**
 * Tell whether an about: page is one of those that private_elsewhere opens in an ordinary window.
 * @param name (Str)
 * @return (bool)
 */
bool private_page_elsewhere(Str name) {
    static const char* const home[] = {
        "settings",  "history", "bookmarks",  "import",   "welcome",  "passwords", "crashes",
        "shortcuts", "links",   "extensions", "passkeys", "searches", "autofill",  "archive",
        "backups",   "live",    "sync",       "agents",   "signins",  "phone",     "remove"};
    bool there = false;
    for (size_t i = 0; i < ARRAY_LEN(home); i++)
        there |= str_eq(name, str_c(home[i]));
    return there;
}
