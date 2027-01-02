#include "keep_ui.h"
#include "translate.h"
#include "export_ui.h"
#include "kit.h"
#include "net.h"
#include "same.h"
#include "vault.h"
#include "web.h"
#include "live.h"
#include "window_priv.h"
#include <stdio.h>

#define NAME_MAX_LEN 120

/**
 * Return what the page at the address of a tab is called: the last one that came from there while
 * an error is shown in its place.
 * @param t (const Tab*)
 * @return (Str) empty when that is not known
 */
Str tab_called(const Tab* t) {
    if (!t->failed)
        return str_c(t->title);
    if (t->home && t->home_title && *t->home_title && !strcmp(t->home, t->url))
        return str_c(t->home_title);
    return profile_title(&app.prof, str_c(t->url));
}

/**
 * Return what a tab is called: the user's name for it, the title of its page, or its address.
 * @param t (const Tab*)
 * @return (Str)
 */
Str tab_label(const Tab* t) {
    if (t->failed && !t->name && t->home_title && *t->home_title)
        return str_c(t->home_title);
    return str_c(t->name ? t->name : t->title && *t->title ? t->title : t->url ? t->url : "");
}

/**
 * Return a name for a tab as it is kept, without spaces around it and not too long.
 * @param name (Str)
 * @return (char*) NULL for an empty one
 */
char* tab_name_new(Str name) {
    name = str_cut(str_trim(name), NAME_MAX_LEN);
    return name.n ? str_dupz(name) : NULL;
}

/**
 * Give a tab a name that stays whatever its page says; an empty one takes it back.
 * @param t (Tab*) in a window
 * @param name (Str)
 * @return (void)
 */
void tab_name_set(Tab* t, Str name) {
    free(t->name);
    t->name = tab_name_new(name);
    if (win_tab(t->win) == t)
        win_update_title(t->win);
    win_dirty(t->win, DIRTY_UI);
    plat_ax_changed(t->win);
    session_touch();
}

/**
 * Ask for the name of a tab.
 * @param w (Win*)
 * @param t (Tab*) of that window
 * @return (void)
 */
void tab_name_ask(Win* w, Tab* t) {
    Buf name = {0};
    Str text = S("The tab keeps this name whatever its page is called. Leave it empty to have the "
                 "title of the page again.");
    int ok   = plat_dialog(w, 2, "Rename tab", text, tab_label(t), &name, NULL);
    if (ok && tabs_find(w, t) >= 0 && (t->name || !str_eq(buf_str(&name), tab_label(t))))
        tab_name_set(t, buf_str(&name));
    buf_free(&name);
}

/**
 * Write what was copied as one line.
 * @param s (Str)
 * @param search (bool) it is no address, whatever it looks like
 * @param out (Buf*)
 * @return (void)
 */
static void one_line(Str s, bool search, Buf* out) {
    s        = str_cut(str_trim(s), 100000);
    size_t n = 0;
    while (n < s.n && s.p[n] != '\n' && s.p[n] != '\r')
        n++;
    bool address = !search && str_find(str_sub(s, 0, n), S("://")) > 0 && str_find_ch(s, ' ') < 0;
    if (address && str_find(str_sub(s, n, s.n), S("://")) >= 0)
        s = str_sub(s, 0, n);
    for (size_t i = 0; i < s.n; i++)
        if (s.p[i] != '\n' && s.p[i] != '\r')
            buf_putc(out, s.p[i]);
        else if (!address)
            buf_putc(out, ' ');
}

/**
 * Go to the address on the clipboard, or search for the text there, in this tab.
 * @param w (Win*)
 * @param search (bool) also when it is an address
 * @return (void)
 */
static void paste_go(Win* w, bool search) {
    Buf text = {0}, one = {0}, url = {0};
    plat_clip_read(&text);
    one_line(buf_str(&text), search, &one);
    int engine = app.prof.set.engine;
    if ((search ? omni_search(buf_str(&one), engine, &url)
                : omni_classify(buf_str(&one), engine, &url)) == OMNI_EMPTY)
        win_toast(w, "There is no text to paste", 0);
    else {
        win_focus(w, FOCUS_PAGE);
        win_navigate(w, buf_str(&url));
    }
    buf_free(&text);
    buf_free(&one);
    buf_free(&url);
}

/**
 * Write the page of a tab as a Markdown link, with the title of the page.
 * @param t (const Tab*)
 * @param out (Buf*)
 * @return (void)
 */
void markdown_link(const Tab* t, Buf* out) {
    Str title = str_trim(str_c(t->title ? t->title : ""));
    Buf url   = {0};
    address_tidy(str_c(t->url), &url);
    if (!title.n)
        title = buf_str(&url);
    buf_putc(out, '[');
    for (size_t i = 0; i < title.n; i++) {
        char c = title.p[i];
        if (strchr("\\[]*_`<>", c) && c)
            buf_putc(out, '\\');
        buf_putc(out, (u8)c < ' ' ? ' ' : c);
    }
    buf_puts(out, S("]("));
    address_markdown(buf_str(&url), out);
    buf_putc(out, ')');
    buf_free(&url);
}

/**
 * Copy the address of a tab in another form than it has.
 * @param w (Win*)
 * @param t (const Tab*)
 * @param cmd (int) CMD_COPY_MARKDOWN or CMD_COPY_CLEAN
 * @return (void)
 */
static void copy_as(Win* w, const Tab* t, int cmd) {
    Buf b           = {0};
    const char* say = "Markdown link copied";
    if (cmd == CMD_COPY_MARKDOWN)
        markdown_link(t, &b);
    else
        say = address_strip(str_c(t->url), &b) ? "Address copied without its tracking parts"
                                               : "Address copied; it has no tracking parts";
    plat_clip_write(buf_str(&b));
    win_toast(w, say, 0);
    buf_free(&b);
}

/**
 * Call a function for each tab with a page of a site, previews included, and count them.
 * @param jar (int) whose sign-ins the page has
 * @param site (Str)
 * @param f (void (*)(Tab*)) or NULL
 * @return (int)
 */
static int site_tabs(int jar, Str site, void (*f)(Tab*)) {
    int n = 0;
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        for (size_t k = 0; k <= w->tabs.n; k++) {
            Tab* t = k < w->tabs.n ? w->tabs.p[k] : w->peek;
            if (!t || t->jar != jar || (!t->page && !t->memo) ||
                !str_eq(site_of(str_c(t->url)), site))
                continue;
            n++;
            if (f)
                f(t);
        }
    }
    return n;
}

/**
 * Take the page of a tab away with all it holds of a visit, but for the addresses it went through.
 * @param t (Tab*)
 * @return (void)
 */
static void let_go(Tab* t) {
    SessTab s = {.at = -1};
    sleep_trail(t, &s);
    if (t->offer && !t->offer->ready)
        login_drop(t);
    tab_drop_page(t);
    if (t->thumb)
        surface_free(t->thumb);
    t->thumb = NULL;
    same_unsee(t);
    sleep_restore(t, &s);
    for (size_t i = 0; i < s.trail.n; i++)
        free((char*)s.trail.p[i].url.p);
    vec_free(&s.trail);
}

/**
 * Take the pages of sites away, as one that is still there could store again what is erased; but
 * not where the user has typed something.
 * @param jar (int) whose sign-ins they have, or -1 for all
 * @param site (Str) empty for all
 * @return (void)
 */
void pages_let_go(int jar, Str site) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        for (size_t k = 0; k <= w->tabs.n; k++) {
            Tab* t = k < w->tabs.n ? w->tabs.p[k] : w->peek;
            if (!t || (!t->page && !t->memo) || (jar >= 0 && t->jar != jar) ||
                !str_starts(str_c(t->url), S("http")) ||
                (site.n && !str_eq(site_of(str_c(t->url)), site)) ||
                (t->page ? page_typed(t->page) : page_state_typed(t->memo)))
                continue;
            let_go(t);
        }
    }
}

/**
 * Load the tabs again that are on screen and lost their page.
 * @return (void)
 */
void pages_show_again(void) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w   = app.wins.p[i];
        Tab* on  = win_base(w);
        bool all = true;
        for (int k = 0; on && k < split_count(on); k++)
            all = all && (split_tab(on, k)->page || split_tab(on, k)->away);
        if (w->peek)
            tab_ensure(w->peek);
        if (w->peek && on)
            tab_ensure(on);
        else if (on && !all)
            win_select(w, w->active);
    }
}

/**
 * Erase what a site has stored for the sign-ins of the tab in front and what else shows the user as
 * signed in there, and load its pages again.
 * @param w (Win*) that says what was done
 * @param site (Str) registrable domain, or a host without one
 * @return (void)
 */
void site_sign_out(Win* w, Str site) {
    if (app.in_page || !app.b)
        return;
    const Tab* t = win_tab(w);
    Browser* b   = t ? tab_browser(t) : app.b;
    Net* net     = browser_net(b);
    char* own    = str_dupz(site);
    site         = str_c(own);
    u64 bytes    = 0;
    int tabs     = site_tabs(t ? t->jar : 0, site, let_go);
    browser_drop_resting(b);
    browser_erased(b, site);
    size_t n = net_site_cookies(net, site, true, &bytes);
    bytes += web_site_data(browser_runtime(b), net, site, true);
    net_forget_site(net, site);
    pages_show_again();
    Buf say = {0};
    buf_printf(&say, tr("Signed out of %s: "), own);
    if (!n && !bytes)
        buf_puts(&say, tr_text(S("nothing was stored")));
    else {
        buf_printf(&say, n == 1 ? tr("one cookie, ") : tr("%zu cookies, "), n);
        size_text(&say, (i64)bytes);
        buf_puts(&say, tr_text(S(" erased")));
    }
    if (tabs > 1)
        buf_printf(&say, tr(", %d tabs start anew"), tabs);
    buf_putc(&say, 0);
    win_toast(w, say.p, 0);
    buf_free(&say);
    free(own);
}

/**
 * Ask, then sign out of the site in front.
 * @param w (Win*)
 * @param t (const Tab*)
 * @return (void)
 */
static void ask_sign_out(Win* w, const Tab* t) {
    char* site = str_dupz(site_of(str_c(t->url)));
    Buf head = {0}, msg = {0};
    int tabs = site_tabs(t->jar, str_c(site), NULL);
    buf_printf(&head, tr("Sign out of %s?%c"), site, 0);
    buf_printf(
        &msg,
        tr("Its cookies and all it has stored here will be erased. Other sites are left alone. "));
    if (tabs > 1)
        buf_printf(&msg, tr("The %d tabs that show it start anew"), tabs);
    else
        buf_puts(&msg, tr_text(S("The page starts anew")));
    buf_puts(&msg,
             tr_text(S(", without what you may have typed there. Bookmarks, history and saved "
                       "passwords stay.")));
    if (plat_dialog(w, 1, head.p, buf_str(&msg), S(""), NULL, NULL))
        site_sign_out(w, str_c(site));
    buf_free(&head);
    buf_free(&msg);
    free(site);
}

/**
 * Tell whether a command of this file makes sense for a tab.
 * @param w (Win*)
 * @param t (const Tab*)
 * @param cmd (int)
 * @return (bool) for others, what access_fits says
 */
bool more_fits(Win* w, const Tab* t, int cmd) {
    switch (cmd) {
    case CMD_COPY_MARKDOWN:
    case CMD_COPY_CLEAN:
        return is_web_url(str_c(t->url));
    case CMD_PAGE_MARKDOWN:
    case CMD_SAVE_MARKDOWN:
    case CMD_TEXT_MARKDOWN:
    case CMD_HIGHLIGHT:
        return export_can(t);
    case CMD_TRANSLATE:
        return translate_can(t);
    case CMD_SHOW_ORIGINAL:
        return translate_shown(t);
    case CMD_KEPT_COPY: {
        const int i   = kept_find(str_c(t->url));
        const Keep* x = i < 0 ? NULL : keeps_find(keeps_all(), str_c(app.prof.marks.p[i].url));
        return x && x->copied;
    }
    case CMD_SIGN_OUT:
        return str_starts(str_c(t->url), S("http")) && site_of(str_c(t->url)).n;
    case CMD_TAB_RENAME:
        return !w->peek;
    case CMD_LIVE_FOLLOW:
    case CMD_LIVE_REFRESH:
        return live_can(t, cmd);
    case CMD_CLOSE_COPIES:
        return !app.prof.incognito && copies_any(w);
    case CMD_EXPORT_MARKS:
        return app.prof.marks.n > 0;
    case CMD_PIP:
        return player_can_pip(w);
    default:
        return access_fits(w, cmd);
    }
}

/**
 * Carry out a command of this file, or of access.c.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another one
 */
bool more_command(Win* w, int cmd) {
    Tab* t = win_tab(w);
    switch (cmd) {
    case CMD_SHORTCUTS:
        show_page(w, "about:shortcuts");
        return true;
    case CMD_TAB_RENAME:
        tab_rename(w, win_base(w));
        return true;
    case CMD_PASTE_GO:
    case CMD_PASTE_SEARCH:
        paste_go(w, cmd == CMD_PASTE_SEARCH);
        return true;
    case CMD_COPY_MARKDOWN:
    case CMD_COPY_CLEAN:
        copy_as(w, t, cmd);
        return true;
    case CMD_PAGE_MARKDOWN:
    case CMD_SAVE_MARKDOWN:
    case CMD_TEXT_MARKDOWN:
        export_run(w, cmd == CMD_PAGE_MARKDOWN   ? EXPORT_COPY_PAGE
                      : cmd == CMD_SAVE_MARKDOWN ? EXPORT_SAVE_PAGE
                                                 : EXPORT_COPY_TEXT);
        return true;
    case CMD_TRANSLATE:
        translate_start(w);
        return true;
    case CMD_SHOW_ORIGINAL:
        translate_original(w);
        return true;
    case CMD_HIGHLIGHT:
        keep_highlight(w, t);
        return true;
    case CMD_KEPT_COPY:
        keep_show_copy(w, str_c(app.prof.marks.p[kept_find(str_c(t->url))].url));
        return true;
    case CMD_SIGN_OUT:
        ask_sign_out(w, t);
        return true;
    case CMD_CLOSE_COPIES:
        win_close_copies(w);
        return true;
    default:
        return access_command(w, cmd);
    }
}
