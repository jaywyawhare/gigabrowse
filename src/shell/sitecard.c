#include "kit.h"
#include "os.h"
#include "motion.h"
#include "mirror.h"
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

#define SITE_W 324.f
#define SITE_W_LARGE 384.f
#define HEAD_H 46.f
#define PAD 10.f
#define TITLE_H 18.f
#define NOTE_H 16.f
#define ZOOM_H 42.f
#define HOST_H 19.f
#define LINKS_MAX_W 170.f
#define HOSTS_MAX 5
#define TEXT_X 44.f
#define BTN_H 26.f
#define EDGE 14.f
#define SURE_MS 400

static const TextStyle T_COUNT = {10.5f, 600, false};

typedef struct Arrival {
    Icon icon;
    bool bad;
    const char *title, *note, *more;
} Arrival;

enum { REFUSED_OFTEN = 3 };

/**
 * Tell whether the site has refused or checked the user so many times in a row.
 * @param t (const Tab*)
 * @param times (int)
 * @return (bool)
 */
static bool refused_times(const Tab* t, int times) {
    return t->page && !t->pending && !t->failed && t->security != 2 &&
           page_refused(t->page) >= times;
}

/**
 * Tell whether the site checks or refuses the user on a page of which filter lists refused parts:
 * EasyPrivacy names services that do such checks, which then cannot be passed.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool check_barred(const Tab* t) {
    return refused_times(t, 1) && block_on(tab_url(t)) && block_by_lists(t);
}

/**
 * Tell whether the card is about a check or a refusal rather than the connection.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool refuses(const Tab* t) { return refused_times(t, REFUSED_OFTEN) || check_barred(t); }

/**
 * List the hosts that were refused most, those with more requests first and equal ones by name, so
 * that they stay in place while a page loads.
 * @param t (const Tab*)
 * @param out (const BlockedHost**) room for `max`
 * @param max (int)
 * @return (int) how many there are
 */
static int top_hosts(const Tab* t, const BlockedHost** out, int max) {
    const BlockedHost* all;
    int n = 0, count;
    block_count(t, &all, &count);
    for (int i = 0; i < count; i++) {
        const BlockedHost* r = &all[i];
        int at               = n;
        while (at > 0 && (out[at - 1]->n < r->n ||
                          (out[at - 1]->n == r->n && strcmp(out[at - 1]->host, r->host) > 0)))
            at--;
        if (at >= max)
            continue;
        n = MIN(n + 1, max);
        for (int k = n - 1; k > at; k--)
            out[k] = out[k - 1];
        out[at] = r;
    }
    return n;
}

/**
 * Return the registrable domain of an address, or its host when that has none.
 * @param url (Str)
 * @return (Str)
 */
Str site_of(Str url) {
    Str host = url_host_of(url), site = psl_registrable_domain(host);
    return site.n ? site : host;
}

/**
 * Return a number that changes with the page of a tab and the way it is loaded.
 * @param t (const Tab*)
 * @return (u64)
 */
static u64 state_of(const Tab* t) {
    return stable_hash(tab_url(t)) * 8 + (u64)t->security * 2 + t->loading;
}

typedef struct SiteLook {
    char *dir, *site;
    u32 serial;
    u64 bytes;
    _Atomic bool left;
} SiteLook;

/**
 * Let go of a search, and free it if the other side has done so before.
 * @param l (SiteLook*)
 * @return (void)
 */
static void look_leave(SiteLook* l) {
    if (!atomic_exchange(&l->left, true))
        return;
    free(l->dir);
    free(l->site);
    free(l);
}

/**
 * Add up what a site stored; the thread of a SiteLook.
 * @param ud (void*)
 * @return (void*)
 */
static void* look_run(void* ud) {
    SiteLook* l = ud;
    l->bytes    = web_site_size(str_c(l->dir), l->serial, str_c(l->site));
    look_leave(l);
    return NULL;
}

/**
 * Forget the search that is under way, if any.
 * @param w (Win*)
 * @return (void)
 */
void site_look_end(Win* w) {
    if (w->site.look)
        look_leave(w->site.look);
    w->site.look = NULL;
}

/**
 * Begin to add up what a site stored: at once if that is all in memory, else on another thread, as
 * a file has to be read for each origin of the profile.
 * @param w (Win*)
 * @param net (Net*)
 * @param site (Str)
 * @return (void)
 */
static void look_begin(Win* w, Net* net, Str site) {
    SiteCard* s = &w->site;
    if (!net_profile_dir(net).n) {
        s->stored = web_site_data(browser_runtime(tab_browser(win_tab(w))), net, site, false);
        return;
    }
    s->look  = xcalloc(1, sizeof *s->look);
    *s->look = (SiteLook){
        .dir = str_dupz(net_profile_dir(net)), .site = str_dupz(site), .serial = net_serial(net)};
    if (!os_thread(look_run, s->look, 0))
        look_run(s->look);
}

/**
 * Take over what a search has found, once it is over.
 * @param w (Win*)
 * @return (void)
 */
static void look_take(Win* w) {
    SiteCard* s = &w->site;
    if (!s->look || !atomic_load(&s->look->left))
        return;
    s->stored = s->look->bytes;
    site_look_end(w);
    win_dirty(w, DIRTY(L_POPUP));
}

/**
 * Look up what the site stored and who vouches for it, for the card to show.
 * @param w (Win*)
 * @return (void)
 */
static void read_facts(Win* w) {
    SiteCard* s = &w->site;
    Tab* t      = win_tab(w);
    Str url     = tab_url(t);
    Net* net    = app.b ? browser_net(tab_browser(t)) : NULL;
    u64 of      = stable_hash(site_of(url));
    if (of != s->of || s->tab != t->id) {
        s->sure   = 0;
        s->stored = 0;
    }
    s->of      = of;
    s->tab     = t->id;
    s->state   = state_of(t);
    s->cookies = 0;
    s->bytes   = 0;
    s->proven  = net && t->security == 1 && net_certificate(net, url_host_of(url), &s->cert);
    site_look_end(w);
    if (!net || !url_of_web(url))
        return;
    s->cookies = net_site_cookies(net, site_of(url), false, &s->bytes);
    look_begin(w, net, site_of(url));
}

/**
 * Move the keyboard to the next or previous control of the card.
 * @param w (Win*)
 * @param by (int) 1 or -1
 * @return (void)
 */
static void site_step(Win* w, int by) {
    SiteCard* s = &w->site;
    int at      = s->at;
    chrome_layout(w);
    if (!at && by < 0)
        at = SITE__N;
    for (int k = 1; k < SITE__N; k++) {
        at = (at + by + SITE__N) % SITE__N;
        if (at && !rect_empty(w->g.site_item[at]))
            break;
    }
    s->at   = (u8)at;
    s->ring = true;
    s->sure = 0;
    win_dirty(w, DIRTY(L_POPUP));
    plat_ax_changed(w);
}

/**
 * Open the card, or close it when it is open.
 * @param w (Win*)
 * @param from (u8) H_SECURITY or H_SHIELD, whichever was clicked; H_NONE from the keyboard
 * @return (void)
 */
void site_open(Win* w, u8 from) {
    if (w->focus == FOCUS_SITE) {
        win_focus(w, FOCUS_PAGE);
        return;
    }
    if (pages_is_new_tab(tab_url(win_tab(w)))) {
        win_command(w, CMD_LOCATION);
        return;
    }
    bool keys = from && w->focus == FOCUS_CHROME;
    win_focus(w, FOCUS_SITE);
    if (w->focus != FOCUS_SITE || !win_tab(w))
        return;
    omni_clear(&w->omni);
    w->dl_open = false;
    site_look_end(w);
    w->site = (SiteCard){.right = from == H_SHIELD, .keys = keys, .ring = keys};
    read_facts(w);
    if (win_tucked(w)) {
        bool on       = w->mx >= 0 && w->mx < w->g.side.w + 20;
        w->side_open  = true;
        w->side_close = on ? 0 : now_ms();
    }
    w->site.at   = from == H_SHIELD ? SITE_BLOCK : SITE_CARD;
    w->site.knob = block_on(tab_url(win_tab(w)));
    w->site.bar  = follow_barred(win_tab(w));
    if (!w->site.at && (keys || !from))
        site_step(w, 1);
}

/**
 * Give the keyboard to a control of the open card, for assistive technology.
 * @param w (Win*)
 * @param item (int) SiteItem
 * @return (void)
 */
void site_enter(Win* w, int item) {
    if (w->focus != FOCUS_SITE || item == w->site.at || item < 0 || item >= SITE__N)
        return;
    w->site.at   = (u8)item;
    w->site.sure = 0;
    win_dirty(w, DIRTY(L_POPUP));
    plat_ax_changed(w);
}

/**
 * Delete what the site stored once this was asked for twice in a row, but not in one go.
 * @param w (Win*)
 * @return (void)
 */
static void clear_site(Win* w) {
    SiteCard* s = &w->site;
    f64 now     = now_ms();
    if (!(s->sure > 0))
        s->sure = now;
    if (now - s->sure < SURE_MS || !app.b)
        return;
    s->sure    = 0;
    Browser* b = tab_browser(win_tab(w));
    Str site   = site_of(tab_url(win_tab(w)));
    u64 bytes  = 0;
    char* own  = str_dupz(site);
    site       = str_c(own);
    if (site.n)
        pages_let_go(win_tab(w)->jar, site);
    browser_drop_resting(b);
    browser_erased(b, site);
    net_site_cookies(browser_net(b), site, true, &bytes);
    if (site.n)
        net_forget_site(browser_net(b), site);
    web_site_data(browser_runtime(b), browser_net(b), site, true);
    pages_show_again();
    free(own);
    site_look_end(w);
    s->cookies = 0;
    s->bytes = s->stored = 0;
    win_toast(w, "Cookies and site data cleared", 0);
}

/**
 * Open the page about what sites may do at the site of the page.
 * @param w (Win*)
 * @return (void)
 */
void site_open_permits(Win* w) {
    Buf origin = {0}, url = {0};
    permit_origin(tab_url(win_tab(w)), &origin);
    buf_puts(&url, S("about:permissions?site="));
    url_percent_encode(buf_str(&origin), "component", &url);
    if (win_tab(w)->jar)
        buf_printf(&url, "&with=%d", win_tab(w)->jar);
    win_focus(w, FOCUS_PAGE);
    win_open(w, buf_str(&url), true, w->active + 1);
    buf_free(&origin);
    buf_free(&url);
}

/**
 * Do what a control of the card is for.
 * @param w (Win*)
 * @param item (int) SiteItem
 * @return (void)
 */
void site_press(Win* w, int item) {
    static const int cmds[SITE__N] = {
        [SITE_COPY] = CMD_COPY_URL,         [SITE_ZOOM_OUT] = CMD_ZOOM_OUT,
        [SITE_ZOOM_RESET] = CMD_ZOOM_RESET, [SITE_ZOOM_IN] = CMD_ZOOM_IN,
        [SITE_FOLLOW] = CMD_FOLLOW_SITE,    [SITE_BLOCK] = CMD_BLOCK_SITE,
        [SITE_STOP] = CMD_STOP_RECORDING};
    chrome_layout(w);
    if (item <= SITE_CARD || item >= SITE__N || app.in_page || rect_empty(w->g.site_item[item]))
        return;
    if (item != SITE_CLEAR || w->site.at != SITE_CLEAR)
        w->site.sure = 0;
    w->site.at = (u8)item;
    if (item == SITE_CLEAR)
        clear_site(w);
    else if (item == SITE_PERMITS)
        site_open_permits(w);
    else if (item == SITE_LINKS) {
        Rect r = w->g.site_item[SITE_LINKS];
        link_site_menu(w, tab_url(win_tab(w)), r.x, r.y + r.h + 4);
    } else
        win_command(w, cmds[item]);
    win_dirty(w, DIRTY_UI);
}

/**
 * Handle a key of the card, given as the editing command that AppKit makes of it.
 * @param w (Win*)
 * @param cmd (Str)
 * @return (void)
 */
void site_key(Win* w, Str cmd) {
    static const char *const back[] = {"insertBacktab", "moveUp", "moveLeft"}, *const next[] = {
                                                                                   "insertTab",
                                                                                   "moveDown",
                                                                                   "moveRight"};
    u8 at = w->site.at;
    cmd   = mirror_arrow(cmd);
    for (size_t i = 0; i < ARRAY_LEN(next); i++)
        if (str_eq(cmd, str_c(next[i])) || str_eq(cmd, str_c(back[i]))) {
            site_step(w, str_eq(cmd, str_c(next[i])) ? 1 : -1);
            return;
        }
    if (str_eq(cmd, S("cancelOperation")) || str_eq(cmd, S("cancel"))) {
        if (w->site.keys)
            access_enter(w, (HitId){w->site.right ? H_SHIELD : H_SECURITY, 0});
        else
            win_focus(w, FOCUS_PAGE);
    } else if ((str_eq(cmd, S("insertNewline")) || str_eq(cmd, S(" "))) &&
               (!w->site.held || at == SITE_ZOOM_IN || at == SITE_ZOOM_OUT))
        site_press(w, at);
}

/**
 * Tell in plain words how the page of a tab came here.
 * @param t (const Tab*)
 * @return (Arrival)
 */
static Arrival arrival_of(const Tab* t) {
    Str url = tab_url(t);
    if (t->pending)
        return (Arrival){IC_GLOBE, false, "Connecting", "The site has not answered yet.", ""};
    if (t->failed && t->danger && str_starts(str_c(t->danger), S("plain ")))
        return (Arrival){IC_UNLOCK, false, "The page was not opened",
                         "Its address has no encryption.", "The page itself says more."};
    if (t->failed && t->danger && *t->danger)
        return (Arrival){IC_WARN, true, "The page was not opened", "This address may be dangerous.",
                         "The page itself says why."};
    if (t->failed)
        return (Arrival){IC_WARN, false, "The page did not load",
                         "The page itself says what went wrong.", "Reload to try again."};
    if (t->security == 2)
        return (Arrival){IC_WARN, true, "The connection is not secure",
                         "Parts of this page were not loaded securely.", ""};
    if (is_insecure(t, url))
        return (Arrival){IC_UNLOCK, true, "The connection is not secure",
                         "Others on the network can read and change",
                         "what this site sends and what you enter."};
    if (check_barred(t))
        return (Arrival){IC_INFO, false, "Your lists may block the check of this site",
                         "They refused parts of this page.",
                         "To allow them here, turn off blocking below."};
    if (refuses(t)) {
        const bool ours = block_on(url) || follow_barred(t);
        return (Arrival){IC_INFO, false, "This site keeps checking or refusing you",
                         "Often because of a VPN or a shared address.",
                         ours ? "If not, try it with the switches below off." : ""};
    }
    if (t->security == 1)
        return (Arrival){IC_LOCK, false, "The connection is secure",
                         "What you send and receive is encrypted.",
                         "Nobody on the way can read or change it."};
    if (url_of_web(url))
        return (Arrival){IC_GLOBE, false, "A server on this device",
                         "The page does not come from the network.", ""};
    if (str_starts(url, S("file:")))
        return (Arrival){IC_FILE, false, "A file on this device",
                         "It was opened without the network.", ""};
    if (str_starts(url, S("view-source:")))
        return (Arrival){IC_INFO, false, "The source of a page", "Shown as text; none of it runs.",
                         ""};
    if (str_starts(url, S("about:")) && !str_starts(url, S("about:blank")))
        return (Arrival){IC_INFO, false, "A page of this browser",
                         "It is made here, on this device.", ""};
    if (str_starts(url, S("chrome-extension:")))
        return (Arrival){IC_INFO, false, "A page of an extension",
                         "It comes from an extension you added.", ""};
    return (Arrival){IC_GLOBE, false, "A page without an address of its own",
                     "Another page made it, or it is empty.", ""};
}

/**
 * Return the first line of the card, which is also the name of the lock.
 * @param t (const Tab*)
 * @return (Str)
 */
Str site_headline(const Tab* t) { return str_c(arrival_of(t).title); }

/**
 * Append the number beside the shield; nothing while nothing was refused, or may be.
 * @param t (const Tab*)
 * @param out (Buf*)
 * @return (void)
 */
static void shield_count(const Tab* t, Buf* out) {
    if (!t->blocked || !block_on(tab_url(t)))
        return;
    if (t->blocked > 99)
        buf_puts(out, S("99+"));
    else
        buf_printf(out, "%d", t->blocked);
}

/**
 * Return the width of the shield with the number beside it.
 * @param w (Win*)
 * @return (f32)
 */
f32 shield_width(Win* w) {
    Buf b = {0};
    shield_count(win_tab(w), &b);
    f32 more = b.n ? ui_text_w(buf_str(&b), T_COUNT) - 1 : 0;
    buf_free(&b);
    return ceilf(26 + more);
}

/**
 * Draw the shield: green with a number once something was blocked, crossed out where that is off.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
void paint_shield(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    Rect r = w->g.shield;
    if (rect_empty(r))
        return;
    bool on   = block_on(tab_url(tab));
    Color ink = on && tab->blocked ? t->ok : t->dim;
    paint_hot(w, c, t, r, 6, H_SHIELD, 0);
    ui_icon(c, on ? IC_SHIELD : IC_SHIELD_OFF, r.x + 13, r.y + r.h / 2, 15, ink);
    Buf b = {0};
    shield_count(tab, &b);
    ui_text(c, (Rect){r.x + 21, r.y, r.w - 21, r.h}, buf_str(&b), T_COUNT, t->rest, TX_CLIP);
    buf_free(&b);
}

/**
 * Append where links to the site of a page open.
 * @param url (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void links_text(Str url, Buf* out) {
    int i = link_site_rule(url);
    if (i < 0)
        buf_puts(out, tr_text(S("Usual Place")));
    else
        link_goal_text(app.prof.set.rules.p[i].place, app.prof.set.rules.p[i].space, out);
}

/**
 * Place the controls of the card; what the page has no use for stays empty.
 * @param w (Win*)
 * @param g (Geom*) with site and site_row
 * @return (void)
 */
static void layout_items(Win* w, Geom* g) {
    Str url = tab_url(win_tab(w));
    Rect r = g->site, *it = g->site_item;
    f32 right = r.x + r.w - EDGE, zoom = g->site_row[SITE_ZOOM_OUT] + (ZOOM_H - BTN_H) / 2;
    if (url_of_web(url) || str_starts(url, S("file://")))
        it[SITE_COPY] = (Rect){right - 24, r.y + (HEAD_H - 28) / 2, 28, 28};
    it[SITE_ZOOM_IN]    = (Rect){right - 30, zoom, 30, BTN_H};
    it[SITE_ZOOM_RESET] = (Rect){right - 80, zoom, 50, BTN_H};
    it[SITE_ZOOM_OUT]   = (Rect){right - 110, zoom, 30, BTN_H};
    if (!url_of_web(url))
        return;
    bool large = app.prof.set.text == TEXT_LARGE;
    f32 wide   = large ? 74 : 64;
    if (permit_in_use(win_tab(w)))
        it[SITE_STOP] = (Rect){right - wide, g->site_row[SITE_STOP] + PAD + 4, wide, BTN_H};
    if (g->site_row[SITE_FOLLOW] > g->site_row[SITE_PERMITS])
        it[SITE_PERMITS] = (Rect){right - wide, g->site_row[SITE_PERMITS] + PAD + 4, wide, BTN_H};
    if (w->site.stored || w->site.cookies) {
        f32 bw         = w->site.sure > 0 ? (large ? 94 : 78) : large ? 62 : 54;
        it[SITE_CLEAR] = (Rect){right - bw, g->site_row[SITE_CLEAR] + PAD + 4, bw, BTN_H};
    }
    if (app.prof.set.no_follow && g->site_row[SITE_LINKS] > g->site_row[SITE_FOLLOW])
        it[SITE_FOLLOW] = (Rect){r.x + 8, g->site_row[SITE_FOLLOW] + 4, r.w - 16, 46};
    Buf where = {0};
    links_text(url, &where);
    f32 lw = MIN(ui_text_w(buf_str(&where), T_TAB_ON) + 32, LINKS_MAX_W);
    buf_free(&where);
    if (g->site_row[SITE_BLOCK] > g->site_row[SITE_LINKS])
        it[SITE_LINKS] =
            (Rect){right - lw, g->site_row[SITE_LINKS] + (ZOOM_H - BTN_H) / 2, lw, BTN_H};
    if (app.prof.set.block)
        it[SITE_BLOCK] = (Rect){r.x + 8, g->site_row[SITE_BLOCK] + 4, r.w - 16, 46};
}

/**
 * Return how many requests to other hosts than those listed were refused.
 * @param t (const Tab*)
 * @param top (const BlockedHost* const*)
 * @param n (int)
 * @return (int)
 */
static int refused_more(const Tab* t, const BlockedHost* const* top, int n) {
    int more = t->blocked;
    for (int i = 0; i < n; i++)
        more -= top[i]->n;
    return MAX(0, more);
}

/**
 * Return the height of the row about links from other programs.
 * @param w (const Win*)
 * @param web (bool) the page is from a site
 * @param h (f32) of the rest of the card
 * @return (f32)
 */
static f32 links_height(const Win* w, bool web, f32 h) {
    return web && !app.prof.incognito && h + ZOOM_H <= w->h - 16 ? ZOOM_H : 0;
}

/**
 * Return the height of a row about permissions or tracking.
 * @param w (const Win*)
 * @param web (bool) the page is from a site
 * @param h (f32) of the rest of the card
 * @param row (f32)
 * @return (f32) row or 0
 */
static f32 spare_row(const Win* w, bool web, f32 h, f32 row) {
    return web && h + row <= w->h - 16 ? row : 0;
}

/**
 * Return how many lines the card has about hosts that were refused.
 * @param t (const Tab*)
 * @param url (Str)
 * @param room (f32)
 * @return (int)
 */
static int host_lines(const Tab* t, Str url, f32 room) {
    const BlockedHost* top[HOSTS_MAX];
    int hosts = url_of_web(url) && block_on(url) ? top_hosts(t, top, HOSTS_MAX) : 0;
    return MIN(hosts + (hosts && refused_more(t, top, hosts) > 0), MAX(0, (int)(room / HOST_H)));
}

/**
 * Place the card below the address, as tall as what it says needs and the window has.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
void site_layout(Win* w, Geom* g) {
    SiteCard* s = &w->site;
    Tab* t      = win_tab(w);
    if (!t || w->focus != FOCUS_SITE)
        return;
    Str url = tab_url(t);
    if (s->tab != t->id || s->state != state_of(t))
        read_facts(w);
    look_take(w);
    bool web = url_of_web(url), side = win_side(w);
    bool tall  = web && (t->pending || t->failed || *arrival_of(t).more);
    Rect from  = side ? g->pill : g->addr;
    bool large = app.prof.set.text == TEXT_LARGE;
    f32 W      = MIN(large ? SITE_W_LARGE : SITE_W, w->w - 16);
    f32 x      = s->right && !side ? from.x + from.w - W : from.x;
    f32 origin = 2 * PAD + TITLE_H + NOTE_H * (tall ? 2 : 1), row = 2 * PAD + TITLE_H + NOTE_H;
    f32 use = web && permit_in_use(t) ? row : 0;
    f32 h = HEAD_H + origin + use + ZOOM_H + (web ? 2 * row : 0), y = from.y + from.h + 6;
    f32 permits = spare_row(w, web, h, row), follow = spare_row(w, web, h + permits, row);
    f32 links = links_height(w, web, h + permits + follow);
    h += permits + follow + links;
    int lines = host_lines(t, url, w->h - 8 - y - h - PAD);
    h += lines > 0 ? (f32)lines * HOST_H + 6 : 0;
    y       = MAX(8, MIN(y, w->h - 8 - h));
    s->to_h = h;
    if (!(s->h > 0) || app.reduce_motion)
        s->h = h;
    g->site     = (Rect){roundf(CLAMP(x, 8, MAX(8, w->w - 8 - W))), roundf(y), W, roundf(s->h)};
    f32* top_of = g->site_row;
    top_of[SITE_CARD]     = g->site.y + HEAD_H;
    top_of[SITE_STOP]     = top_of[SITE_CARD] + origin;
    top_of[SITE_ZOOM_OUT] = top_of[SITE_STOP] + use;
    top_of[SITE_CLEAR]    = top_of[SITE_ZOOM_OUT] + ZOOM_H;
    top_of[SITE_PERMITS]  = top_of[SITE_CLEAR] + row;
    top_of[SITE_FOLLOW]   = top_of[SITE_PERMITS] + permits;
    top_of[SITE_LINKS]    = top_of[SITE_FOLLOW] + follow;
    top_of[SITE_BLOCK]    = top_of[SITE_LINKS] + links;
    g->site_lines         = lines;
    layout_items(w, g);
}

/**
 * Return what is at a point of the card.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when it is not there
 */
HitId site_hit(Win* w, f32 x, f32 y) {
    if (w->focus != FOCUS_SITE || !in(w->g.site, x, y))
        return (HitId){0, 0};
    for (int i = SITE_CARD + 1; i < SITE__N; i++)
        if (in(w->g.site_item[i], x, y))
            return (HitId){H_SITE, i};
    return (HitId){H_SITE, SITE_CARD};
}

/**
 * Move the switches of the card and its lower edge.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while something moves
 */
bool site_animate(Win* w, f32 dt) {
    SiteCard* s = &w->site;
    if (w->focus != FOCUS_SITE)
        return false;
    bool moving = motion_go(&s->knob, block_on(tab_url(win_tab(w))), MOTION_ENTER, dt, .02f);
    moving |= motion_go(&s->bar, follow_barred(win_tab(w)), MOTION_ENTER, dt, .02f);
    moving |= motion_go(&s->h, s->to_h, MOTION_FOLD, dt, .6f);
    moving |= s->look != NULL;
    if (moving || w->dirty & DIRTY(L_CHROME))
        w->dirty |= DIRTY(L_POPUP);
    return moving;
}

/**
 * Append who vouches for the site and until when.
 * @param cert (const NetCert*)
 * @param out (Buf*)
 * @return (void)
 */
static void certificate_text(const NetCert* cert, Buf* out) {
    char day[24] = "";
    time_t end   = (time_t)(cert->until / 1000);
    struct tm tm = {0};
    if (os_local_time(end, &tm))
        words_time(day, sizeof day, "%e %b %Y", &tm);
    buf_puts(out, tr_text(S("Verified by ")));
    buf_puts(out, cert->issuer[0] ? str_c(cert->issuer) : tr_text(S("a certificate")));
    buf_printf(out, tr(" until %s"), day + (day[0] == ' '));
}

/**
 * Append what the site stored, or what it means to delete that.
 * @param s (const SiteCard*)
 * @param out (Buf*)
 * @return (void)
 */
static void stored_text(const SiteCard* s, Buf* out) {
    if (s->sure > 0)
        buf_puts(out, tr_text(S("You may be signed out.")));
    else if (!s->cookies && !s->stored)
        buf_puts(out, s->look ? tr_text(S("Looking for them")) : tr_text(S("Nothing stored")));
    else {
        if (s->cookies)
            buf_printf(out, trn(s->cookies, "%zu cookie", "%zu cookies"), s->cookies);
        if (s->look && !s->stored)
            return;
        if (s->cookies)
            buf_puts(out, S(", "));
        size_text(out, (i64)(s->bytes + s->stored));
        buf_puts(out, s->cookies ? tr_text(S(" in all")) : tr_text(S(" of site data")));
    }
}

/**
 * Append what the site may do that others may not, or not.
 * @param t (const Tab*)
 * @param out (Buf*)
 * @return (void)
 */
static void permits_text(const Tab* t, Buf* out) {
    u32 may = 0, not = 0;
    for (int i = 0; i < PERM__N; i++) {
        PermState s = permit_now(t, (Permission)i);
        if (s == permit_default(&app.prof, (Permission)i))
            continue;
        may |= s == PERM_ALLOW ? PERM_BIT(i) : 0;
        not |= s == PERM_BLOCK ? PERM_BIT(i) : 0;
    }
    int yes = __builtin_popcount(may), no = __builtin_popcount(not);
    if (yes + no > 2 || (yes && no))
        buf_printf(out, tr("%d allowed, %d blocked"), yes, no);
    else if (yes + no) {
        permit_in_words(may | not, out);
        buf_puts(out, yes ? tr_text(S(" allowed")) : tr_text(S(" blocked")));
    } else
        buf_puts(out, tr_text(S("The site has to ask")));
}

/**
 * Append how many requests of the page were refused.
 * @param t (const Tab*)
 * @param out (Buf*)
 * @return (void)
 */
static void blocked_text(const Tab* t, Buf* out) {
    if (!app.prof.set.block)
        buf_puts(out, tr_text(S("Off for all sites in Settings")));
    else if (!block_on(tab_url(t)))
        buf_puts(out, tr_text(S("Allowed on this site")));
    else if (t->blocked)
        buf_printf(out,
                   trn((u64)t->blocked, "%d request blocked on this page",
                       "%d requests blocked on this page"),
                   t->blocked);
    else
        buf_puts(out, tr_text(S("Nothing blocked on this page")));
}

/**
 * Return the zoom of the page of a tab in percent, or the size of the text in the reader, which the
 * same buttons change.
 * @param t (const Tab*)
 * @return (int)
 */
static int percent(const Tab* t) {
    return t->reader ? reader_percent() : t->page ? (int)lroundf(page_zoom(t->page) * 100) : 100;
}

/**
 * Append what assistive technology calls a control of the card, or all that the card says.
 * @param w (Win*)
 * @param item (int) SiteItem
 * @param out (Buf*)
 * @return (void)
 */
void site_name(Win* w, int item, Buf* out) {
    static const char* const names[SITE__N] = {[SITE_COPY]     = "Copy address",
                                               [SITE_ZOOM_OUT] = "Zoom out",
                                               [SITE_ZOOM_IN]  = "Zoom in",
                                               [SITE_FOLLOW]   = "Prevent cross-site tracking",
                                               [SITE_BLOCK]    = "Block ads and trackers",
                                               [SITE_PERMITS]  = "Change permissions"};
    const Tab* t                            = win_tab(w);
    if (item == SITE_ZOOM_RESET)
        buf_printf(out,
                   t->reader ? tr("Actual size, text in the reader is %d%%")
                             : tr("Actual size, zoom is %d%%"),
                   percent(t));
    else if (item == SITE_CLEAR) {
        buf_puts(out, w->site.sure > 0 ? tr_text(S("Clear now. "))
                                       : tr_text(S("Clear cookies and site data, ")));
        stored_text(&w->site, out);
    } else if (item == SITE_LINKS) {
        buf_puts(out, tr_text(S("Links from other programs open in ")));
        links_text(tab_url(t), out);
    } else if (item == SITE_CARD) {
        Arrival o = arrival_of(t);
        buf_printf(out, "%s. %s ", tr(o.title), tr(o.note));
        if (w->site.proven)
            certificate_text(&w->site.cert, out);
        else
            buf_puts(out, tr_text(str_c(o.more)));
    } else if (item == SITE_STOP) {
        buf_puts(out, tr_text(S("Stop: ")));
        permit_in_words(permit_in_use(t), out);
        buf_puts(out, tr_text(S(" in use")));
    } else if (item > 0 && item < SITE__N)
        buf_puts(out, tr_text(str_c(names[item])));
}

/**
 * Draw the icon, the title and the note of a row.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect) from the top of the row to its end; text stops at the right edge
 * @param ic (Icon)
 * @param title (const char*)
 * @param note (Str)
 * @param ink (Color) of the icon
 * @return (void)
 */
static void paint_fact(Canvas* c, const Theme* t, Rect r, Icon ic, const char* title, Str note,
                       Color ink) {
    ui_icon(c, ic, r.x + 23, r.y + PAD + TITLE_H / 2, 15, ink);
    f32 x = r.x + TEXT_X, tw = r.w - TEXT_X;
    ui_text(c, (Rect){x, r.y + PAD, tw, TITLE_H}, str_c(title), T_BODY, t->text, TX_FADE);
    ui_text(c, (Rect){x, r.y + PAD + TITLE_H, tw, NOTE_H}, note, T_SMALL, t->dim, TX_FADE);
}

/**
 * Draw the ring around the control that has the keyboard, once the keyboard is in use.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param item (int) SiteItem
 * @param r (Rect)
 * @param rad (f32)
 * @return (void)
 */
static void paint_ring(Win* w, Canvas* c, const Theme* t, int item, Rect r, f32 rad) {
    if (w->site.ring && w->site.at == item)
        ui_border(c, grow(r, 2), rad + 2, 2, t->accent);
}

/**
 * Append a host, without its beginning when there is no room: the end tells whose it is.
 * @param host (Str)
 * @param room (f32)
 * @param out (Buf*) empty
 * @return (void)
 */
void host_text(Str host, f32 room, Buf* out) {
    f32 full = ui_text_w(host, T_BOLD), each = full / (f32)MAX(1, host.n);
    buf_puts(out, host);
    while (full > room && host.n > 1) {
        size_t cut = 1 + (size_t)((full - room) / each / 2);
        cut        = MIN(cut, host.n - 1);
        host       = str_sub(host, cut + (host.p[cut] == '.'), host.n);
        out->n     = 0;
        buf_puts(out, S("\xE2\x80\xA6"));
        buf_puts(out, host);
        full = ui_text_w(buf_str(out), T_BOLD);
    }
}

/**
 * Draw the name of the site and the button that copies the address.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (Tab*)
 * @return (void)
 */
static void paint_head(Win* w, Canvas* c, const Theme* t, Tab* tab) {
    Rect r = w->g.site, copy = w->g.site_item[SITE_COPY];
    Str url = tab_url(tab), host = omni_display(url).host;
    if (str_starts(url, S("about:")))
        ui_icon(c, IC_INFO, r.x + 23, r.y + HEAD_H / 2, 15, t->dim);
    else {
        tab_find_icon(tab);
        site_icon(c, t, tab->icon, url, r.x + 23, r.y + HEAD_H / 2, 16);
    }
    f32 end = rect_empty(copy) ? r.x + r.w - 16 : copy.x - 6, tw = end - r.x - TEXT_X;
    Buf name = {0};
    if (host.n)
        host_text(host, tw, &name);
    else
        buf_puts(&name, tab_label(tab));
    ui_text(c, (Rect){r.x + TEXT_X, r.y, tw, HEAD_H}, buf_str(&name), T_BOLD, t->text, TX_FADE);
    buf_free(&name);
    if (!rect_empty(copy)) {
        paint_hot(w, c, t, copy, 7, H_SITE, SITE_COPY);
        ui_icon(c, IC_COPY, copy.x + 14, copy.y + 14, 15, t->dim);
        paint_ring(w, c, t, SITE_COPY, copy, 7);
    }
    Paint line = paint_color(col_a(t->text, .1f));
    canvas_fill_rect(c, (Rect){r.x + 1, snap(r.y + HEAD_H, w->dpr), r.w - 2, 1 / w->dpr}, &line);
}

/**
 * Draw the row about the connection.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
static void paint_arrival(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    Rect r    = {w->g.site.x, w->g.site_row[SITE_CARD], w->g.site.w - 16, 0};
    Arrival o = arrival_of(tab);
    Buf more  = {0};
    if (w->site.proven && !tab->pending && !tab->failed && !refuses(tab))
        certificate_text(&w->site.cert, &more);
    else
        buf_puts(&more, str_c(o.more));
    paint_fact(c, t, r, o.icon, o.title, str_c(o.note), o.bad ? t->bad : t->dim);
    ui_text(c, (Rect){r.x + TEXT_X, r.y + PAD + TITLE_H + NOTE_H, r.w - TEXT_X, NOTE_H},
            buf_str(&more), T_SMALL, t->dim, TX_FADE);
    buf_free(&more);
}

/**
 * Draw the ground of a button; where more contrast is wanted it has an edge instead.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param px (f32) of the edge
 * @return (void)
 */
void paint_quiet(Canvas* c, const Theme* t, Rect r, f32 px) {
    if (app.more_contrast)
        ui_border(c, r, 7, px, t->card_edge);
    else
        ui_rrect(c, r, 7, col_a(t->text, QUIET));
}

/**
 * Draw the zoom and its three buttons, which share one ground.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
static void paint_zoom(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    const Rect *it = w->g.site_item, out = it[SITE_ZOOM_OUT], in_ = it[SITE_ZOOM_IN];
    f32 x = w->g.site.x, y = w->g.site_row[SITE_ZOOM_OUT];
    ui_icon(c, IC_SEARCH, x + 23, y + ZOOM_H / 2, 15, t->dim);
    ui_text(c, (Rect){x + TEXT_X, y, out.x - x - TEXT_X - 6, ZOOM_H},
            tab->reader                   ? S("Text in the reader")
            : url_host_of(tab_url(tab)).n ? S("Zoom on this site")
                                          : S("Zoom"),
            T_BODY, t->text, TX_FADE);
    paint_quiet(c, t, (Rect){out.x, out.y, in_.x + in_.w - out.x, out.h}, 1 / w->dpr);
    for (int i = SITE_ZOOM_OUT; i <= SITE_ZOOM_IN; i++) {
        paint_hot(w, c, t, it[i], 7, H_SITE, i);
        paint_ring(w, c, t, i, it[i], 7);
    }
    int now = percent(tab);
    Buf b   = {0};
    buf_printf(&b, "%d%%", now);
    ui_icon(c, IC_MINUS, out.x + out.w / 2, out.y + out.h / 2, 13, t->text);
    ui_icon(c, IC_PLUS, in_.x + in_.w / 2, in_.y + in_.h / 2, 13, t->text);
    ui_text(c, it[SITE_ZOOM_RESET], buf_str(&b), T_TAB,
            now == 100 && !hot(w, H_SITE, SITE_ZOOM_RESET) ? t->dim : t->text, TX_CENTER | TX_CLIP);
    buf_free(&b);
}

/**
 * Draw what the site stored and the button that clears it.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_stored(Win* w, Canvas* c, const Theme* t) {
    Rect b = w->g.site_item[SITE_CLEAR], r = {w->g.site.x, w->g.site_row[SITE_CLEAR], 0, 0};
    r.w      = (rect_empty(b) ? r.x + w->g.site.w - 16 : b.x - 8) - r.x;
    Buf note = {0};
    bool ask = w->site.sure > 0;
    stored_text(&w->site, &note);
    paint_fact(c, t, r, IC_COOKIE, "Cookies and site data", buf_str(&note), t->dim);
    buf_free(&note);
    if (rect_empty(b))
        return;
    if (ask)
        ui_rrect(c, b, 7, t->bad);
    else
        paint_quiet(c, t, b, 1 / w->dpr);
    paint_hot(w, c, t, b, 7, H_SITE, SITE_CLEAR);
    ui_text(c, b, ask ? S("Clear Now") : S("Clear"), T_TAB_ON, ask ? on_bad(t) : t->text,
            TX_CENTER | TX_CLIP);
    paint_ring(w, c, t, SITE_CLEAR, b, 7);
}

/**
 * Draw where links to the site open, on the button that changes it.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param url (Str)
 * @return (void)
 */
static void paint_links(Win* w, Canvas* c, const Theme* t, Str url) {
    Rect b = w->g.site_item[SITE_LINKS];
    if (rect_empty(b))
        return;
    f32 x = w->g.site.x, y = w->g.site_row[SITE_LINKS];
    ui_icon(c, IC_EXPAND, x + 23, y + ZOOM_H / 2, 15, t->dim);
    ui_text(c, (Rect){x + TEXT_X, y, b.x - x - TEXT_X - 6, ZOOM_H}, S("Links from other apps"),
            T_BODY, t->text, TX_FADE);
    paint_quiet(c, t, b, 1 / w->dpr);
    paint_hot(w, c, t, b, 7, H_SITE, SITE_LINKS);
    Buf where = {0};
    links_text(url, &where);
    ui_text(c, (Rect){b.x + 10, b.y, b.w - 32, b.h}, buf_str(&where), T_TAB_ON, t->text, TX_FADE);
    buf_free(&where);
    ui_icon(c, IC_DOWN, b.x + b.w - 13, b.y + b.h / 2, 11, t->dim);
    paint_ring(w, c, t, SITE_LINKS, b, 7);
}

/**
 * Draw a row with a button at its end.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param item (int) SiteItem of the button
 * @param ic (Icon)
 * @param title (const char*)
 * @param note (Str)
 * @param label (Str)
 * @return (void)
 */
static void paint_row(Win* w, Canvas* c, const Theme* t, int item, Icon ic, const char* title,
                      Str note, Str label) {
    Rect b = w->g.site_item[item], r = {w->g.site.x, w->g.site_row[item], 0, 0};
    bool bad = item == SITE_STOP;
    r.w      = b.x - 8 - r.x;
    paint_fact(c, t, r, ic, title, note, bad ? t->bad : t->dim);
    if (bad)
        ui_rrect(c, b, 7, t->bad);
    else
        paint_quiet(c, t, b, 1 / w->dpr);
    paint_hot(w, c, t, b, 7, H_SITE, item);
    ui_text(c, b, label, T_TAB_ON, bad ? on_bad(t) : t->text, TX_CENTER | TX_CLIP);
    paint_ring(w, c, t, item, b, 7);
}

/**
 * Draw what the page uses now with the button that stops it, and what the site may do.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
static void paint_permits(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    u32 use = permit_in_use(tab);
    Buf b   = {0};
    if (!rect_empty(w->g.site_item[SITE_STOP])) {
        permit_in_words(use, &b);
        paint_row(w, c, t, SITE_STOP, permit_icon_of(use), "In use by this page", buf_str(&b),
                  S("Stop"));
        b.n = 0;
    }
    if (!rect_empty(w->g.site_item[SITE_PERMITS])) {
        permits_text(tab, &b);
        paint_row(w, c, t, SITE_PERMITS, IC_CHECK, "Permissions", buf_str(&b), S("Change"));
    }
    buf_free(&b);
}

/**
 * Draw a switch, which slides from off (0) to on (1).
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect) 34 by 20
 * @param on (f32)
 * @return (void)
 */
void paint_switch(Canvas* c, const Theme* t, Rect r, f32 on) {
    ui_rrect(c, r, r.h / 2, switch_off_color(t));
    ui_rrect(c, r, r.h / 2, col_a(t->accent, on));
    Rect knob = {r.x + 2 + on * (r.w - r.h), r.y + 2, r.h - 4, r.h - 4};
    ui_shadow(c, knob, knob.h / 2, .5f, 1, (Color){0, 0, 0, .3f});
    ui_rrect(c, knob, knob.h / 2, switch_knob_color(t, on >= .5f));
}

/**
 * Draw the hosts that were refused, those with most requests first, and how many are left out.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @param y (f32) top of the first line
 * @return (void)
 */
static void paint_hosts(Win* w, Canvas* c, const Theme* t, const Tab* tab, f32 y) {
    const BlockedHost* top[HOSTS_MAX];
    int n = top_hosts(tab, top, HOSTS_MAX), lines = w->g.site_lines;
    if (n > lines || (n == lines && refused_more(tab, top, n)))
        n = MAX(0, lines - 1);
    f32 x = w->g.site.x + TEXT_X, right = w->g.site.x + w->g.site.w - EDGE;
    for (int i = 0; i < n; i++, y += HOST_H) {
        Buf b = {0};
        buf_printf(&b, "%d", top[i]->n);
        ui_text(c, (Rect){x, y, right - x - 40, HOST_H}, str_c(top[i]->host), T_SMALL, t->text,
                TX_FADE);
        ui_text(c, (Rect){right - 36, y, 36, HOST_H}, buf_str(&b), T_SMALL, t->dim, TX_RIGHT);
        buf_free(&b);
    }
    int more = refused_more(tab, top, n);
    if (n == lines || !more)
        return;
    Buf b = {0};
    buf_printf(&b, n ? tr("and %d more to other hosts") : tr("%d to several hosts"), more);
    ui_text(c, (Rect){x, y, right - x, HOST_H}, buf_str(&b), T_SMALL, t->dim, TX_FADE);
    buf_free(&b);
}

/**
 * Draw the switch for blocking on this site with what was blocked.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
static void paint_blocking(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    Rect it = w->g.site_item[SITE_BLOCK], r = w->g.site;
    r.y     = w->g.site_row[SITE_BLOCK];
    bool on = block_on(tab_url(tab)), can = !rect_empty(it);
    Buf note = {0};
    blocked_text(tab, &note);
    if (can)
        paint_hot(w, c, t, it, 7, H_SITE, SITE_BLOCK);
    r.w -= can ? 58 : 16;
    paint_fact(c, t, r, on ? IC_SHIELD : IC_SHIELD_OFF, "Block ads and trackers", buf_str(&note),
               on && tab->blocked ? t->ok : t->dim);
    buf_free(&note);
    if (can) {
        paint_switch(c, t, (Rect){it.x + it.w - 40, it.y + 13, 34, 20}, w->site.knob);
        paint_ring(w, c, t, SITE_BLOCK, grow(it, -2), 6);
    }
    if (w->g.site_lines)
        paint_hosts(w, c, t, tab, r.y + 2 * PAD + TITLE_H + NOTE_H - 4);
}

/**
 * Draw the switch that keeps the other sites of the page apart.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_follow(Win* w, Canvas* c, const Theme* t) {
    Rect it = w->g.site_item[SITE_FOLLOW], r = w->g.site;
    r.y      = w->g.site_row[SITE_FOLLOW];
    bool can = !rect_empty(it);
    if (w->g.site_row[SITE_LINKS] <= r.y)
        return;
    if (can)
        paint_hot(w, c, t, it, 7, H_SITE, SITE_FOLLOW);
    r.w -= can ? 58 : 16;
    paint_fact(c, t, r, IC_PERSON, "Prevent cross-site tracking",
               !can                        ? S("Off for all sites in Settings")
               : follow_barred(win_tab(w)) ? S("Cookies of other sites are kept apart")
                                           : S("Allowed on this site"),
               t->dim);
    if (!can)
        return;
    paint_switch(c, t, (Rect){it.x + it.w - 40, it.y + 13, 34, 20}, w->site.bar);
    paint_ring(w, c, t, SITE_FOLLOW, grow(it, -2), 6);
}

/**
 * Tell whether a switch of the card is on.
 * @param w (Win*)
 * @param item (int) SiteItem
 * @return (bool)
 */
bool site_switch(Win* w, int item) {
    Str url = tab_url(win_tab(w));
    return (item == SITE_BLOCK && block_on(url)) ||
           (item == SITE_FOLLOW && follow_barred(win_tab(w)));
}

/**
 * Draw the card.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void site_paint(Win* w, Canvas* c, const Theme* t) {
    Tab* tab = win_tab(w);
    Rect r   = w->g.site;
    paint_card(c, t, r, 12, 1 / w->dpr);
    canvas_save(c);
    canvas_clip_rect(c, r);
    paint_head(w, c, t, tab);
    paint_arrival(w, c, t, tab);
    paint_zoom(w, c, t, tab);
    if (url_of_web(tab_url(tab))) {
        paint_stored(w, c, t);
        paint_permits(w, c, t, tab);
        paint_follow(w, c, t);
        paint_links(w, c, t, tab_url(tab));
        paint_blocking(w, c, t, tab);
    }
    canvas_restore(c);
}
