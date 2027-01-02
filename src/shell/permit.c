#include "shell.h"
#include "window_priv.h"
#include <math.h>
#include <stdio.h>

#define CLICK_MS 5000
#define NOTICES_MAX 100
#define UNASKED (PERM_BIT(PERM_NOTIFY) | PERM_BIT(PERM_PUSH) | PERM_BIT(PERM_DIRECT))
#define TOLD "Allow this browser in System Settings, Privacy & Security"
#define FIX_FRESH 60000.
#define GRID .01
#define GRID_ERROR 1000.f

typedef struct Shown {
    App* home;
    u32 key, id;
    int tab;
    Browser* b;
    char *url, *origin, *tag;
} Shown;

static VEC(Shown) notices;
static u32 notice_keys;
static bool changed;
static bool place_on;
static bool have_fix;
static GeoFix last_fix;

const char* const permit_names[PERM__N] = {"Location",
                                           "Notifications",
                                           "Camera",
                                           "Microphone",
                                           "Reading the clipboard",
                                           "Persistent storage",
                                           "Pop-up windows",
                                           "Sound",
                                           "Automatic downloads",
                                           "Sharing the screen",
                                           "Direct connections",
                                           "Push messages",
                                           "Devices in your network",
                                           "Programs on this computer"};

static const char* const file_names[PERM__N] = {
    "location", "notifications", "camera", "microphone", "clipboard", "storage", "popups",
    "sound",    "downloads",     "screen", "direct",     "push",      "network", "programs"};

/**
 * Find the answer that is remembered for a site.
 * @param p (const Profile*)
 * @param jar (int) the sign-ins; what holds for all sites is the same with each
 * @param origin (Str)
 * @param what (Permission)
 * @return (const Grant*) or NULL
 */
const Grant* permit_find(const Profile* p, int jar, Str origin, Permission what) {
    jar = str_eq(origin, ALL_SITES) ? 0 : jar;
    for (size_t i = 0; p->grants && i < p->grants->list.n; i++) {
        const Grant* g = &p->grants->list.p[i];
        if (g->what == what && g->jar == jar && str_eq(str_c(g->origin), origin))
            return g;
    }
    return NULL;
}

/**
 * Tell whether the user forbade something in ordinary windows: that goes for private ones too.
 * @param p (const Profile*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (bool)
 */
static bool forbidden_at_home(const Profile* p, Str origin, Permission what) {
    const Grant* g =
        p->incognito && !p->context ? permit_find(&app_home()->prof, 0, origin, what) : NULL;
    return g && g->state == PERM_BLOCK;
}

/**
 * Return what holds for sites without an answer of their own.
 * @param p (const Profile*)
 * @param what (Permission)
 * @return (PermState)
 */
PermState permit_default(const Profile* p, Permission what) {
    const Grant* g = permit_find(p, 0, ALL_SITES, what);
    return g                                       ? g->state
           : forbidden_at_home(p, ALL_SITES, what) ? PERM_BLOCK
           : what == PERM_SOUND                    ? PERM_ALLOW
                                                   : PERM_ASK;
}

/**
 * Return what a site may do, by what is remembered.
 * @param p (const Profile*)
 * @param jar (int)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
PermState permit_state(const Profile* p, int jar, Str origin, Permission what) {
    const Grant* g    = permit_find(p, jar, origin, what);
    const PermState s = g                                    ? g->state
                        : forbidden_at_home(p, origin, what) ? PERM_BLOCK
                                                             : permit_default(p, what);
    return what == PERM_SCREEN && s == PERM_ALLOW ? PERM_ASK : s;
}

/**
 * Write the answers to the profile, without those of this session.
 * @param p (const Profile*)
 * @return (void)
 */
static void save(const Profile* p) {
    Buf b = {0};
    for (size_t i = 0; i < p->grants->list.n; i++) {
        const Grant* g = &p->grants->list.p[i];
        char in[16]    = "";
        if (g->jar)
            snprintf(in, sizeof in, "@%d", g->jar);
        if (!g->session)
            buf_printf(&b, "%s\t%s%s\t%s\t%.0f%s\n", g->origin, file_names[g->what], in,
                       g->state == PERM_ALLOW ? "allow" : "block", g->when,
                       g->exact ? "\texact" : "");
    }
    for (size_t i = 0; i < p->grants->others.n; i++)
        buf_printf(&b, "%s\n", p->grants->others.p[i]);
    profile_write(p, "permissions", buf_str(&b));
    buf_free(&b);
}

/**
 * Drop the answers for this visit in all tabs of a site, because there is a newer word.
 * @param jar (int)
 * @param origin (Str)
 * @param what (int) Permission, or -1 for each
 * @return (void)
 */
static void visits_over(int jar, Str origin, int what) {
    for (size_t i = 0; i < app.wins.n; i++) {
        const Win* w = app.wins.p[i];
        for (size_t k = 0; k < w->tabs.n + 1; k++) {
            const Tab* t  = k < w->tabs.n ? w->tabs.p[k] : w->peek;
            TabPermits* x = t ? t->permits : NULL;
            if (!x || !x->origin || x->jar != jar || !str_eq(str_c(x->origin), origin))
                continue;
            for (int j = 0; j < PERM__N; j++)
                if (what < 0 || what == j)
                    x->now[j] = 0;
        }
    }
}

/**
 * Remember an answer in place of the one there was.
 * @param p (Profile*)
 * @param origin (Str)
 * @param g (const Grant*) its state PERM_ASK takes the answer back
 * @return (void)
 */
void permit_set(Profile* p, Str origin, const Grant* g) {
    if (!p->grants)
        p->grants = xcalloc(1, sizeof *p->grants);
    if (!origin.n || g->what >= PERM__N)
        return;
    char* name = str_dupz(origin);
    for (size_t i = p->grants->list.n; i-- > 0;) {
        Grant* old = &p->grants->list.p[i];
        if (old->what != g->what || old->jar != g->jar || strcmp(old->origin, name))
            continue;
        free(old->origin);
        vec_remove(&p->grants->list, i);
    }
    Grant now  = *g;
    now.origin = name;
    now.when   = now.when > 0 ? now.when : wall_ms();
    visits_over(g->jar, str_c(name), g->what);
    if (g->state == PERM_ASK)
        free(name);
    else
        vec_push(&p->grants->list, now);
    changed = true;
    save(p);
    plat_wake();
}

/**
 * Forget every answer about a site; what holds for all others stays.
 * @param p (Profile*)
 * @return (void)
 */
void permit_forget_all(Profile* p) {
    if (!p->grants)
        return;
    for (size_t i = p->grants->list.n; i-- > 0;) {
        char* origin = p->grants->list.p[i].origin;
        if (str_eq(str_c(origin), ALL_SITES))
            continue;
        visits_over(p->grants->list.p[i].jar, str_c(origin), -1);
        free(origin);
        vec_remove(&p->grants->list, i);
    }
    changed = true;
    save(p);
    plat_wake();
}

/**
 * Have all pages told that the answers have changed.
 * @return (void)
 */
void permits_touch(void) {
    changed = true;
    plat_wake();
}

/**
 * Forget the answers that were given with sign-ins that are gone.
 * @param p (Profile*)
 * @param jar (int)
 * @return (void)
 */
void permit_forget_jar(Profile* p, int jar) {
    size_t had = p->grants ? p->grants->list.n : 0;
    for (size_t i = had; i-- > 0;)
        if (p->grants->list.p[i].jar == jar) {
            free(p->grants->list.p[i].origin);
            vec_remove(&p->grants->list, i);
        }
    if (p->grants && p->grants->list.n < had)
        save(p);
}

/**
 * Cut the next field off a line.
 * @param line (Str*)
 * @return (Str) empty at its end
 */
static Str field(Str* line) {
    ptrdiff_t tab = str_find_ch(*line, '\t');
    size_t n      = tab < 0 ? line->n : (size_t)tab;
    Str f         = str_sub(*line, 0, n);
    *line         = str_sub(*line, MIN(n + 1, line->n), line->n);
    return f;
}

/**
 * Take over a line of the file; one that says something we do not know is kept as it is.
 * @param p (Profile*)
 * @param line (Str)
 * @return (void)
 */
static void load_line(Profile* p, Str line) {
    Str rest = line, origin = field(&rest), name = field(&rest), state = field(&rest);
    Str time = str_cut(field(&rest), 30);
    char when[32];
    snprintf(when, sizeof when, STR_FMT, STR_ARG(time));
    Grant g            = {.what  = PERM__N,
                          .state = str_eq(state, S("allow"))   ? PERM_ALLOW
                                   : str_eq(state, S("block")) ? PERM_BLOCK
                                                               : PERM_ASK,
                          .exact = str_eq(field(&rest), S("exact")),
                          .when  = atof(when)};
    const ptrdiff_t at = str_find_ch(name, '@');
    for (size_t i = at < 0 ? name.n : (size_t)at + 1; i < name.n && g.jar < 100000000; i++)
        g.jar = ch_digit(name.p[i]) ? g.jar * 10 + (name.p[i] - '0') : 0;
    for (u8 i = 0; (at < 0 || g.jar) && i < PERM__N; i++)
        g.what =
            str_eq(at < 0 ? name : str_sub(name, 0, (size_t)at), str_c(file_names[i])) ? i : g.what;
    if (!(g.when > 0 && g.when < 1e14))
        g.when = 0;
    if (g.what < PERM__N && g.state != PERM_ASK && origin.n) {
        if (permit_find(p, g.jar, origin, g.what))
            return;
        g.origin = str_dupz(origin);
        vec_push(&p->grants->list, g);
    } else if (line.n < 4096 && p->grants->others.n < 1000)
        vec_push(&p->grants->others, str_dupz(line));
}

/**
 * Read the answers of a profile.
 * @param p (Profile*)
 * @return (void)
 */
void permits_load(Profile* p) {
    Buf b = {0};
    if (!p->grants)
        p->grants = xcalloc(1, sizeof *p->grants);
    if (profile_read(p, "permissions", &b))
        for (Str s = buf_str(&b); s.n;) {
            ptrdiff_t end = str_find_ch(s, '\n');
            Str line      = str_sub(s, 0, end < 0 ? s.n : (size_t)end);
            s             = str_sub(s, MIN(line.n + 1, s.n), s.n);
            if (line.n)
                load_line(p, line);
        }
    buf_free(&b);
}

/**
 * Free the answers of a profile.
 * @param p (Profile*)
 * @return (void)
 */
void permits_free(Profile* p) {
    if (!p->grants)
        return;
    for (size_t i = 0; i < p->grants->list.n; i++)
        free(p->grants->list.p[i].origin);
    for (size_t i = 0; i < p->grants->others.n; i++)
        free(p->grants->others.p[i]);
    vec_free(&p->grants->list);
    vec_free(&p->grants->others);
    free(p->grants);
    p->grants = NULL;
}

/**
 * Append the origin of a page of the web, as answers are kept by it.
 * @param url (Str)
 * @param out (Buf*) empty
 * @return (Str) empty for pages that have none
 */
Str permit_origin(Str url, Buf* out) {
    Url u;
    if (!url_of_web(url) || !url_parse(url, NULL, &u))
        return S("");
    url_origin(&u, out);
    url_free(&u);
    return buf_str(out);
}

/**
 * Append kinds in words: "camera and microphone".
 * @param what (u32) bits of Permission
 * @param out (Buf*)
 * @return (void)
 */
void permit_in_words(u32 what, Buf* out) {
    int left = __builtin_popcount(what);
    for (int i = 0; i < PERM__N; i++) {
        if (!(what & PERM_BIT(i)))
            continue;
        left--;
        size_t at = out->n;
        buf_puts(out, str_c(permit_names[i]));
        if (at)
            out->p[at] = (char)ch_lower(out->p[at]);
        buf_puts(out, left > 1 ? S(", ") : left ? tr_text(S(" and ")) : S(""));
    }
}

/**
 * Free what waits to be shown or saved.
 * @param x (TabPermits*)
 * @return (void)
 */
static void drop_held(TabPermits* x) {
    for (size_t i = 0; i < x->popups.n; i++)
        free(x->popups.p[i]);
    for (size_t i = 0; i < x->downloads.n; i++) {
        HeldDownload* d = &x->downloads.p[i];
        free(d->url);
        free(d->name);
        free(d->origin);
        free(d->top);
    }
    vec_free(&x->popups);
    vec_free(&x->downloads);
}

/**
 * The answers that a tab keeps end with the visit: one to push messages also ends subscriptions,
 * and with the last of them the connection that the user was told of.
 * @param x (const TabPermits*)
 * @return (void)
 */
static void lapse(const TabPermits* x) { changed |= x->now[PERM_PUSH] != 0; }

/**
 * Return which sign-ins the answers of a tab go with; private windows have one set.
 * @param t (const Tab*)
 * @return (int)
 */
static int jar_of(const Tab* t) { return app.prof.incognito ? 0 : t->jar; }

/**
 * Return the state of a tab for the site it shows; it begins anew when that is another one, and
 * what was refused is forgotten with the document that wanted it.
 * @param t (Tab*)
 * @return (TabPermits*)
 */
static TabPermits* permits_of(Tab* t) {
    Buf b           = {0};
    Page* p         = tab_web_page(t);
    Str origin      = permit_origin(str_c(t->url), &b);
    const void* doc = p ? page_document(p) : NULL;
    if (!t->permits)
        t->permits = xcalloc(1, sizeof *t->permits);
    TabPermits* x = t->permits;
    if (!x->origin || x->jar != jar_of(t) || !str_eq(str_c(x->origin), origin)) {
        TabPermits old = *x;
        lapse(x);
        *x = (TabPermits){.origin    = str_dupz(origin),
                          .jar       = jar_of(t),
                          .doc       = doc,
                          .locating  = old.locating,
                          .fix_due   = old.fix_due,
                          .recording = old.recording};
        drop_held(&old);
        vec_free(&old.asks);
        free(old.origin);
    } else if (x->doc != doc) {
        x->doc   = doc;
        x->quiet = 0;
        x->loose = 0;
        drop_held(x);
        for (size_t i = x->asks.n; i-- > 0;)
            if (!x->asks.p[i].ticket)
                vec_remove(&x->asks, i);
    }
    buf_free(&b);
    return x;
}

/**
 * Bring the state of a tab up to date with the page it shows.
 * @param t (Tab*)
 * @return (void)
 */
void permits_refresh(Tab* t) {
    if (t->permits)
        permits_of(t);
}

/**
 * Tell whether the page of a tab still waits for the answer to a question.
 * @param x (const TabPermits*)
 * @param ticket (u32)
 * @param what (u32)
 * @return (bool)
 */
static bool waits(const TabPermits* x, u32 ticket, u32 what) {
    for (size_t i = 0; i < x->asks.n; i++)
        if (x->asks.p[i].ticket == ticket && x->asks.p[i].what == what)
            return true;
    return !ticket &&
           ((what && !(what & ~x->quiet)) || (what == PERM_BIT(PERM_POPUPS) && x->popups.n));
}

/**
 * Return what the site of a tab may do now, answers for this visit first.
 * @param t (const Tab*)
 * @param what (Permission)
 * @return (PermState)
 */
PermState permit_now(const Tab* t, Permission what) {
    const TabPermits* x = t->permits;
    Buf b               = {0};
    Str origin          = permit_origin(str_c(t->url), &b);
    bool same           = x && x->origin && x->jar == jar_of(t) && str_eq(str_c(x->origin), origin);
    PermState s =
        same && x->now[what] ? x->now[what] - 1 : permit_state(&app.prof, jar_of(t), origin, what);
    buf_free(&b);
    return s;
}

/**
 * Page host: what the user said about a permission.
 * @param ud (void*) Tab*
 * @param origin (Str) of the tab
 * @param what (Permission)
 * @return (PermState)
 */
static PermState h_permission(void* ud, Str origin, Permission what) {
    const Tab* t        = ud;
    const TabPermits* x = t->permits;
    if (x && x->now[what] && x->origin && x->jar == jar_of(t) && str_eq(str_c(x->origin), origin))
        return x->now[what] - 1;
    return permit_state(&app.prof, jar_of(t), origin, what);
}

/**
 * Draw the address and the question of a tab again.
 * @param t (Tab*)
 * @return (void)
 */
static void redraw(Tab* t) {
    if (t->win)
        win_dirty(t->win, DIRTY(L_CHROME) | DIRTY(L_POPUP));
    plat_wake();
}

/**
 * Page host: a site wants something.
 * @param ud (void*) Tab*
 * @param a (const PageAsk*)
 * @return (bool) false when nobody is asked
 */
static bool h_ask(void* ud, const PageAsk* a) {
    Tab* t = ud;
    if (!t->win || t->muted_dialogs)
        return false;
    TabPermits* x = permits_of(t);
    if (!str_eq(str_c(x->origin), a->origin))
        return false;
    if (a->what & UNASKED && !a->clicked) {
        x->quiet |= a->what & UNASKED;
        x->quiet |= a->what & PERM_BIT(PERM_PUSH) ? PERM_BIT(PERM_NOTIFY) : 0;
        redraw(t);
        return false;
    }
    bool again = a->clicked && page_last_activation(tab_web_page(t)) > x->dismissed_at;
    if (x->asks.n >= HELD_MAX || (!again && x->dismissed & a->what))
        return false;
    vec_push(&x->asks, (PermitQuestion){.ticket = a->ticket, .what = a->what});
    if (win_tab(t->win) == t)
        t->win->dl_open = false;
    redraw(t);
    return true;
}

/**
 * Page host: the document that asked is gone.
 * @param ud (void*) Tab*
 * @param ticket (u32)
 * @return (void)
 */
static void h_ask_over(void* ud, u32 ticket) {
    Tab* t        = ud;
    TabPermits* x = t->permits;
    for (size_t i = x ? x->asks.n : 0; i-- > 0;)
        if (x->asks.p[i].ticket == ticket)
            vec_remove(&x->asks, i);
    redraw(t);
}

/**
 * Page host: a window did not open.
 * @param ud (void*) Tab*
 * @param url (Str)
 * @return (void)
 */
static void h_popup_refused(void* ud, Str url) {
    Tab* t        = ud;
    TabPermits* x = permits_of(t);
    Buf b         = {0};
    bool blank    = !url.n || str_eq(url, S("about:blank"));
    if (x->popups.n < HELD_MAX && (blank || permit_origin(url, &b).n))
        vec_push(&x->popups, str_dupz(blank ? S("about:blank") : url));
    buf_free(&b);
    if (t->win && win_tab(t->win) == t && permit_now(t, PERM_POPUPS) != PERM_BLOCK)
        toast_popup(t->win, url, tab_web_page(t) ? page_origin(tab_web_page(t)) : S(""));
    redraw(t);
}

/**
 * Return what was refused to the page of a tab without asking the user.
 * @param t (const Tab*)
 * @return (u32) bits of Permission
 */
u32 permit_quiet(const Tab* t) {
    const TabPermits* x = t->permits;
    const Page* p       = tab_web_page(t);
    if (!x || !p || x->doc != page_document((Page*)p))
        return 0;
    const u32 wanted      = x->quiet;
    const PermState shows = permit_now(t, PERM_NOTIFY);
    u32 what              = 0;
    if (wanted & PERM_BIT(PERM_NOTIFY) && shows == PERM_ASK)
        return PERM_BIT(PERM_NOTIFY);
    if (wanted & PERM_BIT(PERM_PUSH) && shows == PERM_ALLOW && permit_now(t, PERM_PUSH) == PERM_ASK)
        return PERM_BIT(PERM_PUSH);
    if (wanted & PERM_BIT(PERM_DIRECT) && permit_now(t, PERM_DIRECT) == PERM_ASK)
        return PERM_BIT(PERM_DIRECT);
    if (x->popups.n && permit_now(t, PERM_POPUPS) == PERM_ASK)
        what |= PERM_BIT(PERM_POPUPS);
    return what;
}

/**
 * Return what a tab uses now of the camera, the microphone and the location.
 * @param t (const Tab*)
 * @return (u32) bits of Permission
 */
u32 permit_in_use(const Tab* t) {
    const TabPermits* x = t->permits;
    return x ? x->recording | (x->locating ? PERM_BIT(PERM_LOCATION) : 0) : 0;
}

/**
 * Tell whether a page may start a download now.
 * @param t (Tab*)
 * @param url (Str)
 * @param name (Str)
 * @param origin (Str)
 * @param top (Str)
 * @return (bool) false when it waits or was refused
 */
bool permit_download(Tab* t, Str url, Str name, Str origin, Str top) {
    Page* p = tab_web_page(t);
    if (!p || t->typed || !str_starts(str_c(t->url), S("http")))
        return true;
    TabPermits* x = permits_of(t);
    PermState s   = permit_now(t, PERM_DOWNLOADS);
    f64 click     = page_last_activation(p);
    if (s == PERM_ALLOW)
        return true;
    if (click > 0 && now_ms() - click < CLICK_MS && click != x->last_download) {
        x->last_download = click;
        return true;
    }
    if (s == PERM_BLOCK || x->downloads.n >= HELD_MAX)
        return false;
    if (!x->loose++)
        return true;
    if (x->dismissed & PERM_BIT(PERM_DOWNLOADS))
        return false;
    vec_push(&x->downloads,
             (HeldDownload){str_dupz(url), str_dupz(name), str_dupz(origin), str_dupz(top)});
    bool asked = false;
    for (size_t i = 0; i < x->asks.n; i++)
        asked |= x->asks.p[i].what == PERM_BIT(PERM_DOWNLOADS);
    if (!asked)
        vec_push(&x->asks, (PermitQuestion){.what = PERM_BIT(PERM_DOWNLOADS)});
    if (t->win && win_tab(t->win) == t)
        t->win->dl_open = false;
    redraw(t);
    return false;
}

/**
 * Start the downloads that waited, or drop them.
 * @param t (Tab*)
 * @param yes (bool)
 * @return (void)
 */
static void release_downloads(Tab* t, bool yes) {
    TabPermits* x = t->permits;
    for (size_t i = 0; yes && i < x->downloads.n; i++) {
        const HeldDownload* d = &x->downloads.p[i];
        size_t n              = app.prof.dls.n;
        app_download_from(t->jar, str_c(d->url), str_c(d->name), NULL, str_c(d->origin),
                          str_c(d->top));
        if (app.prof.dls.n > n)
            vec_last(&app.prof.dls)->tab = t->id;
    }
    TabPermits held = {.downloads = x->downloads};
    x->downloads.p  = NULL;
    x->downloads.n = x->downloads.cap = 0;
    drop_held(&held);
}

/**
 * Close a question and tell the page.
 * @param t (Tab*)
 * @param i (size_t)
 * @param granted (u32) bits of Permission
 * @return (void)
 */
static void settle(Tab* t, size_t i, u32 granted) {
    PermitQuestion q = t->permits->asks.p[i];
    vec_remove(&t->permits->asks, i);
    if (!q.ticket)
        release_downloads(t, granted != 0);
    else if (tab_web_page(t))
        PG(page_answer(tab_web_page(t), q.ticket, granted));
}

/**
 * Tell what the answers so far mean for a question.
 * @param t (const Tab*)
 * @param what (u32) bits of Permission
 * @param granted (u32*) those that are allowed
 * @return (bool) false while the user has not answered all
 */
static bool decided(const Tab* t, u32 what, u32* granted) {
    bool all = true, no = false;
    *granted = 0;
    for (int i = 0; i < PERM__N; i++) {
        if (!(what & PERM_BIT(i)))
            continue;
        PermState s = permit_now(t, (Permission)i);
        *granted |= s == PERM_ALLOW ? PERM_BIT(i) : 0;
        all &= s != PERM_ASK;
        no |= s == PERM_BLOCK;
    }
    if (no)
        *granted = 0;
    return all || no;
}

/**
 * Ask macOS for the camera and the microphone when the user gave them to a page.
 * @param what (u32) bits of Permission
 * @param granted (u32*) without those that macOS refuses
 * @return (bool) false while macOS asks the user
 */
static bool system_decided(u32 what, u32* granted) {
    bool all = true;
    for (int i = PERM_CAMERA; i <= PERM_MICROPHONE; i++) {
        if (!(what & *granted & PERM_BIT(i)))
            continue;
        PermState s = services.access((Permission)i, true);
        *granted &= s == PERM_BLOCK ? ~PERM_BIT(i) : ~0u;
        all &= s != PERM_ASK;
    }
    return all;
}

/**
 * Go through the questions of a tab and close those that are answered; the same thing is never
 * asked twice.
 * @param t (Tab*)
 * @return (void)
 */
static void settle_decided(Tab* t) {
    for (size_t i = 0; t->permits && i < t->permits->asks.n;) {
        PermitQuestion* q = &t->permits->asks.p[i];
        u32 granted, said;
        if (!decided(t, q->what, &granted)) {
            i++;
            continue;
        }
        said      = granted;
        q->system = !system_decided(q->what, &granted);
        if (q->system) {
            i++;
            continue;
        }
        if (said != granted && t->win)
            win_toast(t->win, TOLD, 0);
        settle(t, i, said == granted ? granted : 0);
    }
    redraw(t);
}

/**
 * Open the windows that a page was not allowed to open.
 * @param t (Tab*)
 * @return (void)
 */
static void open_popups(Tab* t) {
    TabPermits held      = {.popups = t->permits->popups};
    t->permits->popups.p = NULL;
    t->permits->popups.n = t->permits->popups.cap = 0;
    Str from =
        str_starts(str_c(t->permits->origin), S("https://")) ? str_c(t->permits->origin) : S("");
    for (size_t i = 0; t->win && i < held.popups.n; i++) {
        Tab* n =
            win_open(t->win, str_c(held.popups.p[i]), i + 1 == held.popups.n, t->win->active + 1);
        if (n)
            set_z(&n->asker, from);
    }
    drop_held(&held);
}

/**
 * Take the answer of the user to a question of the tab, or about what was refused quietly.
 * @param t (Tab*)
 * @param a (const Answer*)
 * @return (void)
 */
void permit_answer(Tab* t, const Answer* a) {
    if (app.in_page || !t->permits)
        return;
    TabPermits* x = permits_of(t);
    if (!*x->origin || !waits(x, a->ticket, a->what))
        return;
    u32 what = a->what;
    if (what & PERM_BIT(PERM_NOTIFY))
        what = a->yes ? what | PERM_BIT(PERM_PUSH) : what & ~PERM_BIT(PERM_PUSH);
    for (int i = 0; i < PERM__N; i++) {
        if (!(what & PERM_BIT(i)))
            continue;
        PermState s    = a->yes ? PERM_ALLOW : PERM_BLOCK;
        const int span = i == PERM_SCREEN ? FOR_NOW : a->span;
        if (span == FOR_NOW)
            x->now[i] = 1 + s;
        x->dismissed &= ~PERM_BIT(i);
        if (i == PERM_LOCATION)
            x->exact_now = a->exact;
        if (span != FOR_NOW)
            permit_set(&app.prof, str_c(x->origin),
                       &(Grant){.what    = (u8)i,
                                .state   = (u8)s,
                                .jar     = x->jar,
                                .exact   = a->exact && i == PERM_LOCATION && a->yes,
                                .session = span == FOR_SESSION});
    }
    changed = true;
    if (a->yes && a->what == PERM_BIT(PERM_POPUPS))
        open_popups(t);
    settle_decided(t);
}

/**
 * Close a question without an answer: the page is told no, and nothing is remembered.
 * @param t (Tab*)
 * @param ticket (u32)
 * @param what (u32)
 * @return (void)
 */
void permit_dismiss(Tab* t, u32 ticket, u32 what) {
    TabPermits* x = t->permits;
    if (app.in_page || !x)
        return;
    if (!waits(x, ticket, what))
        return;
    x->dismissed |= what;
    x->dismissed_at = now_ms();
    for (size_t i = 0; t->permits && i < t->permits->asks.n;)
        if (t->permits->asks.p[i].what & ~what)
            i++;
        else
            settle(t, i, 0);
    redraw(t);
}

/**
 * End what a tab does with the camera, the microphone and the location.
 * @param t (Tab*)
 * @return (void)
 */
void permit_stop(Tab* t) {
    u32 what = permit_in_use(t);
    if (app.in_page || !what)
        return;
    TabPermits* x = permits_of(t);
    for (int i = 0; i < PERM__N; i++)
        if (what & PERM_BIT(i))
            x->now[i] = 1 + PERM_ASK;
    if (tab_web_page(t))
        PG(page_stop_capture(tab_web_page(t), what));
    changed = true;
    redraw(t);
}

/**
 * Make a position as coarse as sites get it unless the user says otherwise: the middle of a cell of
 * about a kilometre, the same one each time, and nothing about height or movement.
 * @param f (GeoFix*)
 * @return (void)
 */
static void blur(GeoFix* f) {
    f->lat      = round(f->lat / GRID) * GRID;
    f64 wide    = GRID / MAX(cos(f->lat * M_PI / 180), .01);
    f->lon      = CLAMP(round(f->lon / wide) * wide, -180, 180);
    f->accuracy = MAX(f->accuracy, GRID_ERROR);
    f->alt = f->alt_accuracy = NAN;
    f->heading = f->speed = NAN;
}

/**
 * Page host: positions are wanted, or no longer.
 * @param ud (void*) Tab*
 * @param on (bool)
 * @return (void)
 */
static void h_locate(void* ud, bool on) {
    TabPermits* x = permits_of(ud);
    x->locating   = on;
    x->fix_due    = on && have_fix && wall_ms() - last_fix.when < FIX_FRESH;
    redraw(ud);
}

/**
 * Tell whether the location of a tab goes out as it is.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool exact_for(const Tab* t) {
    const TabPermits* x = t->permits;
    if (x->now[PERM_LOCATION])
        return x->exact_now;
    const Grant* g = permit_find(&app.prof, x->jar, str_c(x->origin), PERM_LOCATION);
    return g && g->exact;
}

/**
 * Forget a notification.
 * @param i (size_t)
 * @return (void)
 */
static void drop_notice(size_t i) {
    free(notices.p[i].url);
    free(notices.p[i].origin);
    free(notices.p[i].tag);
    vec_remove(&notices, i);
}

/**
 * Take a notification off the screen; the system never got those of private windows.
 * @param s (const Shown*)
 * @return (void)
 */
static void take_away(const Shown* s) {
    if (!s->home->prof.incognito)
        services.unnotify(s->key);
}

/**
 * Show a notification of a private window in that window: macOS keeps a file of what it shows.
 * @param w (Win*)
 * @param n (const WebNotice*)
 * @return (void)
 */
static void notify_inside(Win* w, const WebNotice* n) {
    Buf b    = {0};
    Str site = url_host_of(n->origin);
    buf_printf(&b, STR_FMT ": " STR_FMT, STR_ARG(site), STR_ARG(n->title));
    buf_putc(&b, 0);
    win_toast(w, b.p, 0);
    buf_free(&b);
    service_notice(notice_keys, NOTICE_SHOWN);
}

/**
 * Show a notification, in place of one of the site with the same tag.
 * @param w (Win*) where one of a private window goes, or NULL when none is open
 * @param n (const WebNotice*)
 * @param tab (int) that showed it, or 0
 * @param b (Browser*) whose service worker showed it, or NULL
 * @return (bool)
 */
static bool show_notice(Win* w, const WebNotice* n, int tab, Browser* b) {
    u32 old       = 0;
    WebNotice out = *n;
    out.title     = str_cut(n->title, 300);
    out.body      = str_cut(n->body, 1000);
    out.icon      = app.prof.dir ? n->icon : NULL;
    for (size_t i = 0; n->tag.n && i < notices.n; i++)
        if (notices.p[i].home == app_now && str_eq(str_c(notices.p[i].tag), n->tag) &&
            str_eq(str_c(notices.p[i].origin), n->origin))
            old = notices.p[i].key;
    if (!w && app.prof.incognito)
        return false;
    notice_keys++;
    if (app.prof.incognito)
        notify_inside(w, &out);
    else if (!services.notify(notice_keys, &out, url_host_of(n->origin), old))
        return false;
    if (old)
        service_notice(old, NOTICE_CLOSED);
    if (notices.n >= NOTICES_MAX)
        drop_notice(0);
    vec_push(&notices, (Shown){.home   = app_now,
                               .key    = notice_keys,
                               .id     = n->id,
                               .tab    = tab,
                               .b      = b,
                               .url    = str_dupz(n->url),
                               .origin = str_dupz(n->origin),
                               .tag    = str_dupz(n->tag)});
    return true;
}

/**
 * Page host: show a notification of a tab.
 * @param ud (void*) Tab*
 * @param n (const WebNotice*)
 * @return (bool)
 */
static bool h_notify(void* ud, const WebNotice* n) {
    const Tab* t = ud;
    return show_notice(t->win, n, t->id, NULL);
}

/**
 * Service host: show a notification of a service worker.
 * @param ud (void*) Browser*
 * @param n (const WebNotice*)
 * @return (bool)
 */
static bool s_notify(void* ud, const WebNotice* n) { return show_notice(app_front(), n, 0, ud); }

/**
 * Service host: take a notification away.
 * @param ud (void*) Browser*
 * @param id (u32)
 * @return (void)
 */
static void s_unnotify(void* ud, u32 id) {
    for (size_t i = notices.n; i-- > 0;)
        if (notices.p[i].b == ud && notices.p[i].id == id) {
            take_away(&notices.p[i]);
            drop_notice(i);
        }
}

/**
 * Service host: tell what the user said to a site, also what he said for this visit in a tab that
 * is still open.
 * @param ud (void*) Browser*
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
static PermState s_permission(void* ud, Str origin, Permission what) {
    EACH_TAB(t) {
        if (jar_open(t->jar) == ud && t->permits && t->permits->origin &&
            str_eq(str_c(t->permits->origin), origin))
            return h_permission(t, origin, what);
    }
    int jar = 0;
    for (size_t i = 0; i < app.jars.n; i++)
        jar = app.jars.p[i].b == ud ? app.jars.p[i].id : jar;
    return permit_state(&app.prof, jar, origin, what);
}

/**
 * Set the callbacks of service workers about permissions.
 * @param h (ServiceHooks*)
 * @return (void)
 */
void permit_service(ServiceHooks* h) {
    h->permission = s_permission;
    h->notify     = s_notify;
    h->unnotify   = s_unnotify;
}

/**
 * Forget the notifications of the service workers of a browser that ends.
 * @param b (const Browser*)
 * @return (void)
 */
void permit_service_over(const Browser* b) {
    for (size_t i = notices.n; i-- > 0;)
        if (notices.p[i].b == b)
            drop_notice(i);
}

/**
 * Page host: take a notification away.
 * @param ud (void*) Tab*
 * @param id (u32)
 * @return (void)
 */
static void h_notify_close(void* ud, u32 id) {
    for (size_t i = 0; i < notices.n; i++)
        if (notices.p[i].tab == ((Tab*)ud)->id && notices.p[i].id == id) {
            take_away(&notices.p[i]);
            service_notice(notices.p[i].key, NOTICE_CLOSED);
        }
}

/**
 * Find a tab in any window.
 * @param id (int)
 * @return (Tab*) or NULL
 */
static Tab* tab_by_id(int id) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        if (w->peek && w->peek->id == id)
            return w->peek;
        for (size_t k = 0; k < w->tabs.n; k++)
            if (w->tabs.p[k]->id == id)
                return w->tabs.p[k];
    }
    return NULL;
}

/**
 * Find a tab in the windows of either kind, and bring those to work.
 * @param id (int)
 * @return (Tab*) or NULL
 */
Tab* permit_tab(int id) {
    EACH_APP(a) {
        app_enter(a);
        Tab* t = tab_by_id(id);
        if (t)
            return t;
    }
    return NULL;
}

/**
 * Pass on what became of a notification.
 * @param n (const struct NoticeNews*)
 * @return (void)
 */
static void notice_event(const struct NoticeNews* n) {
    size_t i = 0;
    while (i < notices.n && notices.p[i].key != n->key)
        i++;
    if (i == notices.n)
        return;
    app_enter(notices.p[i].home);
    if (notices.p[i].b) {
        Browser* b   = notices.p[i].b;
        const u32 of = notices.p[i].id;
        if (n->e == NOTICE_CLOSED || n->e == NOTICE_FAILED)
            drop_notice(i);
        PG(browser_service_noticed(b, of, n->e));
        return;
    }
    Tab* t = tab_by_id(notices.p[i].tab);
    u32 id = notices.p[i].id;
    if (n->e == NOTICE_CLICKED && t) {
        if (t != t->win->peek)
            win_select(t->win, tabs_find(t->win, t));
        plat_window_front(t->win);
    } else if (n->e == NOTICE_CLICKED) {
        Win* w = app.wins.n ? app_front() : win_new(NULL, false);
        win_open(w, str_c(notices.p[i].url), true, w->active + 1);
        plat_window_front(w);
    }
    if (n->e == NOTICE_FAILED && t)
        win_toast(t->win, "Allow this browser in System Settings, Notifications", 0);
    if (n->e == NOTICE_CLOSED || n->e == NOTICE_FAILED)
        drop_notice(i);
    if (t && tab_web_page(t))
        PG(page_noticed(tab_web_page(t), id, n->e));
}

/**
 * Forget the notifications of the App at work, and take those of a private window off the screen.
 * @return (void)
 */
void permits_end(void) {
    for (size_t i = notices.n; i-- > 0;) {
        if (notices.p[i].home != app_now)
            continue;
        if (!app.prof.dir)
            take_away(&notices.p[i]);
        drop_notice(i);
    }
    if (!notices.n)
        vec_free(&notices);
}

/**
 * Page host: tell whether the user has the page in front.
 * @param ud (void*) Tab*
 * @return (bool)
 */
static bool h_attended(void* ud) {
    const Tab* t = ud;
    return t->win && t->win->key && t->shown;
}

/**
 * Page host: list the devices.
 * @param ud (void*)
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int h_devices(void* ud, CaptureDevice* out, int max) {
    UNUSED(ud);
    return services.devices(out, max);
}

/**
 * Page host: pages of the tab record this from now on.
 * @param ud (void*) Tab*
 * @param what (u32)
 * @return (void)
 */
static void h_capture(void* ud, u32 what) {
    permits_of(ud)->recording = what;
    redraw(ud);
}

/**
 * Page host: open a device.
 * @param ud (void*) Tab*
 * @param wish (const CaptureWish*)
 * @return (struct LiveSource*) or NULL
 */
static struct LiveSource* h_record(void* ud, const CaptureWish* wish) {
    Tab* t = ud;
    if (tab_shut(t) || permit_now(t, wish->what) != PERM_ALLOW)
        return NULL;
    if (wish->what == PERM_SCREEN)
        permits_of(t)->now[PERM_SCREEN] = 1 + PERM_ASK;
    struct LiveSource* s = capture_open(t, wish);
    if (!s && t->win && wish->what != PERM_SCREEN)
        win_toast(t->win,
                  wish->what == PERM_CAMERA ? "The camera cannot be used now"
                                            : "The microphone cannot be used now",
                  0);
    return s;
}

typedef struct Listed {
    App* home;
    Tab* tab;
} Listed;

typedef VEC(Listed) Tabs;

/**
 * List the tabs of the App at work that have a page.
 * @param out (Tabs*)
 * @return (void)
 */
static void list_tabs(Tabs* out) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        if (w->peek && w->peek->page)
            vec_push(out, (Listed){app_now, w->peek});
        for (size_t k = 0; k < w->tabs.n; k++)
            if (w->tabs.p[k]->page)
                vec_push(out, (Listed){app_now, w->tabs.p[k]});
    }
}

/**
 * Bring a tab of the list to work, with the windows of its kind.
 * @param l (const Listed*)
 * @return (Tab*)
 */
static Tab* enter(const Listed* l) {
    app_enter(l->home);
    return l->tab;
}

/**
 * Have the system look for the position while a page wants it, and hand it to the pages on show.
 * @param v (const Tabs*)
 * @param news (const ServiceNews*)
 * @return (void)
 */
static void run_location(const Tabs* v, const ServiceNews* news) {
    bool want = false;
    if (news->fixed) {
        have_fix = !news->fix.error;
        last_fix = news->fix;
    }
    for (size_t i = 0; i < v->n; i++) {
        Tab* t        = enter(&v->p[i]);
        TabPermits* x = t->win ? t->permits : NULL;
        if (!x || !x->locating)
            continue;
        want |= t->shown;
        x->fix_due |= news->fixed;
        if (!x->fix_due || !t->shown || !tab_web_page(t))
            continue;
        x->fix_due = false;
        GeoFix f   = last_fix;
        if (!f.error && !exact_for(t))
            blur(&f);
        PG(page_located(tab_web_page(t), &f));
        if (f.error == 1 && t->win)
            win_toast(t->win, TOLD, 0);
    }
    if (want == place_on)
        return;
    place_on = want;
    if (!services.locate(want) && want)
        service_fix(&(GeoFix){.error = 2, .when = wall_ms()});
}

/**
 * Tell every page that answers have changed, and end what is no longer allowed.
 * @param v (const Tabs*)
 * @return (void)
 */
static void tell_pages(const Tabs* v) {
    for (size_t i = 0; i < v->n; i++) {
        Tab* t = enter(&v->p[i]);
        if (!t->win || !tab_web_page(t))
            continue;
        u32 end = 0;
        for (int k = 0; t->permits && k < PERM__N; k++) {
            const PermState s = permit_now(t, (Permission)k);
            if (t->permits->recording & PERM_BIT(k) &&
                (s == PERM_BLOCK || (s == PERM_ASK && k != PERM_SCREEN)))
                end |= PERM_BIT(k);
        }
        if (end)
            PG(page_stop_capture(tab_web_page(t), end));
        PG(page_permissions_changed(tab_web_page(t)));
        if (t->win && t->permits && t->permits->asks.n)
            settle_decided(t);
        if (t->win)
            redraw(t);
    }
}

/**
 * Bring what the system has to say to the pages of all windows, and what they want to the system:
 * there is one place for both kinds of windows.
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 permit_pump(f64 now) {
    KEEP_APP;
    ServiceNews news;
    Tabs v      = {0};
    bool system = false;
    services_take(&news);
    EACH_APP(a) {
        app_enter(a);
        list_tabs(&v);
    }
    if (changed) {
        changed = false;
        tell_pages(&v);
        EACH_APP(a) {
            app_enter(a);
            workers_permits();
        }
    }
    run_location(&v, &news);
    for (size_t i = 0; i < v.n; i++) {
        Tab* t        = enter(&v.p[i]);
        TabPermits* x = t->win ? t->permits : NULL;
        if (!x)
            continue;
        if (x->asks.n && x->asks.p[0].system)
            settle_decided(t);
        system |= x->asks.n && x->asks.p[0].system;
    }
    vec_free(&v);
    for (size_t i = 0; i < news.notices.n; i++)
        notice_event(&news.notices.p[i]);
    vec_free(&news.notices);
    return MIN(capture_pump(now), system ? now + 200 : INFINITY);
}

/**
 * Set the callbacks about permissions.
 * @param h (PageHost*)
 * @return (void)
 */
void permit_host(PageHost* h) {
    h->permission    = h_permission;
    h->ask           = h_ask;
    h->ask_over      = h_ask_over;
    h->popup_refused = h_popup_refused;
    h->locate        = h_locate;
    h->notify        = h_notify;
    h->notify_close  = h_notify_close;
    h->devices       = h_devices;
    h->capture       = h_capture;
    h->record        = h_record;
    h->attended      = h_attended;
}

/**
 * A tab goes: free its state.
 * @param t (Tab*)
 * @return (void)
 */
void permits_drop(Tab* t) {
    for (size_t i = notices.n; !app.prof.dir && i-- > 0;)
        if (notices.p[i].tab == t->id) {
            take_away(&notices.p[i]);
            drop_notice(i);
        }
    if (!t->permits)
        return;
    lapse(t->permits);
    drop_held(t->permits);
    vec_free(&t->permits->asks);
    free(t->permits->origin);
    free(t->permits);
    t->permits = NULL;
}
