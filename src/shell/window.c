#include "keep_ui.h"
#include "keydown.h"
#include "agents.h"
#include "pick.h"
#include "same.h"
#include "window_priv.h"
#include "dev.h"
#include "cosmetic.h"
#include "standins.h"
#include "autofill.h"
#include "live.h"
#include "phones.h"
#include "picture.h"
#include "export_ui.h"
#include "translate.h"
#include "marks.h"
#include "searches.h"
#include "passkey_ask.h"
#include "shelf.h"
#include "release.h"
#include "spell.h"
#include "power.h"
#include "remove.h"
#include "sync.h"
#include "trouble.h"
#include "vault.h"
#include "os.h"
#include "motion.h"
#include "palette.h"
#include "mirror.h"
#include <math.h>
#include <limits.h>
#include <stdio.h>

/**
 * Replace an owned C string by a copy of s, which may point into it.
 * @param d (char**)
 * @param s (Str)
 * @return (void)
 */
void set_z(char** d, Str s) {
    char* n = str_dupz(s);
    free(*d);
    *d = n;
}

/**
 * Have the session saved a second from now, and other windows with the same tabs follow at once.
 * @return (void)
 */
void session_touch(void) {
    app.fit_due      = true;
    app.same.touched = true;
    if (!app.session_due) {
        app.session_due = now_ms() + 1000;
        plat_wake();
    }
}

/**
 * Return the front window, or NULL when none is open.
 * @return (Win*)
 */
Win* app_front(void) { return app.front ? app.front : app.wins.n ? vec_last(&app.wins) : NULL; }

/**
 * Mark layers, a set of DIRTY() bits, for painting; w may be NULL.
 * @param w (Win*)
 * @param l (u32)
 * @return (void)
 */
void win_dirty(Win* w, u32 l) {
    if (w) {
        w->dirty |= l;
        plat_wake();
    }
}

/**
 * Tell whether a tab has the input of its window: the active tab, or the preview over it.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool is_active(const Tab* t) { return t->win && win_tab(t->win) == t; }

/**
 * Set the window title from the active tab; the page of an extension's button does not name it.
 * @param w (Win*)
 * @return (void)
 */
void win_update_title(Win* w) {
    Tab* t = w->peek && w->peek->popup[0] ? win_base(w) : win_tab(w);
    if (!t)
        return;
    Buf b = {0};
    if (app.prof.incognito)
        buf_puts(&b, tr_text(S("Private: ")));
    buf_puts(&b, tab_label(t));
    buf_putc(&b, 0);
    plat_window_title(w, b.p);
    buf_free(&b);
}

/**
 * Page host: say something about what is drawn over the page.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_say(void* ud, Str s) {
    const Tab* t = ud;
    if (t->win)
        access_say(t->win, STR_FMT, STR_ARG(s));
}

/**
 * Page host: take a new title and keep it in the history.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_title(void* ud, Str s) {
    Tab* t = ud;
    if (!t->win)
        return;
    set_z(&t->title, str_sub(s, 0, 1000));
    if (t->home && !t->failed && !strcmp(t->home, t->url))
        set_z(&t->home_title, str_c(t->title));
    if (!t->failed && !tab_quiet(t))
        profile_set_title(&app.prof, str_c(t->url), s);
    if (is_active(t))
        win_update_title(t->win);
    win_dirty(t->win, DIRTY(L_CHROME));
    session_touch();
}

/**
 * Return the URL of one of our own pages without the nonce and action, or the step.
 * @param url (Str)
 * @return (Str)
 */
static Str clean(Str url) {
    if (str_starts(url, S("about:welcome?")))
        return S("about:welcome");
    if (str_starts(url, S("about:extensions?")))
        return S("about:extensions");
    ptrdiff_t q = str_starts(url, S("about:")) ? str_find(url, S("?t=")) : -1;
    return q < 0 ? url : str_sub(url, 0, (size_t)q);
}

f64 pressed_at;

/**
 * Tell whether the user pressed what is being handled so long after something came into sight that
 * it can have been meant.
 * @param since (f64) by now_ms()
 * @param ms (f64)
 * @return (bool)
 */
bool pressed_after(f64 since, f64 ms) {
    const f64 now = now_ms();
    return (pressed_at > 0 ? MIN(pressed_at, now) : now) - since >= ms;
}

/**
 * Page host: take a new URL, count the visit and apply the zoom of the site.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_url(void* ud, Str s) {
    Tab* t = ud;
    if (!t->win)
        return;
    s = clean(s);
    set_z(&t->status, S(""));
    win_dirty(t->win, DIRTY(L_STATUS));
    block_document(t);
    t->came = now_ms();
    t->want_addr |= pages_is_new_tab(s) && str_starts(str_c(t->url), S("about:welcome"));
    bool same = str_eq(s, str_c(t->url)), host = str_eq(url_site_of(s), url_site_of(str_c(t->url)));
    free(t->pending);
    t->pending = NULL;
    Buf copy   = {0};
    buf_puts(&copy, s);
    set_z(&t->url, s);
    s          = buf_str(&copy);
    t->failed  = t->failing;
    t->failing = false;
    if (!t->failed)
        set_z(&t->danger, S(""));
    if (!str_starts(s, S("about:")))
        set_z(&t->opener, S(""));
    set_z(&t->asker, S(""));
    if ((!same || t->typed || t->fresh) && !t->failed && !tab_quiet(t))
        profile_visit(&app.prof, s, S(""), t->typed);
    t->typed = t->fresh = false;
    ground_over(t);
    if (!host) {
        if (t->icon) {
            surface_free(t->icon);
            t->icon = NULL;
        }
        t->icon_sought = false;
        Page* p        = tab_web_page(t);
        if (p) {
            f32 z = profile_zoom(&app.prof, url_host_of(s));
            if (fabsf(z - page_zoom(p)) > .001f)
                page_set_zoom(p, z);
        }
    }
    boost_look(t, t->failed ? S("") : s);
    if (!same) {
        keep_watch(t);
        reader_recheck(t);
        t->read_again = false;
    }
    if (!t->addr_dirty)
        addr_sync(t);
    if (is_active(t) && !same) {
        t->win->find_n = t->win->find_i = 0;
        if (!*t->title)
            win_update_title(t->win);
    }
    buf_free(&copy);
    win_dirty(t->win, DIRTY(L_CHROME) | DIRTY(L_FIND));
    session_touch();
}

/**
 * Page host: keep a copy of the icon, at most 64 pixels a side.
 * @param ud (void*)
 * @param s (const Surface*)
 * @return (void)
 */
static void h_favicon(void* ud, const Surface* s) {
    Tab* t = ud;
    if (!t->win)
        return;
    if (t->icon)
        surface_free(t->icon);
    t->icon = NULL;
    if (s && s->w > 0 && s->h > 0) {
        if (!tab_quiet(t))
            profile_set_icon(&app.prof, str_c(t->url), s);
        f32 k   = MIN(1.f, 64.f / (f32)MAX(s->w, s->h));
        t->icon = surface_new(MAX(1, (int)((f32)s->w * k)), MAX(1, (int)((f32)s->h * k)));
        if (t->icon) {
            Canvas* c = canvas_new(t->icon);
            canvas_draw_image(c, s, (Rect){0, 0, (f32)s->w, (f32)s->h},
                              (Rect){0, 0, (f32)t->icon->w, (f32)t->icon->h}, true);
            canvas_free(c);
        }
    }
    same_icon(t);
    win_dirty(t->win, DIRTY(L_CHROME));
}

/**
 * Let a document ask questions again when another one than this was silenced.
 * @param t (Tab*) with a page
 * @return (void)
 */
static void asks_anew(Tab* t) {
    const Document* d = page_document(tab_web_page(t));
    if (d == t->dialogs_of)
        return;
    t->dialogs_of    = d;
    t->ndialogs      = 0;
    t->muted_dialogs = false;
}

/**
 * Page host: follow the progress of loading, 0 to 1.
 * @param ud (void*)
 * @param on (bool)
 * @param progress (f32)
 * @return (void)
 */
static void h_loading(void* ud, bool on, f32 progress) {
    Tab* t = ud;
    if (!t->win)
        return;
    if (!on && t->pending) {
        free(t->pending);
        t->pending = NULL;
        if (!t->addr_dirty)
            addr_sync(t);
    }
    if (on && !t->loading) {
        t->t_load = now_ms();
        if (t->page && str_starts(str_c(t->url), S("about:")))
            page_scroll_pos(t->page, &(f32){0}, &t->left_y);
        t->keep_y = 0;
    }
    if (on && app.prof.set.block && str_starts(tab_url(t), S("http")))
        lists_expect();
    if (!on && t->keep_y > 0 && t->page && str_starts(str_c(t->url), S("about:")))
        PG(page_scroll_to(t->page, 0, t->keep_y, false));
    if (!on)
        t->keep_y = 0;
    if (on != t->loading) {
        reader_recheck(t);
        same_touch();
    }
    if (t->loading && !on && is_active(t))
        plat_ax_loaded(t->win);
    if (!on && t->page)
        asks_anew(t);
    if (!on && t->loading)
        keep_watch(t);
    t->loading  = on;
    t->progress = progress;
    win_dirty(t->win, DIRTY(L_CHROME));
}

/**
 * Page host: show the address of a hovered link.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_status(void* ud, Str s) {
    Tab* t = ud;
    if (clean(s).n < s.n)
        s = S("");
    if (!t->win || (t->status && str_eq(s, str_c(t->status))))
        return;
    set_z(&t->status, str_sub(s, 0, 2000));
    win_dirty(t->win, DIRTY(L_STATUS));
}

/**
 * Return the tab whose page a hit is on, or NULL; a page that is not shown yet is not hit.
 * @param w (Win*)
 * @param h (HitId)
 * @return (Tab*)
 */
Tab* tab_under(Win* w, HitId h) {
    Tab* t = h.kind == H_PAGE                ? win_tab(w)
             : h.kind == H_PAGE2 && !w->peek ? split_tab(win_base(w), h.i)
                                             : NULL;
    return t && !reader_veil(t, NULL) ? t : NULL;
}

/**
 * Page host: follow the cursor the page asks for.
 * @param ud (void*)
 * @param cur (int)
 * @return (void)
 */
static void h_cursor(void* ud, int cur) {
    Tab* t    = ud;
    t->cursor = cur;
    if (!t->win)
        return;
    bool over = is_active(t) ? t->win->hover.kind == H_PAGE || t->win->page_down
                             : tab_under(t->win, t->win->hover) == t;
    if (over)
        plat_cursor(t->win, cur);
}

/**
 * Page host: have the page painted if its tab is active.
 * @param ud (void*)
 * @return (void)
 */
static void h_invalidate(void* ud) {
    LayerId l = win_layer(ud);
    if (l != L__N)
        win_dirty(((Tab*)ud)->win, DIRTY(l));
}

/**
 * Page host: a video beneath the page has another picture.
 * @param ud (void*)
 * @return (void)
 */
static void h_video(void* ud) {
    if (win_layer(ud) != L__N)
        plat_wake();
}

/**
 * Note the page whose link opened a tab: if it came securely, so must a file that the link gives.
 * @param t (Tab*) the new one; or NULL
 * @param page (Page*) or NULL
 * @return (Tab*) t
 */
static Tab* asked_by(Tab* t, Page* page) {
    Str origin = page ? page_origin(page) : S("");
    if (t && str_starts(origin, S("https://")))
        set_z(&t->asker, origin);
    return t;
}

/**
 * Page host: open a tab next to this one and return its page, or NULL.
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param fg (bool)
 * @return (Page*)
 */
static Page* h_open(void* ud, Str url, Str target, bool fg) {
    Tab* t = ud;
    if (!t->win)
        return NULL;
    if (t->win->want_peek && fg && url.n && t == win_base(t->win)) {
        Tab* p = tab_make(t->win, url, S(""));
        tab_follow(p, t);
        peek_show(t->win, p);
        return p->page;
    }
    int at = t->win->active + 1;
    for (size_t i = 0; i < t->win->tabs.n; i++)
        if (t->win->tabs.p[i] == t)
            at = (int)i + 1;

    const bool front = tab_shown(t->win, t) && (win_tab(t->win) == t || !agent_on_tab(t));
    Tab* n           = win_open_from(t->win, t, url.n ? url : S("about:blank"),
                                     fg && (front || t == t->win->peek), at);
    asked_by(n, t->page);
    if (n && fg && !url.n)
        set_z(&n->opener, tab_url(t));
    return n ? n->page : NULL;
}

/**
 * Page host: close the tab.
 * @param ud (void*)
 * @return (void)
 */
static void h_close(void* ud) {
    Tab* t = ud;
    if (!t->win)
        return;
    if (t == t->win->peek) {
        peek_close(t->win);
        return;
    }
    for (size_t i = 0; i < t->win->tabs.n; i++)
        if (t->win->tabs.p[i] == t) {
            win_close_tab(t->win, (int)i);
            return;
        }
}

/**
 * Close a tab that was opened for an ad.
 * @param t (Tab*)
 * @return (void)
 */
void tab_unwanted(Tab* t) { h_close(t); }

/**
 * PageHost.script_ran: when nothing but an empty file stands in for a script, now come its
 * functions.
 * @param ud (void*) Tab
 * @param p (Page*)
 * @param url (Str)
 * @return (void)
 */
static void h_script_ran(void* ud, Page* p, Str url) {
    UNUSED(ud);
    standin_ran(p, url);
}

/**
 * Page host: log a console message.
 * @param ud (void*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
static void h_console(void* ud, int level, Str text, Str file, int line) {
    LOGI("console", STR_FMT " (" STR_FMT ":%d)", STR_ARG(text), STR_ARG(file), line);
    dev_log(ud, level, text, file, line);
}

/**
 * Ask what the browser itself wants to know before it goes on with a page.
 * @param t (Tab*)
 * @param kind (int) DIALOG_
 * @param msg (Str)
 * @param url (Str) what wants a password, or gets a form
 * @param out (Buf*)
 * @return (int)
 */
static int ask_user(Tab* t, int kind, Str msg, Str url, Buf* out) {
    if (kind == DIALOG_LEAVE)
        return plat_dialog(t->win, 3, "Leave this page?", S("Changes you made may not be saved."),
                           S(""), NULL, NULL);
    if (kind == DIALOG_RESEND)
        return plat_dialog(t->win, 1, "Send the form again?",
                           S("This page is the answer to a form. To show it, the form has to be "
                             "sent once more, which can repeat an order or a message."),
                           S(""), NULL, NULL);
    Buf head = {0}, more = {0};
    if (kind == DIALOG_BARE) {
        buf_printf(&more,
                   tr("This page is encrypted, but its form goes to " STR_FMT
                      " without encryption. Others on the way can read what you entered, passwords "
                      "included."),
                   STR_ARG(url_host_of(url)));
        const int send = plat_dialog(t->win, DIALOG_PLAIN, "Send this without encryption?",
                                     buf_str(&more), S(""), NULL, NULL);
        buf_free(&more);
        return send;
    }
    buf_printf(&head, tr("Log in to " STR_FMT), STR_ARG(url_host_of(url)));
    buf_putc(&head, 0);
    if (msg.n)
        buf_printf(&more, tr("The site says: " STR_FMT "\n"), STR_ARG(msg));
    if (!str_starts(url, S("https:")))
        buf_puts(&more, tr_text(S("The password will be sent without encryption.")));
    int ok = login_dialog(t->win, head.p, buf_str(&more), url, out);
    buf_free(&head);
    buf_free(&more);
    return ok;
}

/**
 * Tell whether the user can see a tab: alone, beside others in a view, or under a preview or the
 * page of an extension's button.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool in_sight(const Tab* t) {
    const Tab* base = win_base(t->win);
    return is_active(t) || (base && split_head(base) == split_head(t));
}

/**
 * Tell whether a page behind others wants to show a dialog that the user has not just caused: it
 * could take his keys away at any moment, and show itself in the place of the page he is reading.
 * @param t (Tab*)
 * @param kind (int)
 * @param host (Str)
 * @return (bool)
 */
static bool speaks_from_behind(Tab* t, int kind, Str host) {
    const f64 at = t->page ? page_last_activation(t->page) : 0;
    if (kind >= DIALOG_LEAVE || in_sight(t) || (at > 0 && now_ms() - at < 5000))
        return false;
    if (t->ndialogs++ || t->win->toast.until > now_ms())
        return true;
    char say[200];
    snprintf(say, sizeof say, tr(STR_FMT " wanted to show a message in another tab"),
             STR_ARG(host.n ? host_tail(host, 100) : S("A page")));
    win_toast(t->win, say, 0);
    return true;
}

/**
 * Page host: show a dialog and return its answer; a muted page gets the default.
 * @param ud (void*)
 * @param kind (int)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @return (int)
 */
static int h_dialog(void* ud, int kind, Str msg, Str deflt, Buf* out) {
    Tab* t = ud;
    int told;
    if (!t->win)
        return kind == DIALOG_LEAVE;
    if (kind <= DIALOG_LEAVE && dev_dialog(t, kind, msg, deflt, out, &told))
        return told;
    if (kind == DIALOG_LOGIN && dev_drives(t))
        return 0;
    asks_anew(t);
    if (t->muted_dialogs && kind <= DIALOG_LEAVE)
        return kind == DIALOG_LEAVE;
    if (tab_shut(t))
        return kind == DIALOG_LEAVE &&
               plat_dialog(t->win, 3, "Leave a page in a locked space?",
                           S("Changes you made may not be saved."), S(""), NULL, NULL);
    Str host = url_host_of(str_c(t->url));
    if (speaks_from_behind(t, kind, host))
        return 0;
    Buf h = {0};
    if (host.n) {
        buf_printf(&h, tr(STR_FMT " says"), STR_ARG(host));
    } else
        buf_puts(&h, tr_text(S("This page says")));
    buf_putc(&h, 0);
    if (!is_active(t))
        win_select(t->win, tabs_find(t->win, t));
    if (!t->win || t->win->closing) {
        buf_free(&h);
        return kind == DIALOG_LEAVE;
    }
    if (kind >= DIALOG_LEAVE) {
        buf_free(&h);
        return ask_user(t, kind, msg, deflt, out);
    }
    bool mute = false;
    int ok    = plat_dialog(t->win, kind, h.p, str_sub(msg, 0, 4000), str_sub(deflt, 0, 4000), out,
                            t->ndialogs++ ? &mute : NULL);
    if (mute)
        t->muted_dialogs = true;
    buf_free(&h);
    return ok;
}

typedef struct Paths {
    Str* p;
    size_t n, cap;
} Paths;

/**
 * Panel callback: append a copy of a path to a list.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void add_path(void* ud, Str s) {
    Paths* v = ud;
    vec_push(v, str_n(str_dupz(s), s.n));
}

/**
 * Free a list of paths.
 * @param v (Paths*)
 * @return (void)
 */
static void free_paths(Paths* v) {
    for (size_t i = 0; i < v->n; i++)
        free((char*)v->p[i].p);
    vec_free(v);
}

/**
 * Page host: let the user choose files for a file input.
 * @param ud (void*)
 * @param in (Element*)
 * @return (void)
 */
static void h_choose_file(void* ud, Element* in) {
    Tab* t = ud;
    if (!t->win || !t->page || dev_choose(t->page, in))
        return;
    Paths v = {0};
    static Atom dir;
    if (!dir)
        dir = ATOM("webkitdirectory");
    if (plat_open_panel(t->win, el_has(in, A_multiple), el_has(in, dir), el_get(in, A_accept),
                        add_path, &v) &&
        v.n)
        PG(page_set_files(t->page, in, v.p, (int)v.n));
    free_paths(&v);
}

/**
 * Page host: save the answer that a tab is getting, as it cannot be shown.
 * @param ud (void*)
 * @param r (NetRequest*)
 * @param got (Str)
 * @param url (Str)
 * @param origin (Str)
 * @param top (Str)
 * @param sent (const FormPost*) the form that it answers, or NULL
 * @return (bool)
 */
static bool h_answer(void* ud, NetRequest* r, Str got, Str url, Str origin, Str top,
                     const FormPost* sent) {
    Tab* t = ud;
    if (!origin.n && !t->typed && t->asker)
        origin = str_c(t->asker);
    if (str_starts(origin, S("https://")) && !str_starts(url, S("https://")))
        return false;
    if (dev_download_refused(t, url, S(""))) {
        net_cancel(r);
        return true;
    }
    if (!app_download_answer(t->jar, r, got, url, origin, top, sent))
        return false;
    vec_last(&app.prof.dls)->tab = t->id;
    dev_download(vec_last(&app.prof.dls));
    return true;
}

/**
 * Page host: download a URL to the Downloads folder.
 * @param ud (void*)
 * @param url (Str)
 * @param name (Str)
 * @param origin (Str)
 * @param top (Str)
 * @return (void)
 */
static void h_download(void* ud, Str url, Str name, Str origin, Str top) {
    Tab* t   = ud;
    size_t n = app.prof.dls.n;
    if (!origin.n && !t->typed && t->asker)
        origin = str_c(t->asker);
    if (dev_download_refused(t, url, name) ||
        (!app.dl_how && !permit_download(ud, url, name, origin, top)))
        return;
    app_download_from(t->jar, url, name, NULL, origin, top);
    if (app.prof.dls.n > n) {
        vec_last(&app.prof.dls)->tab = t->id;
        dev_download(vec_last(&app.prof.dls));
    }
}

/**
 * Page host: follow the security level of the connection.
 * @param ud (void*)
 * @param level (int)
 * @return (void)
 */
static void h_security(void* ud, int level) {
    Tab* t      = ud;
    t->security = level;
    same_touch();
    win_dirty(t->win, DIRTY(L_CHROME));
}

/**
 * Page host: read or write the plain text of the clipboard.
 * @param ud (void*)
 * @param write (bool)
 * @param text (Buf*)
 * @return (bool)
 */
static bool h_clipboard(void* ud, bool write, Buf* text) {
    Tab* t = ud;
    if (write && t->page && passwords_reveals(t->page)) {
        const bool ok = secret_copy(buf_str(text));
        char say[240];
        snprintf(say, sizeof say,
                 trn(SECRET_COPY_S, "Copied. The clipboard is cleared in %d second",
                     "Copied. The clipboard is cleared in %d seconds"),
                 SECRET_COPY_S);
        win_toast(t->win, ok ? say : "This could not be copied", 0);
        return ok;
    }
    if (app.context) {
        if (write)
            set_z(&app.clip, buf_str(text));
        else
            buf_puts(text, str_c(app.clip));
        return write || app.clip;
    }
    if (write) {
        plat_clip_write(buf_str(text));
        return true;
    }
    return plat_clip_read(text);
}

/**
 * Page host: store the device pixels per point of the window.
 * @param ud (void*)
 * @param dpr (f32*)
 * @return (void)
 */
static void h_scale(void* ud, f32* dpr) {
    Tab* t = ud;
    *dpr   = t->win ? t->win->dpr : 1;
}

/**
 * Page host: keep what was right-clicked; the menu opens once the page call has returned.
 * @param ud (void*)
 * @param ci (const ContextInfo*)
 * @return (void)
 */
static void h_context(void* ud, const ContextInfo* ci) {
    Tab* t = ud;
    if (!t->win || !is_active(t))
        return;
    Win* w = t->win;
    set_z(&w->ctx[0], ci->link);
    set_z(&w->ctx[1], ci->image);
    set_z(&w->ctx[2], ci->selection);
    set_z(&w->ctx[3], ci->misspelled);
    w->ctx_editable = ci->editable;
    w->ctx_video    = ci->video;
    w->ctx_table    = ci->table;
    const f32 k     = dev_scale(t);
    w->ctx_x        = mirror_in(w->g.page, ci->x * k + w->g.page.x);
    w->ctx_y        = ci->y * k + w->g.page.y;
    w->ctx_on       = true;
}

/**
 * PageHost.block: refuse ads and trackers, and count what was refused.
 * @param ud (void*) Tab
 * @param url (Str)
 * @param dest (Str)
 * @return (bool)
 */
static bool h_block(void* ud, Str url, Str dest) {
    Tab* t           = ud;
    const bool popup = str_eq(dest, S("popup"));

    const bool alone = str_eq(dest, S("beacon")) || str_eq(dest, S("preconnect"));
    if (popup && (!t->win || !block_on(tab_url(t)) || lists_ask(tab_url(t), url, dest) <= 0))
        return false;
    if (!popup && (!t->win || !block_on(tab_url(t)) || !block_wants(tab_url(t), url, dest) ||
                   (!alone && str_starts(url, S("http")) &&
                    standin_known(lists_standin(tab_url(t), url, dest)))))
        return false;
    block_note(t, url);
    if (popup)
        trouble_blocked(t, url);
    if (is_active(t))
        win_dirty(t->win, DIRTY(L_CHROME));
    return true;
}

/**
 * PageHost.user_sheets: close the gaps that refused ads leave, then what the user wants himself.
 * @param ud (void*) Tab
 * @param url (Str)
 * @param main (bool) for the document at url
 * @param out (Sheet**)
 * @param max (int)
 * @return (int)
 */
static int h_user_sheets(void* ud, Str url, bool main, Sheet** out, int max) {
    const Tab* t = ud;
    int n        = 0;
    if (t->failing || !str_starts(url, S("http")))
        return 0;
    Sheet* site = block_on(url) && max > 0 ? lists_site_sheet(url) : NULL;
    if (site)
        out[n++] = site;
    return n + boost_sheets(url, main, out + n, max - n);
}

/**
 * PageHost.common_sheet: what the filter lists hide on every site.
 * @param ud (void*) Tab
 * @param url (Str)
 * @return (Sheet*) or NULL
 */
static Sheet* h_common_sheet(void* ud, Str url) {
    const Tab* t = ud;
    return !t->failing && str_starts(url, S("http")) && block_on(url) ? lists_common_sheet(url)
                                                                      : NULL;
}

#define SRC_MAX (24u << 20)

/**
 * Source fetch: keep the content type, which tells the encoding.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void src_headers(void* ud, const NetResponse* r) {
    Tab* t = ud;
    set_z(&t->src_type, headers_get(&r->headers, S("content-type")));
}

/**
 * Source fetch: collect the source, up to SRC_MAX bytes.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void src_data(void* ud, Str s) {
    Tab* t = ud;
    if (t->src.n < SRC_MAX)
        buf_puts(&t->src, str_sub(s, 0, SRC_MAX - t->src.n));
}

/**
 * Source fetch: have the view-source page reloaded, now that its text is there.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void src_done(void* ud, const char* err) {
    Tab* t     = ud;
    t->src_req = NULL;
    if (err && str_starts(str_c(err), S("danger: ")))
        danger_words(str_c(err + 8), &t->src);
    else if (err && !t->src.n)
        buf_puts(&t->src, str_c(err));
    t->src_ready = t->src_reload = true;
    plat_wake();
}

/**
 * Tell whether a load builds one of our pages anew because a button in it was pressed.
 * @param t (const Tab*)
 * @param url (Str) of the new document
 * @return (bool)
 */
static bool same_page(const Tab* t, Str url) {
    return str_find(url, S("?t=")) > 0 && !str_starts(url, S("about:welcome")) &&
           str_eq(clean(url), str_c(t->url));
}

/**
 * PageHost.follow: links of a warning do what the user decided.
 * @param ud (void*) Tab
 * @param url (Str)
 * @return (bool)
 */
static bool h_follow(void* ud, Str url) {
    return danger_follow(ud, url) || trouble_follow(ud, url);
}

/**
 * Page host: build an error, about: or view-source page; false when url is none of these.
 * @param ud (void*)
 * @param pg (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (bool)
 */
static bool h_build(void* ud, Page* pg, Document* d, Str url, Str err) {
    Tab* t = ud;
    if (err.n) {
        bool danger = str_starts(err, S("danger: "));
        Str why     = danger ? str_sub(err, 8, err.n) : S("");
        if (page_parent(pg)) {
            danger_notice(pg, d, url);
            return true;
        }
        t->failing = true;
        set_z(&t->danger, why);
        proxy_failed(t, err);
        if (danger)
            danger_page(pg, d, url, why);
        else
            pages_error(pg, d, url, err);
        return true;
    }
    if (!str_starts(url, S("view-source:"))) {
        t->keep_y = same_page(t, url) ? t->left_y : 0;
        if (pages_build(&app.prof, pg, d, url))
            return true;
        if (!str_starts(url, S("about:")) || str_starts(url, S("about:blank")) ||
            str_starts(url, S("about:srcdoc")) || !t->win)
            return false;
        pages_message(pg, d, S("No such page"), S("The browser has no page with this name."));
        return true;
    }
    Str target = str_sub(url, 12, url.n);
    if (!t->win || !(str_starts(target, S("http")) || str_starts(target, S("file:")) ||
                     str_starts(target, S("data:"))))
        return false;
    if (t->src_ready && t->src_url && str_eq(str_c(t->src_url), target)) {
        Buf u8s = {0};
        EncDecoder* dec =
            enc_decoder_new(enc_sniff_html(buf_str(&t->src), str_c(t->src_type)), false, false);
        if (dec) {
            enc_decode(dec, buf_str(&t->src), true, &u8s);
            enc_decoder_free(dec);
        }
        pages_source(pg, d, target, dec ? buf_str(&u8s) : buf_str(&t->src));
        buf_free(&u8s);
        buf_free(&t->src);
        t->src_ready = false;
        return true;
    }
    if (t->src_req) {
        net_cancel(t->src_req);
        t->src_req = NULL;
    }
    set_z(&t->src_url, target);
    set_z(&t->src_type, S(""));
    buf_free(&t->src);
    t->src_ready    = false;
    NetFetch f      = {.method = S("GET"),
                       .url    = str_c(t->src_url),
                       .mode   = MODE_NAVIGATE,
                       .cred   = CRED_INCLUDE,
                       .cache  = CACHE_FORCE,
                       .dest   = S("document")};
    NetCallbacks cb = {.ud = t, .headers = src_headers, .data = src_data, .done = src_done};
    Net* net        = browser_net(tab_browser(t));
    NetRequest* r   = net ? net_fetch(net, &f, &cb) : NULL;
    if (!t->src_ready)
        t->src_req = r;
    pages_message(pg, d, S("Source"),
                  net ? S("Loading the source\xE2\x80\xA6") : S("The source could not be loaded."));
    return true;
}

/**
 * Set the address field to the URL of the tab, dropping what was typed.
 * @param t (Tab*)
 * @return (void)
 */
void addr_sync(Tab* t) {
    Str u    = tab_url(t);
    bool foc = t->win && is_active(t) && t->win->focus == FOCUS_ADDR && t->win->bar == BAR_EDIT;
    field_set(&t->addr, pages_is_new_tab(u) ? S("") : u, foc);
    t->addr_dirty = false;
}

/**
 * Compute the size of the page of a tab: that of its place, or of all the area when it has none.
 * @param t (const Tab*) in a window
 * @param pw (int*)
 * @param ph (int*)
 * @param dpr (f32*)
 * @return (void)
 */
static void page_size(const Tab* t, int* pw, int* ph, f32* dpr) {
    LayerId l = win_layer(t);
    Rect r    = l == L__N ? t->win->g.area : chrome_layer_rect(t->win, l);
    *pw       = MAX(1, (int)roundf(r.w));
    *ph       = MAX(1, (int)roundf(r.h));
    *dpr      = t->win->dpr;
    dev_size(t, pw, ph, dpr);
}

/**
 * Show a tab as loading, before its page says so.
 * @param t (Tab*)
 * @return (void)
 */
static void show_loading(Tab* t) {
    t->loading  = true;
    t->t_load   = now_ms();
    t->progress = 0;
    t->security = 0;
    reader_recheck(t);
    win_dirty(t->win, DIRTY(L_CHROME));
}

/**
 * Send the page of a tab to a URL and show it as loading at once.
 * @param t (Tab*)
 * @param url (Str)
 * @return (void)
 */
static void go(Tab* t, Str url) {
    t->read_again = false;
    show_loading(t);
    print_close(t);
    if (t->win)
        reader_close(t);
    Buf ask = {0};
    if (ext_package_url(url, &ask))
        url = buf_str(&ask);
    if (t->win)
        PG(page_navigate(t->page, url));
    buf_free(&ask);
}

/**
 * Return the callbacks of the page of a tab.
 * @param t (Tab*)
 * @return (PageHost)
 */
PageHost tab_host(Tab* t) {
    return (PageHost){.ud              = t,
                      .title           = h_title,
                      .url             = h_url,
                      .favicon         = h_favicon,
                      .loading         = h_loading,
                      .status          = h_status,
                      .tip             = pagetip_host,
                      .cursor          = h_cursor,
                      .invalidate      = h_invalidate,
                      .video           = h_video,
                      .open            = h_open,
                      .close           = h_close,
                      .console         = h_console,
                      .dialog          = h_dialog,
                      .choose_file     = h_choose_file,
                      .download_from   = h_download,
                      .download_answer = h_answer,
                      .security        = h_security,
                      .clipboard       = h_clipboard,
                      .scale           = h_scale,
                      .build_page      = h_build,
                      .context_menu    = h_context,
                      .block           = h_block,
                      .script_ran      = h_script_ran,
                      .user_sheets     = h_user_sheets,
                      .common_sheet    = h_common_sheet,
                      .follow          = h_follow,
                      .discreet        = address_discreet,
                      .storage_access  = tab_ask_storage_access,
                      .print           = print_asked,
                      .login_sent      = login_sent,
                      .fill_sent       = fill_sent,
                      .say             = h_say,
                      .outside         = h_outside,
                      .pointer_lock    = pointer_host,
                      .pads            = pads_host,
                      .rumble          = pads_rumble,
                      .spell           = spell_ask,
                      .article         = article_told,
                      .of_renderer     = far_host_told,
                      .media           = player_changed,
                      .pip             = player_pip,
                      .protected_media = player_protected,
                      .authn           = passkey_asked,
                      .authn_cancel    = passkey_called_off,
                      .authn_signal    = passkey_told};
}

/**
 * Create the page of a tab when it is first shown and load its URL, or what it slept with.
 * @param t (Tab*)
 * @return (void)
 */
void tab_ensure(Tab* t) {
    if (t->page || !t->win || t->away)
        return;
    live_opened(t);
    PageHost h = tab_host(t);
    permit_host(&h);
    int pw, ph;
    f32 dpr;
    chrome_layout(t->win);
    page_size(t, &pw, &ph, &dpr);
    PG(t->page = page_new(tab_browser(t), &h, pw, ph, dpr));
    t->pw   = pw;
    t->ph   = ph;
    t->pdpr = dpr;
    if (!t->page)
        return;
    t->shown = true;
    PG(page_set_dark(t->page, t->win->dark);
       page_set_zoom(t->page, profile_zoom(&app.prof, url_host_of(str_c(t->url)))));
    boost_look(t, str_c(t->url));
    if (t->memo) {
        PageState* s = t->memo;
        t->memo      = NULL;
        show_loading(t);
        PG(page_wake(t->page, s));
        return;
    }
    char* u = str_dupz(str_c(t->url));
    go(t, str_c(u));
    free(u);
}

/**
 * Free a tab with its page; never while a page is on the stack.
 * @param t (Tab*)
 * @return (void)
 */
static void tab_free(Tab* t) {
    if (t->src_req)
        net_cancel(t->src_req);
    print_close(t);
    reader_drop(t);
    login_drop(t);
    fill_drop(t);
    player_gone(t);
    if (t->page)
        PG(page_free(t->page));
    passkey_drop(t);
    page_state_free(t->memo);
    permits_drop(t);
    if (t->icon)
        surface_free(t->icon);
    if (t->thumb)
        surface_free(t->thumb);
    surface_free(t->still);
    free(t->home);
    free(t->home_title);
    free(t->url);
    free(t->name);
    free(t->title);
    free(t->status);
    free(t->tip);
    free(t->pending);
    block_free(t);
    trouble_drop(t);
    free(t->src_url);
    free(t->src_type);
    free(t->danger);
    free(t->opener);
    free(t->asker);
    buf_free(&t->src);
    field_free(&t->addr);
    free(t);
}

/**
 * Give a tab without an icon the one the profile has for its site.
 * @param t (Tab*)
 * @return (void)
 */
void tab_find_icon(Tab* t) {
    if (t->icon || t->icon_sought)
        return;
    t->icon_sought    = true;
    const Surface* ic = profile_icon(&app.prof, str_c(t->url));
    t->icon           = ic ? surface_new(ic->w, ic->h) : NULL;
    for (int y = 0; t->icon && y < ic->h; y++)
        memcpy(t->icon->px + y * t->icon->stride, ic->px + y * ic->stride, (size_t)ic->w * 4);
}

/**
 * Tell which sign-ins an address opens with where others are used: pages of extensions are only
 * there with the first.
 * @param url (Str)
 * @param jar (int)
 * @return (int)
 */
static int jar_for(Str url, int jar) { return str_starts(url, S("chrome-extension:")) ? 0 : jar; }

/**
 * Make a tab without a page that is in no window's list yet.
 * @param w (Win*)
 * @param url (Str)
 * @param title (Str)
 * @return (Tab*)
 */
Tab* tab_make(Win* w, Str url, Str title) {
    static int ids;
    Tab* t      = xcalloc(1, sizeof *t);
    t->id       = ++ids;
    t->win      = w;
    t->space    = w->space;
    t->jar      = jar_for(url, space_jar(w->space));
    t->jar_own  = t->jar != space_jar(w->space);
    t->seen     = wall_ms();
    t->fresh    = true;
    t->url      = str_dupz(url);
    t->title    = str_dupz(title.n ? title : pages_is_new_tab(url) ? tr_text(S("New Tab")) : S(""));
    t->status   = str_dupz(S(""));
    t->src_type = str_dupz(S(""));
    return t;
}

/**
 * Put a tab into the list of its window, after the pinned ones; the active tab stays the same.
 * @param w (Win*)
 * @param t (Tab*)
 * @param at (int) -1 = end
 * @return (void)
 */
void tab_insert(Win* w, Tab* t, int at) {
    int pins = 0;
    while (pins < (int)w->tabs.n && w->tabs.p[pins]->pinned)
        pins++;
    if (at < 0 || (size_t)at > w->tabs.n)
        at = (int)w->tabs.n;
    at = t->pinned ? MIN(at, pins) : MAX(at, pins);
    while (at > 0 && at < (int)w->tabs.n && w->tabs.p[at]->split &&
           w->tabs.p[at]->split == w->tabs.p[at - 1]->split)
        at++;
    bool first = !w->tabs.n;
    vec_insert(&w->tabs, (size_t)at, t);
    if (!first && at <= w->active)
        w->active++;
    chrome_layout(w);
    t->vx = t->tx;
    t->vy = t->ty;
    t->sx = t->sy = t->sw = 0;
    t->vw                 = first || app.reduce_motion || win_side(w) ? t->tw : 8;
    t->veil               = !first && win_side(w);
    addr_sync(t);
}

/**
 * Give a tab without a page the space and the sign-ins of the tab it comes from.
 * @param t (Tab*)
 * @param from (const Tab*) of the same App
 * @return (void)
 */
void tab_follow(Tab* t, const Tab* from) {
    if (from->space >= 0)
        t->space = from->space;
    t->jar     = jar_for(str_c(t->url), from->jar);
    t->jar_own = t->jar != space_jar(t->space);
}

/**
 * Open a URL in a new tab with the history of a closed one.
 * @param w (Win*)
 * @param from (const Tab*) whose space and sign-ins it gets; NULL: those on show
 * @param url (Str)
 * @param past (const SessTab*) or NULL
 * @param fg (bool)
 * @param at (int) index, -1 for the end
 * @return (Tab*) NULL if it closed itself at once
 */
Tab* tab_open_at(Win* w, const Tab* from, Str url, const SessTab* past, bool fg, int at) {
    bool nt = !url.n;
    if (nt)
        url = S("about:newtab");
    int other = !from && w->cover ? locks_elsewhere(w->space) : -1;
    if (other >= 0) {
        locks_uncover(w);
        w->space = other;
        plat_backdrop(w);
        fg = true;
    }
    const Tab here = {.space = w->space, .jar = space_jar(w->space)};
    if (w->quick && w->tabs.n) {
        w  = quick_aside(w, fg);
        at = -1;
    }
    Tab* t = tab_make(w, url, S(""));
    tab_follow(t, &here);
    if (from)
        tab_follow(t, from);
    if (from)
        t->from = from->id;
    tab_insert(w, t, at);
    dev_tab_new(t);
    w->drag.on = false;
    if (past)
        sleep_restore(t, past);
    tab_ensure(t);
    if (!t->win)
        return NULL;
    if (w->tabs.n == 1)
        favs_fit();
    if (fg || w->tabs.p[w->active] == t) {
        for (size_t i = 0; i < w->tabs.n; i++)
            if (w->tabs.p[i] == t)
                win_select(w, (int)i);
        win_focus(w, nt && !w->cover ? FOCUS_ADDR : FOCUS_PAGE);
    } else
        t->behind = true;
    win_dirty(w, DIRTY_UI);
    session_touch();
    return t;
}

/**
 * Open a URL in a new tab at an index, -1 for the end; NULL if it closed itself at once.
 * @param w (Win*)
 * @param url (Str)
 * @param fg (bool)
 * @param at (int)
 * @return (Tab*)
 */
Tab* win_open(Win* w, Str url, bool fg, int at) { return tab_open_at(w, NULL, url, NULL, fg, at); }

/**
 * Open a URL as win_open does, with the sign-ins of the tab it comes from.
 * @param w (Win*)
 * @param from (const Tab*) or NULL: with those of the space on show
 * @param url (Str)
 * @param fg (bool)
 * @param at (int)
 * @return (Tab*)
 */
Tab* win_open_from(Win* w, const Tab* from, Str url, bool fg, int at) {
    return tab_open_at(w, from, url, NULL, fg, at);
}

/**
 * Give the page of a tab the size of its place, if it has another one.
 * @param t (Tab*)
 * @return (void)
 */
void tab_fit(Tab* t) {
    if (!t->page || !t->win)
        return;
    int pw, ph;
    f32 dpr;
    chrome_layout(t->win);
    page_size(t, &pw, &ph, &dpr);
    if ((pw < 2 && ph < 2) || (pw == t->pw && ph == t->ph && dpr == t->pdpr))
        return;
    t->pw     = pw;
    t->ph     = ph;
    t->pdpr   = dpr;
    t->fit_at = now_ms();
    t->fit_ms = -1;
    PG(page_resize(t->page, pw, ph, dpr));
}

static void tip_off(Win* w);

/**
 * Close the suggestions, the downloads panel and the tooltip.
 * @param w (Win*)
 * @return (void)
 */
void win_close_popups(Win* w) {
    if (w->omni.n || w->omni.typed)
        omni_clear(&w->omni);
    w->dl_open = false;
    tip_off(w);
}

/**
 * Take the input from a tab, as another one gets it.
 * @param w (Win*)
 * @param old (Tab*)
 * @return (void)
 */
static void leave_tab(Win* w, Tab* old) {
    win_close_popups(w);
    if (w->searching) {
        bar_search_drop(w);
        addr_sync(old);
    }
    if (w->find_open && old->page) {
        if (!app.in_page)
            PG(page_find_clear(old->page));
        w->find_open = false;
        if (w->focus == FOCUS_FIND)
            w->focus = FOCUS_PAGE;
    }
    if (old->page && !app.in_page)
        PG(page_mouse_leave(old->page); page_focus(old->page, false));
}

/**
 * Mark a tab as used last, just after the others of its view.
 * @param old (Tab*) that had the input until now
 * @return (f64) the time
 */
static f64 mark_seen(Tab* old) {
    old->seen = wall_ms();
    for (int k = 0; k < split_count(old); k++)
        if (split_tab(old, k) != old)
            split_tab(old, k)->seen = old->seen - 1;
    return old->seen;
}

/**
 * Return the space that a tab is shown in: its own, or for a favorite one with its sign-ins.
 * @param w (const Win*)
 * @param t (const Tab*)
 * @return (int)
 */
static int space_for(const Win* w, const Tab* t) {
    if (!t->fav)
        return t->space;
    if (t->jar_own || t->jar == space_jar(w->space))
        return w->space;
    for (int i = 0; i < space_count(); i++)
        if (space_jar(i) == t->jar)
            return i;
    return w->space;
}

/**
 * Load the pages of a view that are not, and give them their size.
 * @param t (Tab*)
 * @return (void)
 */
static void ready_view(Tab* t) {
    tab_ensure(t);
    for (int k = 0; k < split_count(t); k++) {
        tab_ensure(split_tab(t, k));
        tab_fit(split_tab(t, k));
    }
}

/**
 * Show tab i, giving its page the focus or not as when it was left.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void win_select(Win* w, int i) {
    if (i < 0 || (size_t)i >= w->tabs.n)
        return;
    Tab* t = w->tabs.p[i];
    phone_drawer(w, false);
    peek_close(w);
    i = tabs_find(w, t);
    if (i < 0 || w->closing || !same_take_view(w, &t))
        return;
    i            = tabs_find(w, t);
    Tab* old     = win_tab(w);
    bool lock    = w->cover || space_shut(space_for(w, t));
    bool changed = i != w->active || lock;
    bool within  = !lock && old->split && old->split == t->split;
    if (changed && !within)
        thumb_shown(w);
    if (changed) {
        leave_tab(w, old);
        i = tabs_find(w, t);
        if (i < 0 || w->closing)
            return;
    }
    old->focus_page = w->focus != FOCUS_ADDR;
    f64 now         = mark_seen(old);
    locks_uncover(w);
    w->active = i;
    split_lead(t);
    same_shown(w, i);
    t->seen        = now;
    t->behind      = false;
    w->show_active = true;
    int space      = space_for(w, t);
    if (w->space != space) {
        swipe_drop(w);
        w->space = space;
        plat_backdrop(w);
    }
    locks_cover(w);
    t = win_tab(w);
    ready_view(t);
    if (!t->win)
        return;
    w->page_down = false;
    w->buttons   = 0;
    if (changed) {
        w->bar   = BAR_EDIT;
        w->focus = t->focus_page || t->addr_dirty == false ? FOCUS_PAGE : FOCUS_ADDR;
        if (pages_is_new_tab(str_c(t->url)))
            w->focus = FOCUS_ADDR;
    }
    if (t->page)
        PG(page_focus(t->page, w->key && w->focus == FOCUS_PAGE));
    plat_ime_reset(w);
    win_update_title(w);
    win_dirty(w, within && !(w->dirty & DIRTY_PAGES) ? DIRTY_UI : DIRTY_UI | DIRTY_PAGES);
    session_touch();
    plat_ax_changed(w);
}

/**
 * Take a tab out of use; it is freed later, when no page is on the stack.
 * @param t (Tab*)
 * @return (void)
 */
void tab_bury(Tab* t) {
    if (t->src_req) {
        net_cancel(t->src_req);
        t->src_req = NULL;
    }
    split_leave(t);
    same_closed(t);
    if (t->win && t->win->drag.tab == t)
        t->win->drag.on = false;
    if (t->win && t->win->drag.from == t)
        t->win->drag.from = NULL;
    t->win = NULL;
    vec_push(&app.dead, t);
    plat_wake();
}

/**
 * Tell whether a tab has a page that can be opened again after it was closed.
 * @param t (const Tab*)
 * @return (bool)
 */
bool tab_may_return(const Tab* t) {
    return !app.prof.incognito && *t->url && !pages_is_new_tab(str_c(t->url));
}

/**
 * Find a tab by its number.
 * @param id (int) Tab.id
 * @return (Tab*) in a window of the App at work, or NULL
 */
Tab* tab_with_id(int id) {
    for (size_t i = 0; id && i < app.wins.n; i++)
        for (size_t k = 0; k < app.wins.p[i]->tabs.n; k++)
            if (app.wins.p[i]->tabs.p[k]->id == id)
                return app.wins.p[i]->tabs.p[k];
    return NULL;
}

/**
 * Tell whether a tab was pinned before it came into a view that is not.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool borrowed(const Tab* t) { return t->home && !t->pinned; }

/**
 * Return how many pages can be opened again if a tab is closed now with all of its view.
 * @param t (const Tab*)
 * @return (int)
 */
int view_returns(const Tab* t) {
    int n = 0;
    for (int i = 0; i < split_count(t); i++) {
        const Tab* m = split_tab(t, i);
        n += tab_may_return(m) && !borrowed(m);
    }
    return n;
}

/**
 * Return the tab to show once the active one is gone: a neighbor in its view, or one in the space
 * that has a page or needs none to be gone first; one in a closed folder only if there is no other.
 * @param w (Win*)
 * @param view (bool) all tabs of its view go
 * @return (int) -1 when the space has no other tab to show
 */
int next_active(Win* w, bool view) {
    Tab* a    = w->tabs.p[w->active];
    Tab* near = a->split && !view ? split_tab(a, split_pane(a) ? split_pane(a) - 1 : 1) : NULL;
    if (near && !near->leaving && near->away != AWAY_SHOWN)
        return tabs_find(w, near);
    int n = (int)w->tabs.n, best = -1;
    for (int i = 0; i < n; i++) {
        Tab* t = w->tabs.p[i];
        if (t == a || t->leaving || !tab_shown(w, t) || tab_off(t) || t->away == AWAY_SHOWN)
            continue;
        bool out = tab_folded(t);
        if (best >= 0 && out != tab_folded(w->tabs.p[best]))
            best = out ? best : i;
        else if (best < 0 || i <= w->active + 1)
            best = i;
    }
    return best;
}

/**
 * Show another tab of the space than the active one, a new one when there is none or when all
 * others close themselves as soon as they get the focus.
 * @param w (Win*)
 * @param view (bool) none of its view either
 * @return (void)
 */
void win_step_off(Win* w, bool view) {
    const Tab* was = win_behind(w);
    int to         = next_active(w, view);
    if (to >= 0)
        win_select(w, to);
    const Tab* now = win_behind(w);
    if (!w->closing && (now == was || (view && now->split && now->split == was->split)))
        win_open(w, S(""), true, -1);
}

/**
 * Close a tab at once and for good; the window goes with its last one.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void win_drop_tab(Win* w, int i) {
    if (i < 0 || (size_t)i >= w->tabs.n)
        return;
    Tab* t = w->tabs.p[i];
    if (t->leaving)
        return;
    if (w->tabs.n > 1)
        ghost_leave(w, i);
    w->drag.on = false;
    w->press = w->hover = (HitId){0, 0};
    panes_aim_off(w);
    dev_tab_gone(t);
    if (w->tabs.n == 1) {
        t->leaving = true;
        plat_window_close(w);
        return;
    }
    if (i == w->active && w->cover) {
        w->active = locks_next(w, i);
        i         = tabs_find(w, t);
    }
    if (i == w->active) {
        bool chose = pick_live(w);
        t->leaving = true;
        win_step_off(w, false);
        t->leaving = false;
        if (chose && !w->closing)
            win_focus(w, FOCUS_CHROME);
        i = tabs_find(w, t);
        if (i < 0 || i == w->active)
            return;
    }
    if (!t->split)
        folder_leave(t);
    split_leave(t);
    vec_remove(&w->tabs, (size_t)i);
    if (w->active > i)
        w->active--;
    w->tidy_t = 0;
    tab_bury(t);
    if (t->fav)
        favs_fit();
    split_refit(w);
}

/**
 * Close a tab at once, and remember it; the window goes with its last one.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void win_close_tab(Win* w, int i) {
    if (i >= 0 && (size_t)i < w->tabs.n && !w->tabs.p[i]->leaving && !w->quick)
        remember_closed(w->tabs.p[i]);
    win_drop_tab(w, i);
}

/**
 * Ask the page of a tab, if it has unsaved work, whether it may be closed.
 * @param t (Tab*)
 * @return (bool)
 */
bool tab_may_leave(Tab* t) {
    bool ok = true;
    t       = same_home(t);
    if (t->page && !app.in_page)
        PG(ok = page_may_leave(tab_web_page(t)));
    return ok;
}

/**
 * Ask the pages of the view of a tab whether they may be closed.
 * @param t (Tab*)
 * @return (bool)
 */
static bool view_may_leave(Tab* t) {
    Win* w = t->win;
    for (int i = 0; i < split_count(t); i++)
        if (!tab_may_leave(split_tab(t, i)) || t->win != w)
            return false;
    return true;
}

/**
 * Close a tab for good, or have it fall asleep among the pinned ones, where it came from.
 * @param t (Tab*)
 * @param keep (bool) it is borrowed, or was before others of its view were closed
 * @return (void)
 */
static void shut_tab(Tab* t, bool keep) {
    Win* w = t->win;
    if (!keep) {
        win_close_tab(w, tabs_find(w, t));
        return;
    }
    if (t == win_base(w))
        win_step_off(w, false);
    split_end(t);
    tab_unload(t);
}

/**
 * Tell whether nothing is left in a window when a tab is closed with all of its view.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool ends_window(const Tab* t) {
    bool all = (int)t->win->tabs.n == split_count(t);
    for (int i = 0; i < split_count(t); i++)
        all = all && !borrowed(split_tab(t, i));
    return all;
}

/**
 * Close tab i for the user with all of its view, asking the pages first; false when it stays.
 * @param w (Win*)
 * @param i (int)
 * @return (bool)
 */
bool user_close(Win* w, int i) {
    if (i < 0 || (size_t)i >= w->tabs.n)
        return false;
    Tab *t = w->tabs.p[i], *in[PANE_MAX];
    if (!same_take_view(w, &t) || !view_may_leave(t) || (ends_window(t) && !private_may_end(w)) ||
        t->win != w)
        return false;
    int n = split_count(t), back = view_returns(t);
    bool keep[PANE_MAX];
    for (int k = 0; k < n; k++) {
        in[k]   = split_tab(t, k);
        keep[k] = borrowed(in[k]);
    }
    if (n > 1 && win_base(w)->split == t->split && next_active(w, true) >= 0)
        win_step_off(w, true);
    for (int k = n; k-- > 0;)
        if (in[k]->win == w)
            shut_tab(in[k], keep[k]);
    char m[160];
    snprintf(m, sizeof m, trn((u64)n, "Closed %d page", "Closed %d pages"), n);
    if (n > 1 && !w->closing)
        win_toast(w, m, back);
    return true;
}

/**
 * Close one page of a view, asking it first.
 * @param t (Tab*)
 * @return (void)
 */
void pane_close(Tab* t) {
    Win* w = t->win;
    t      = same_take(w, t);
    if (!t || !tab_may_leave(t) || t->win != w)
        return;
    bool kept = t->pinned && tab_may_return(t);
    shut_tab(t, borrowed(t));
    if (kept)
        win_toast(w, "Closed a page of a pinned view", 1);
}

/**
 * Do what closing means for the tab with the input: a preview goes, pinned tabs fall asleep.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
static void close_or_sleep(Win* w, int i) {
    if (w->peek && i == w->active) {
        if (tab_may_leave(w->peek))
            peek_close(w);
        return;
    }
    if ((size_t)i >= w->tabs.n || !w->tabs.p[i]->pinned) {
        user_close(w, i);
        return;
    }
    Tab* t = w->tabs.p[i];
    if (!same_take_view(w, &t) || live_dismiss(w, t) || !view_may_leave(t))
        return;
    if (t == win_base(w))
        win_step_off(w, true);
    for (int k = 0; k < split_count(t); k++)
        tab_unload(split_tab(t, k));
}

/**
 * Ask all pages of a window whether it may close; false when the user stays.
 * @param w (Win*)
 * @return (bool)
 */
bool win_may_close(Win* w) {
    for (size_t i = 0; i < w->tabs.n; i++)
        if (!tab_may_leave(w->tabs.p[i]))
            return false;
    return true;
}

/**
 * Ask whatever has to be asked before a window alone is closed, but not the pages when another
 * window takes them over; false when the user stays.
 * @param w (Win*)
 * @return (bool)
 */
bool win_may_end(Win* w) {
    return !print_give_way(w, CMD_CLOSE_WINDOW) && (same_shared(w) || win_may_close(w)) &&
           private_may_end(w);
}

/**
 * Ask all pages of all windows; false when the user stays.
 * @return (bool)
 */
bool app_may_quit(void) {
    if (print_give_way(NULL, CMD_QUIT))
        return false;
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        for (size_t i = 0; i < app.wins.n; i++)
            if (!win_may_close(app.wins.p[i]))
                return false;
    }
    return true;
}

/**
 * Send the active tab to a URL the user has chosen.
 * @param w (Win*)
 * @param url (Str)
 * @return (void)
 */
void win_navigate(Win* w, Str url) {
    Tab* t = win_tab(w);
    if (!t || !url.n || app.in_page)
        return;
    if (w->cover) {
        win_open(w, url, true, -1);
        return;
    }
    char* u = str_dupz(url);
    if (t->away)
        win_select(w, w->active);
    t = win_tab(w);
    win_close_popups(w);
    t->typed      = true;
    t->addr_dirty = false;
    free(t->pending);
    t->pending = str_dupz(str_c(u));
    win_focus(w, FOCUS_PAGE);
    addr_sync(t);
    if (t->page)
        go(t, str_c(u));
    else {
        set_z(&t->url, str_c(u));
        tab_ensure(t);
    }
    free(u);
    win_dirty(w, DIRTY_UI);
}

/**
 * Open a window without a tab, for one page if it is to be quick.
 * @param frame (const Rect*) NULL for the default place
 * @param quick (bool)
 * @return (Win*)
 */
Win* win_make(const Rect* frame, bool quick) {
    const Win* last = quick ? win_main() : NULL;
    Win* w          = xcalloc(1, sizeof *w);
    w->owner        = app_now;
    w->quick        = quick;
    w->space        = last ? last->space : 0;
    if (space_shut(w->space))
        w->space = MAX(0, locks_elsewhere(w->space));
    w->used        = now_ms();
    w->w           = quick ? app.prof.set.quick_w : 1200;
    w->h           = quick ? app.prof.set.quick_h : 800;
    w->dpr         = 2;
    w->dark        = app.dark;
    w->key         = true;
    w->find.blink0 = now_ms();
    w->mx = w->my = -1;
    vec_push(&app.wins, w);
    app.front = w;
    app_lead();
    plat_window_open(w, frame);
    w->opened_w = w->w;
    w->opened_h = w->h;
    if (!quick)
        pins_give(w);
    return w;
}

/**
 * Open a window at frame, NULL for the default place, with a new-tab page if asked.
 * @param frame (const Rect*)
 * @param with_tab (bool)
 * @return (Win*)
 */
Win* win_new(const Rect* frame, bool with_tab) {
    Win* w = win_make(frame, false);
    if (with_tab)
        win_open(w, S(""), true, -1);
    return w;
}

/**
 * Take a window out of use once the platform has closed it; it is freed later.
 * @param w (Win*)
 * @return (void)
 */
void win_free(Win* w) {
    if (w->closing)
        return;
    w->closing = true;
    w->plat    = NULL;
    for (size_t i = 0; i < app.wins.n; i++)
        if (app.wins.p[i] == w) {
            vec_remove(&app.wins, i);
            break;
        }
    if (app.front == w)
        app.front = win_main() ? win_main() : app.wins.n ? vec_last(&app.wins) : NULL;
    if (w->quick) {
        quick_size(w);
    }
    picture_gone(w);
    kept_close(w);
    marks_gone(w);
    bool alone = w->same_in;
    if (!same_leave(w)) {
        for (size_t i = 0; i < w->tabs.n && !app.quitting && !alone; i++)
            if (w->quick || !(w->tabs.p[i]->pinned || w->tabs.p[i]->home || w->tabs.p[i]->leaving))
                remember_closed(w->tabs.p[i]);
        pins_keep(w, alone);
    }
    if (w->peek)
        tab_bury(w->peek);
    w->peek = NULL;
    locks_uncover(w);
    pick_clear(w);
    pick_forget(w);
    pick_homeless(w);
    for (size_t i = 0; i < w->tabs.n; i++)
        tab_bury(w->tabs.p[i]);
    w->tabs.n = 0;
    w->active = 0;
    vec_push(&app.dead_wins, w);
    if (!app.quitting)
        session_touch();
}

/**
 * Free the closed tabs and windows, unless a page is on the stack.
 * @return (void)
 */
static void bury_all(void) {
    if (app.in_page)
        return;
    if (app.dead.n)
        app.trim_due = now_ms() + 700;
    for (size_t i = 0; i < app.dead.n; i++)
        tab_free(app.dead.p[i]);
    app.dead.n = 0;
    for (size_t i = 0; i < app.dead_wins.n; i++) {
        Win* w = app.dead_wins.p[i];
        vec_free(&w->tabs);
        swipe_drop(w);
        vec_free(&w->g.marks);
        field_free(&w->find);
        field_free(&w->cmd);
        folders_free(w);
        free(w->toast.text);
        free(w->toast.url);
        free(w->toast.asker);
        free(w->boost.site);
        free(w->boost.label);
        omni_clear(&w->omni);
        palette_drop(w);
        free(w->palette);
        site_look_end(w);
        login_end(w);
        for (int k = 0; k < 4; k++)
            free(w->ctx[k]);
        free(w);
    }
    app.dead_wins.n = 0;
}

/**
 * Take a new size in points and scale of the window.
 * @param w (Win*)
 * @param pw (f32)
 * @param ph (f32)
 * @param dpr (f32)
 * @return (void)
 */
void win_resize(Win* w, f32 pw, f32 ph, f32 dpr) {
    Tab* t = win_tab(w);
    if (t && t->ty >= w->g.list.y && t->ty < w->g.list.y + w->g.list.h)
        w->show_active = true;
    swipe_drop(w);
    w->w   = MAX(1, pw);
    w->h   = MAX(1, ph);
    w->dpr = dpr > 0 ? dpr : 1;
    chrome_layout(w);
    chrome_settle(w);
    if (t && !app.in_page)
        tab_fit(t);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    session_touch();
}

/**
 * Follow whether the window has the keyboard.
 * @param w (Win*)
 * @param key (bool)
 * @return (void)
 */
void win_set_key(Win* w, bool key) {
    if (w->key == key)
        return;
    w->key = key;
    if (key) {
        app.front = w;
        app_lead();
        w->used = now_ms();
    } else {
        w->tip_on = false;
        switch_end(w, false);
        pointer_back(w);
    }
    Tab* t = win_tab(w);
    if (t && t->page && !app.in_page)
        PG(page_focus(t->page, key && w->focus == FOCUS_PAGE));
    win_dirty(w, DIRTY_UI);
}

/**
 * Switch all windows and pages to the dark or the light scheme.
 * @param dark (bool)
 * @return (void)
 */
void app_set_dark(bool dark) {
    app.dark = dark;
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w  = app.wins.p[i];
        w->dark = dark;
        for (size_t k = 0; k < w->tabs.n; k++)
            if (w->tabs.p[k]->page)
                page_set_dark(w->tabs.p[k]->page, dark);
        if (w->peek && w->peek->page)
            page_set_dark(w->peek->page, dark);
        if (w->cover && w->cover->page)
            page_set_dark(w->cover->page, dark);
        win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    }
}

/**
 * Hide the tooltip until the mouse is over something else.
 * @param w (Win*)
 * @return (void)
 */
static void tip_off(Win* w) {
    if (w->tip_on)
        win_dirty(w, DIRTY(L_TIP));
    w->tip_on  = false;
    w->hover_t = INFINITY;
}

/**
 * Show a tab in order to do something with it.
 * @param w (Win*)
 * @param t (Tab*)
 * @return (Tab*) that has its place now, another one if the page came from another window; NULL: it
 * has closed itself, and what is on show now is not meant
 */
Tab* win_select_tab(Win* w, Tab* t) {
    win_select(w, tabs_find(w, t));
    t = same_here(w, t);
    return !w->closing && t->win == w && w->tabs.p[w->active] == t ? t : NULL;
}

/**
 * Give the keyboard to the page, the address field or the find bar.
 * @param w (Win*)
 * @param f (Focus)
 * @return (void)
 */
void win_focus(Win* w, Focus f) {
    tip_off(w);
    Tab* t = win_tab(w);
    if (!t)
        return;
    if (f != FOCUS_ADDR && w->focus == FOCUS_ADDR && w->omni.open)
        omni_clear(&w->omni);
    if (f != FOCUS_ADDR && palette_on(w))
        palette_drop(w);
    if (f != FOCUS_ADDR)
        bar_search_drop(w);
    if (f != FOCUS_ADDR)
        w->bar = BAR_EDIT;
    else
        phone_drawer(w, false);
    if (w->focus != f) {
        plat_ime_reset(w);
        const bool noted = w->focus == FOCUS_KEPT && f != FOCUS_CHROME;
        w->focus         = f;
        if (noted)
            kept_close(w);
        if (t->page && !app.in_page)
            PG(page_focus(t->page, w->key && f == FOCUS_PAGE));
    }
    TextField* fd = win_field(w);
    if (fd)
        fd->blink0 = now_ms();
    if (f != FOCUS_ADDR && !t->addr_dirty)
        addr_sync(t);
    win_dirty(w, DIRTY_UI);
    plat_ax_changed(w);
}

/**
 * Return the text of the address field: that of the active tab, or of the command bar.
 * @param w (Win*) with tabs
 * @return (TextField*)
 */
TextField* addr_field(Win* w) { return w->bar == BAR_EDIT ? &win_tab(w)->addr : &w->cmd; }

/**
 * Return the focused field of the chrome, or NULL when the page has the focus.
 * @param w (Win*)
 * @return (TextField*)
 */
TextField* win_field(Win* w) {
    Tab* t = win_tab(w);
    return !t                                    ? NULL
           : w->focus == FOCUS_ADDR              ? addr_field(w)
           : w->focus == FOCUS_FIND              ? &w->find
           : inspect_field(w)                    ? inspect_field(w)
           : kept_field(w)                       ? kept_field(w)
           : folder_renaming(w) || tab_naming(w) ? &w->folders.name
                                                 : NULL;
}

/**
 * Update the suggestions for what was typed; complete also appends the best completion.
 * @param w (Win*)
 * @param complete (bool)
 * @return (void)
 */
void addr_edited(Win* w, bool complete) {
    if (palette_on(w)) {
        palette_edited(w);
        return;
    }
    Tab* t       = win_tab(w);
    TextField* f = addr_field(w);
    Buf comp     = {0};
    t->addr_dirty |= w->bar == BAR_EDIT;
    w->dl_open = false;
    if (w->searching) {
        bar_search_edited(w);
        return;
    }
    complete = complete && f->caret == f->text.n && f->anchor == f->caret && f->mark_a == f->mark_b;
    complete = complete && w->bar != BAR_FOLDER;
    omni_update(&w->omni, &app.prof, buf_str(&f->text), complete, &comp);
    if (comp.n) {
        u32 at = f->caret;
        buf_puts(&f->text, buf_str(&comp));
        f->caret  = at;
        f->anchor = (u32)f->text.n;
    }
    buf_free(&comp);
    bar_offer(w, str_c(w->omni.typed ? w->omni.typed : ""));
    win_dirty(w, DIRTY_UI);
}

/**
 * Select a suggestion and put its text into the field; row 0 gives back what was typed.
 * @param w (Win*)
 * @param sel (int)
 * @return (void)
 */
static void addr_pick(Win* w, int sel) {
    Omnibox* o = &w->omni;
    if (!o->n)
        return;
    o->sel       = (sel + o->n) % o->n;
    Suggest* s   = &o->s[o->sel];
    TextField* f = addr_field(w);
    f64 b        = f->blink0;
    Str typed    = str_c(o->typed ? o->typed : "");
    field_set(f,
              (o->sel == 0 && o->typed) || s->kind == SUG_CMD || s->kind == SUG_FOLDER ? typed
              : s->kind == SUG_SEARCH || s->kind == SUG_SITE ? str_c(s->title)
                                                             : str_c(s->url),
              false);
    f->blink0 = b;
    win_dirty(w, DIRTY_UI);
    access_say_row(w);
}

/**
 * Do what the selected suggestion says, or load what was typed.
 * @param w (Win*)
 * @param new_tab (bool)
 * @return (void)
 */
static void addr_enter(Win* w, bool new_tab) {
    bar_run(w, w->omni.open && w->omni.n ? w->omni.sel : -1, new_tab);
}

/**
 * Keep the number of matches right while a search goes on by itself, in a PDF file.
 * @param w (Win*)
 * @return (void)
 */
static void find_follow(Win* w) {
    Tab* t = w->find_open && w->find.text.n ? win_tab(w) : NULL;
    int i, n = -1;
    bool busy;
    if (t && t->page && !t->reader)
        n = page_find_count(t->page, &i, &busy);
    if (n < 0 || (n == w->find_n && i == w->find_i && busy == w->find_busy))
        return;
    w->find_n    = n;
    w->find_i    = i;
    w->find_busy = busy;
    win_dirty(w, DIRTY(L_FIND));
}

/**
 * Find the text of the find bar in the page and go to the next or previous match.
 * @param w (Win*)
 * @param fwd (bool)
 * @return (void)
 */
static void find_run(Win* w, bool fwd) {
    Tab* t = win_tab(w);
    if (!t->page || app.in_page)
        return;
    w->find_i    = 0;
    w->find_busy = false;
    if (w->find.text.n)
        PG(w->find_n = page_find(t->page, buf_str(&w->find.text), fwd, false, &w->find_i));
    else {
        w->find_n = 0;
        PG(page_find_clear(t->page));
    }
    find_follow(w);
    win_dirty(w, DIRTY(L_FIND) | DIRTY(L_PAGE));
}

/**
 * Close the find bar and clear its marks.
 * @param w (Win*)
 * @return (void)
 */
void find_close(Win* w) {
    Tab* t = win_tab(w);
    if (!w->find_open)
        return;
    bool here    = w->focus == FOCUS_FIND || access_layer(w) == L_FIND;
    w->find_open = false;
    if (t->page && !app.in_page)
        PG(page_find_clear(t->page));
    if (here)
        win_focus(w, FOCUS_PAGE);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}

/**
 * Leave what is being dragged where it was.
 * @param w (Win*)
 * @return (bool) false when nothing is
 */
bool win_drag_cancel(Win* w) {
    bool tab = w->drag.on && w->drag.moved;
    if (!tab && !w->panes.lift)
        return false;
    bool one = tab && !w->pick.held;
    if (tab)
        pick_back(w);
    if (one)
        win_select(w, tabs_find(w, w->drag.tab));
    w->drag.on      = false;
    w->folders.into = NULL;
    w->press        = (HitId){0, 0};
    panes_aim_off(w);
    plat_cursor(w, CUR_DEFAULT);
    win_dirty(w, DIRTY_UI);
    return true;
}

/**
 * Offer a key event to what lies over the page, and to the shortcuts of extensions.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) true when it was taken
 */
static bool card_key(Win* w, const KeyInfo* k, bool dn) {
    return dev_overlay_key(w, k, dn) || inspect_key(w, k, dn) || picture_key(w, k, dn) ||
           login_key(w, k, dn) || boost_key(w, k, dn) ||
           (dn && !w->key_ours && (w->key_ext = ext_key(w, k)));
}

/**
 * Tell whether keys go to the page of the tab in front.
 * @param w (Win*)
 * @return (bool)
 */
static bool page_types(Win* w) {
    Tab* t = win_tab(w);
    return t && t->page && w->focus == FOCUS_PAGE && !app.in_page && !reader_veil(t, NULL);
}

/**
 * Tell whether the page kept the key that has just gone down for itself.
 * @param w (Win*) with a page that has the keyboard, or not
 * @return (bool)
 */
bool win_key_taken(Win* w) { return page_types(w) && page_key_taken(win_tab(w)->page); }

/**
 * Close the panel of downloads or a preview, or leave the reader, for Escape in the page.
 * @param w (Win*)
 * @param t (Tab*) or NULL
 * @return (bool) false when there is none of them
 */
static bool page_escape(Win* w, Tab* t) {
    if (!rect_empty(w->g.dlp)) {
        win_close_popups(w);
        win_dirty(w, DIRTY_UI);
        return true;
    }
    if (!t || (!t->reader && !w->peek))
        return false;
    if (!t->reader)
        close_or_sleep(w, w->active);
    else if (!app.in_page)
        reader_close(t);
    return true;
}

/**
 * Give a key event to the page if it has the focus.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) true when the key has done its work and means nothing more
 */
bool win_key(Win* w, const KeyInfo* k, bool dn) {
    locks_touch(w);
    Tab* t       = win_tab(w);
    w->site.held = dn && k->repeat;
    if (dn && str_eq(k->key, S("Escape")) && (pointer_back(w) || stage_leave(w)))
        return true;
    bool done;
    if (passkey_key(w, k, dn, &done))
        return done;
    if (card_key(w, k, dn) || (dn && str_eq(k->key, S("Escape")) && win_drag_cancel(w)))
        return true;
    if (dn && w->focus == FOCUS_PAGE && str_eq(k->key, S("Escape")) && page_escape(w, t))
        return true;
    if (page_types(w)) {
        tip_off(w);
        PG(page_key(t->page, k, dn));
        if (!dn && str_eq(k->key, S("Tab")))
            login_look(w, false);
        else if (!dn && w->login && w->login->fills)
            fill_look(w, true);
    }
    return false;
}

/**
 * Offer a key to the extension or page, and tell whether the browser command still runs.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param cmd (int) 0 when the browser has none for the key
 * @param runs (bool*) the command is to run
 * @return (bool) true when the key has done its work and means nothing more
 */
bool win_shortcut(Win* w, const KeyInfo* k, int cmd, bool* runs) {
    const bool ours = cmd && keys_reserved(cmd);
    w->key_ours     = ours;
    w->key_ext      = false;
    const bool took = win_key(w, k, true);
    *runs           = false;
    if (!win_alive(w))
        return took;
    w->key_ours = false;
    *runs       = cmd && (ours || (!w->key_ext && (took || !win_key_taken(w))));
    return took;
}

/**
 * Insert typed text into the focused field or the page.
 * @param w (Win*)
 * @param s (Str)
 * @return (void)
 */
void win_insert_text(Win* w, Str s) {
    tip_off(w);
    Tab* t       = win_tab(w);
    TextField* f = win_field(w);
    if (!t)
        return;
    if (f) {
        field_insert(f, s);
        if (w->focus == FOCUS_ADDR)
            addr_edited(w, true);
        else if (w->focus == FOCUS_FOLDER)
            folder_edited(w);
        else if (w->focus == FOCUS_INSPECT)
            inspect_typed(w);
        else if (w->focus == FOCUS_KEPT)
            win_dirty(w, DIRTY(L_POPUP));
        else
            find_run(w, true);
    } else if (w->focus == FOCUS_INSPECT)
        return;
    else if (w->focus == FOCUS_CHROME)
        access_type(w, s);
    else if (w->focus == FOCUS_SITE)
        site_key(w, s);
    else if (t->page && !app.in_page && !passkey_type(w, s) && !picture_edit(w, S("")) &&
             !boost_edit(w, S("")) && !reader_veil(t, NULL) && !code_typed(t, s))
        PG(page_insert_text(t->page, s, false));
}

/**
 * Set the marked text of an input method; a and b are bytes of s.
 * @param w (Win*)
 * @param s (Str)
 * @param a (u32)
 * @param b (u32)
 * @return (void)
 */
void win_mark_text(Win* w, Str s, u32 a, u32 b) {
    Tab* t       = win_tab(w);
    TextField* f = win_field(w);
    if (!t)
        return;
    if (f) {
        field_mark(f, s, a, b);
        if (w->focus == FOCUS_ADDR)
            addr_edited(w, false);
        else if (w->focus == FOCUS_FOLDER)
            folder_edited(w);
        else if (w->focus == FOCUS_INSPECT)
            inspect_typed(w);
        else
            win_dirty(w, w->focus == FOCUS_KEPT ? DIRTY(L_POPUP) : DIRTY(L_FIND));
    } else if (w->focus == FOCUS_PAGE && t->page && !app.in_page && !passkey_shown(w) &&
               !picture_edit(w, S("")) && !boost_edit(w, S("")))
        PG(page_insert_text(t->page, s, true));
}

/**
 * Act on a change of the text in the focused field: new suggestions, a new search, another name.
 * @param w (Win*)
 * @return (void)
 */
static void field_edited(Win* w) {
    if (w->focus == FOCUS_ADDR)
        addr_edited(w, false);
    else if (w->focus == FOCUS_FOLDER)
        folder_edited(w);
    else if (w->focus == FOCUS_INSPECT)
        inspect_typed(w);
    else if (w->focus == FOCUS_KEPT)
        win_dirty(w, DIRTY(L_POPUP));
    else
        find_run(w, true);
}

/**
 * Copy, cut or paste in the focused field; false when the command does none of these.
 * @param w (Win*)
 * @param f (TextField*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool field_clipboard(Win* w, TextField* f, Str cmd) {
    bool addr = w->focus == FOCUS_ADDR, cut = str_eq(cmd, S("cut"));
    if (cut || str_eq(cmd, S("copy"))) {
        Str s = field_selection(f);
        if (!s.n)
            return true;
        if (addr)
            address_copy(s);
        else
            plat_clip_write(s);
        if (cut) {
            field_insert(f, S(""));
            field_edited(w);
        }
        return true;
    }
    if (!str_eq(cmd, S("paste")) && !str_eq(cmd, S("pasteAsPlainText")))
        return false;
    Buf b = {0};
    if (plat_clip_read(&b)) {
        field_insert(f, addr ? str_trim(buf_str(&b)) : buf_str(&b));
        if (addr)
            f->last_op = 0;
    }
    field_edited(w);
    if (addr)
        link_offer(w, buf_str(&b));
    buf_free(&b);
    return true;
}

/**
 * Tell whether an AppKit command is the one of the Escape key.
 * @param cmd (Str)
 * @return (bool)
 */
static bool is_cancel(Str cmd) {
    return str_eq(cmd, S("cancelOperation")) || str_eq(cmd, S("cancel"));
}

/**
 * Tell whether an AppKit command is that of Return with a modifier key.
 * @param cmd (Str)
 * @return (bool)
 */
static bool is_other_newline(Str cmd) {
    return str_eq(cmd, S("insertNewlineIgnoringFieldEditor")) || str_eq(cmd, S("insertLineBreak"));
}

/**
 * Take back one thing in the address field: suggestions, then edits, then the focus.
 * @param w (Win*)
 * @param t (Tab*)
 * @return (void)
 */
static void addr_cancel(Win* w, Tab* t) {
    if (quick_escape(w))
        return;
    if (!rect_empty(w->g.card) && (w->bar != BAR_EDIT || !t->addr_dirty))
        win_focus(w, FOCUS_PAGE);
    else if (w->omni.open) {
        char* typed = w->omni.typed ? str_dupz(str_c(w->omni.typed)) : NULL;
        omni_clear(&w->omni);
        if (typed)
            field_set(&t->addr, str_c(typed), false);
        free(typed);
        win_dirty(w, DIRTY_UI);
    } else if (t->addr_dirty) {
        t->addr_dirty = false;
        addr_sync(t);
        win_dirty(w, DIRTY_UI);
    } else
        win_focus(w, FOCUS_PAGE);
}

/**
 * Run a command that means something special in the address field; false for all others.
 * @param w (Win*)
 * @param t (Tab*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool addr_special(Win* w, Tab* t, Str cmd) {
    if (palette_on(w))
        return palette_edit(w, cmd);
    if (bar_search_key(w, cmd))
        return true;
    bool down = str_eq(cmd, S("moveDown"));
    if (str_eq(cmd, S("insertNewline")))
        addr_enter(w, false);
    else if (is_other_newline(cmd))
        addr_enter(w, true);
    else if (w->omni.open && (down || str_eq(cmd, S("moveUp"))))
        addr_pick(w, w->omni.sel + (down ? 1 : -1));
    else if (down && w->bar == BAR_EDIT && !t->addr_dirty && pages_is_new_tab(str_c(t->url))) {
        win_focus(w, FOCUS_PAGE);
        start_edit(w, cmd);
    } else if (str_eq(cmd, S("insertTab")) || str_eq(cmd, S("insertBacktab"))) {
        if (str_eq(cmd, S("insertTab")) && bar_complete_search(w))
            return true;
        if (app.all_keys && w->bar == BAR_EDIT)
            access_step(w, (HitId){win_side(w) ? H_PILL : H_ADDR, 0},
                        str_eq(cmd, S("insertTab")) ? 1 : -1);
        else
            win_focus(w, FOCUS_PAGE);
    } else if (is_cancel(cmd))
        addr_cancel(w, t);
    else
        return false;
    return true;
}

/**
 * Run a command that means something special in the find bar; false for all others.
 * @param w (Win*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool find_special(Win* w, Str cmd) {
    if (str_eq(cmd, S("insertNewline")) || str_eq(cmd, S("moveDown")))
        find_run(w, true);
    else if (is_other_newline(cmd) || str_eq(cmd, S("insertBacktab")) || str_eq(cmd, S("moveUp")))
        find_run(w, false);
    else if (is_cancel(cmd))
        find_close(w);
    else if (str_eq(cmd, S("insertTab"))) {
        if (app.all_keys)
            access_step(w, (HitId){H_FIND_FIELD, 0}, 1);
        else
            win_focus(w, FOCUS_PAGE);
    } else
        return false;
    return true;
}

/**
 * Go on from the end of a page to the controls of the window, if Tab reaches those.
 * @param w (Win*) whose page has the keyboard
 * @param cmd (Str)
 * @return (bool) false when the page gets the command
 */
static bool tab_out(Win* w, Str cmd) {
    bool on = str_eq(cmd, S("insertTab")), out = false;
    Tab* t = win_tab(w);
    if (!app.all_keys || !(on || str_eq(cmd, S("insertBacktab"))))
        return false;
    PG(out = page_tab_out(t->page, on));
    if (out && t->win == w && win_tab(w) == t)
        access_step(w, (HitId){H_PAGE, 0}, on ? 1 : -1);
    return out;
}

/**
 * Stop the page that loads, for Escape in it.
 * @param w (Win*)
 * @param cmd (Str) an editing command
 * @return (bool)
 */
static bool stop_for(Win* w, Str cmd) {
    if (!str_eq(cmd, S("cancelOperation")) || w->focus != FOCUS_PAGE || !win_tab(w) ||
        (!win_tab(w)->loading && !dev_waits()))
        return false;
    win_command(w, CMD_STOP);
    return true;
}

/**
 * Run an editing command in a part of the window that has more than a field.
 * @param w (Win*)
 * @param c (Str)
 * @return (bool)
 */
static bool panel_edit(Win* w, Str c) {
    if (w->focus == FOCUS_CHROME)
        access_edit(w, c);
    else if (w->focus == FOCUS_SITE)
        site_key(w, c);
    else
        return w->focus == FOCUS_INSPECT && inspect_edit(w, c);
    return true;
}

/**
 * Run an editing command in the page, or in what lies over it.
 * @param w (Win*)
 * @param t (Tab*)
 * @param cmd (const char*)
 * @return (bool)
 */
static bool edit_page(Win* w, Tab* t, const char* cmd) {
    const bool stopped = stop_for(w, str_c(cmd));
    Str c              = str_c(cmd);
    if (t->away && !app.in_page && str_eq(c, S("insertNewline"))) {
        win_select(w, w->active);
        return true;
    }
    if (!t->page || app.in_page)
        return false;
    if (passkey_edit(w, c) || picture_edit(w, c) || boost_edit(w, c) || start_edit(w, c) ||
        tab_out(w, c))
        return true;
    bool veil = reader_veil(t, NULL), used = !str_eq(c, S("cancelOperation"));
    if (!veil && str_eq(c, S("paste")) && code_paste(w, t))
        return true;
    if (!veil)
        PG(used = page_edit_command(t->page, cmd));
    if (!used && !quick_escape(w) && !stopped)
        fullpage_escape(w);
    return true;
}

/**
 * Run an editing command, by its AppKit name, in the focused field or page; false if unknown.
 * @param w (Win*)
 * @param cmd (const char*)
 * @return (bool)
 */
bool win_edit(Win* w, const char* cmd) {
    Tab* t       = win_tab(w);
    TextField* f = win_field(w);
    Str c        = str_c(cmd);
    if (!t)
        return false;
    if (panel_edit(w, c))
        return true;
    if (pick_text_key(w, t, f, c))
        return true;
    if (!f)
        return edit_page(w, t, cmd);
    if (field_clipboard(w, f, c))
        return true;
    if (w->focus == FOCUS_ADDR      ? addr_special(w, t, c)
        : w->focus == FOCUS_FOLDER  ? folder_command(w, c)
        : w->focus == FOCUS_INSPECT ? false
        : w->focus == FOCUS_KEPT    ? kept_command(w, c)
                                    : find_special(w, c))
        return true;
    if (!field_command(f, cmd))
        return false;
    if (str_starts(c, S("delete")) || str_eq(c, S("undo")) || str_eq(c, S("redo")) ||
        str_eq(c, S("transpose")))
        field_edited(w);
    else
        win_dirty(w, DIRTY_UI);
    return true;
}

/**
 * Return the place of the text in the focused field.
 * @param w (Win*)
 * @return (Rect)
 */
static Rect field_box(Win* w) {
    return w->focus == FOCUS_ADDR      ? w->g.addr_text
           : w->focus == FOCUS_INSPECT ? inspect_field_box(w)
           : w->focus == FOCUS_KEPT    ? kept_field_box(w)
           : w->focus == FOCUS_FOLDER  ? chrome_rect(w, (HitId){H_FOLDER_NAME, 0})
                                       : w->g.find_text;
}

/**
 * Return how far the text of a field starts from its left edge: at the other end, from right to
 * left.
 * @param w (Win*)
 * @param f (const TextField*)
 * @param box (Rect)
 * @return (f32)
 */
static f32 field_lead(Win* w, const TextField* f, Rect box) {
    if (w->focus == FOCUS_INSPECT)
        return 0;
    return mirror_lead(box, ui_text_w(buf_str(&f->text), chrome_field_style(w)));
}

/**
 * Return the caret in window points, for the windows of input methods.
 * @param w (Win*)
 * @return (Rect)
 */
Rect win_caret_rect(Win* w) {
    Geom* g      = &w->g;
    TextField* f = win_field(w);
    Tab* t       = win_tab(w);
    if (f) {
        Rect b   = field_box(w);
        f32 lead = field_lead(w, f, b);
        if (w->focus == FOCUS_INSPECT)
            b.x = mirror_x(w, inspect_x(w, b.x));
        else
            b = mirror_rect(w, b);
        return (Rect){b.x + lead +
                          ui_text_x(buf_str(&f->text), chrome_field_style(w),
                                    f->mark_a != f->mark_b ? f->mark_a : f->caret) -
                          f->scroll,
                      b.y + 5, 1, b.h - 10};
    }
    const Rect page = mirror_rect(w, g->page);
    Rect r          = {page.x + 20, page.y + 20, 1, 18};
    if (!t || !t->page || app.in_page || !page_layout(t->page))
        return r;
    Rect q;
    if (!page_caret_rect(t->page, &q))
        return r;
    return (Rect){page.x + q.x, page.y + q.y, MAX(1, q.w), q.h};
}

/**
 * Tell whether a point is in a rect.
 * @param r (Rect)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static bool in_rect(Rect r, f32 x, f32 y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/**
 * Return a mouse event for the page, in points of its viewport.
 * @param w (Win*)
 * @param at (Rect) where the page is
 * @param x (f32)
 * @param y (f32)
 * @param button (int)
 * @param clicks (int)
 * @param m (Mods)
 * @param sx (f32)
 * @param sy (f32)
 * @return (MouseInfo)
 */
static MouseInfo mouse_info(Win* w, Rect at, f32 x, f32 y, int button, int clicks, Mods m, f32 sx,
                            f32 sy) {
    const Tab* t  = tab_under(w, w->hover);
    const f32 k   = t ? dev_scale(t) : 1;
    const f32 was = mirror_x(w, w->mx);
    x             = mirror_x(w, x);
    return (MouseInfo){.x        = (x - at.x) / k,
                       .y        = (y - at.y) / k,
                       .screen_x = sx,
                       .screen_y = sy,
                       .dx       = x - was,
                       .dy       = y - w->my,
                       .button   = button,
                       .buttons  = w->buttons,
                       .detail   = clicks,
                       .ctrl     = m.ctrl,
                       .shift    = m.shift,
                       .alt      = m.alt,
                       .meta     = m.meta};
}

/**
 * Tell whether a hit is on a text field of the chrome.
 * @param h (HitId)
 * @return (bool)
 */
static bool over_field(HitId h) {
    return h.kind == H_ADDR || h.kind == H_FIND_FIELD || h.kind == H_FOLDER_NAME ||
           (h.kind == H_KEPT && h.i == KC_NOTE) || (h.kind == H_INSPECT && inspect_typing(h.i));
}

/**
 * Tell the page of a tab that the pointer has left it.
 * @param t (Tab*) or NULL
 * @return (void)
 */
static void leave_page(Tab* t) {
    if (t && t->page && !app.in_page)
        PG(page_mouse_leave(t->page));
}

/**
 * Tell whether the pointer on the page is for a tool of ours that lies over it.
 * @param w (const Win*)
 * @return (bool)
 */
static bool covers(const Win* w) {
    return boost_covers(w) || picture_covers(w) || dev_overlay_covers(w);
}

/**
 * Remember what the pointer is on, tell pages it left, and set the cursor.
 * @param w (Win*)
 * @param h (HitId)
 * @return (void)
 */
static void set_hover(Win* w, HitId h) {
    if (h.kind == w->hover.kind && h.i == w->hover.i)
        return;
    if (!w->page_down)
        leave_page(tab_under(w, w->hover));
    w->hover   = h;
    w->hover_t = now_ms();
    w->tip_on  = preview_follow(w);
    win_dirty(w, DIRTY_UI);
    Tab* t = tab_under(w, h);
    plat_cursor(w, h.kind == H_PAGE && covers(w) ? CUR_CROSSHAIR
                   : t                           ? t->cursor
                   : over_field(h)               ? CUR_TEXT
                   : h.kind == H_SIDE_EDGE       ? CUR_COL_RESIZE
                   : inspect_edge(w, h)          ? inspect_edge(w, h)
                                                 : panes_cursor(w, h));
}

/**
 * Return the byte of a field's text nearest to window x.
 * @param w (Win*)
 * @param f (TextField*)
 * @param box (Rect)
 * @param x (f32)
 * @return (u32)
 */
static u32 field_hit(Win* w, TextField* f, Rect box, f32 x) {
    x = w->focus == FOCUS_INSPECT ? inspect_x(w, x) : mirror_in(box, x) - field_lead(w, f, box);
    return ui_text_at(buf_str(&f->text), chrome_field_style(w), x - box.x + f->scroll);
}

/**
 * Extend the selection of a field to window x, by words after a double click.
 * @param w (Win*)
 * @param f (TextField*)
 * @param box (Rect)
 * @param x (f32)
 * @return (void)
 */
static void field_drag(Win* w, TextField* f, Rect box, f32 x) {
    u32 at = field_hit(w, f, box, x);
    if (w->sel_a != w->sel_b) {
        u32 a, b;
        field_word_at(f, at, &a, &b);
        if (at < w->sel_a)
            field_select(f, w->sel_b, a);
        else
            field_select(f, w->sel_a, MAX(b, w->sel_b));
    } else
        field_select(f, f->anchor, at);
    win_dirty(w, DIRTY_UI);
}

/**
 * Return the place of a dragged tab among those of its kind in the strip: it changes places with
 * one whose middle its edge has passed.
 * @param w (Win*)
 * @param t (const Tab*) no favorite
 * @param x (f32) its left edge, as Tab.tx
 * @return (int)
 */
static int strip_rank(Win* w, const Tab* t, f32 x) {
    int rank = 0;
    f32 edge = x;
    for (size_t i = 0; i < w->tabs.n; i++) {
        const Tab* o = w->tabs.p[i];
        if (o == t)
            edge = x + t->tw;
        else if (tab_shown(w, o) && !o->fav && o->pinned == t->pinned)
            rank += o->tx + o->tw / 2 < edge;
    }
    return rank;
}

/**
 * Note where a dragged tab is, and tell whether the pointer has moved far enough for a drag.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static bool drag_moves(Win* w, f32 x, f32 y) {
    w->drag.x = x;
    w->drag.y = y;
    if (!w->drag.moved &&
        (fabsf(x - w->drag.start_x) > 4 || (win_side(w) && fabsf(y - w->drag.start_y) > 4))) {
        w->drag.moved = true;
        pick_lift(w);
    }
    return w->drag.moved;
}

/**
 * Put a dragged tab where the pointer is in the list, or plan to put it beside another page.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void drag_tab(Win* w, f32 x, f32 y) {
    Geom* g   = &w->g;
    bool side = win_side(w);
    if (!drag_moves(w, x, y))
        return;
    Tab *t = split_head(w->drag.tab), *from = w->drag.from;
    w->drag.tab = t;
    bool out    = side ? x > g->area.x : y > g->area.y;
    if (from && from != t && !(t->split && from->split == t->split) && tabs_find(w, from) >= 0) {
        if (win_base(w) != (out ? from : t))
            win_select(w, tabs_find(w, out ? from : t));
        if (tabs_find(w, t) < 0)
            return;
        chrome_layout(w);
        panes_aim(w, x, y, .35f);
    }
    win_dirty(w, DIRTY(L_CHROME));
    if (out || (!w->pick.held && fav_drag(w, t, x, y))) {
        w->drag.fav     = out ? 0 : w->drag.fav;
        w->folders.into = NULL;
        folder_unpair(w);
        return;
    }
    int rank;
    bool pin = t->pinned;
    if (side) {
        f32 mid = y - w->drag.grab_y + 16;
        if (w->drag.on && folder_over_tab(w, t, mid)) {
            w->folders.into = NULL;
            w->hover        = (HitId){H_TAB, tabs_find(w, t)};
            return;
        }
        pin = mid < g->line.y + 10;
        if (pin) {
            folders_drag_tab(w, t, mid);
            w->hover = (HitId){H_TAB, tabs_find(w, t)};
            return;
        }
        w->folders.into = NULL;
        rank            = (int)floorf((mid - g->rest_y) / 34);
        rank            = MAX(0, rank);
    } else
        rank = strip_rank(w, t, x - w->drag.grab);
    int was = 0, last = tabs_count(w, pin) - (pin == t->pinned);
    for (size_t i = 0; w->tabs.p[i] != t; i++)
        was +=
            !w->tabs.p[i]->fav && tab_shown(w, w->tabs.p[i]) && w->tabs.p[i]->pinned == t->pinned;
    if (pin == t->pinned && MIN(rank, last) == was)
        return;
    tabs_place(w, t, pin, rank);
    w->hover = (HitId){H_TAB, tabs_find(w, t)};
}

/**
 * Move the edge of the sidebar that is being dragged.
 * @param w (Win*)
 * @param x (f32)
 * @return (void)
 */
static void drag_edge(Win* w, f32 x) {
    app.prof.set.side_w = CLAMP(x, 216, 400);
    chrome_layout(w);
    chrome_settle(w);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}

/**
 * While a link of the page is dragged, show the place at the edge of a page where it can go.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param url (Buf*) gets its address when it is dropped there now; or NULL
 * @return (bool) it is on such a place
 */
static bool link_dragged(Win* w, f32 x, f32 y, Buf* url) {
    Tab* t = win_tab(w);
    Buf u  = {0};
    if (w->page_down && !w->peek && !w->quick && t && t->page && page_dragged_link(t->page, &u) &&
        panes_aim(w, x, y, .15f)) {
        if (url)
            buf_puts(url, buf_str(&u));
    } else
        panes_aim_off(w);
    buf_free(&u);
    return w->panes.at != NULL;
}

/**
 * Follow the pointer with what it drags: a bookmark, a tab, a folder, the edge of the sidebar, a
 * divider or a page of the view.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool) false when it drags none of these
 */
static bool drag_on(Win* w, f32 x, f32 y) {
    if (w->press.kind == H_MARK && marks_drag(w, x))
        w->tip_on = false;
    else if (w->drag.on)
        drag_tab(w, x, y);
    else if (w->folders.lifted)
        folder_drag(w, x, y);
    else if (w->press.kind == H_SIDE_EDGE)
        drag_edge(w, x);
    else if (inspect_drag(w, x, y))
        w->tip_on = false;
    else if (!panes_drag(w, x, y))
        return false;
    w->mx = x;
    w->my = y;
    return true;
}

/**
 * Go on selecting text in the field with the keyboard, once the mouse has moved from its press.
 * @param w (Win*)
 * @param x (f32)
 * @return (void)
 */
static void select_to(Win* w, f32 x) {
    TextField* f = win_field(w);
    if (!f)
        return;
    if (fabsf(x - w->drag.start_x) > 3)
        w->fresh_click = false;
    if (!w->fresh_click)
        field_drag(w, f, field_box(w), x);
}

/**
 * Handle the mouse at window point x, y; sx, sy is the same place on the screen.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param m (Mods)
 * @param sx (f32)
 * @param sy (f32)
 * @return (void)
 */
void win_mouse_move(Win* w, f32 x, f32 y, Mods m, f32 sx, f32 sy) {
    x = mirror_x(w, x);
    locks_touch(w);
    Tab* t = win_tab(w);
    if (!t)
        return;
    if (w->lock) {
        MouseInfo mi = mouse_info(w, mirror_rect(w, w->g.page), x, y, 0, 0, m, sx, sy);
        PG(page_mouse_move(w->lock->page, &mi));
        return;
    }
    chrome_layout(w);
    if (drag_on(w, x, y) || switch_mouse(w, x, y, false, m.ctrl))
        return;
    if (w->selecting) {
        select_to(w, x);
        w->mx = x;
        w->my = y;
        return;
    }
    if (w->page_down && start_drag(w, x, y)) {
        w->mx = x;
        w->my = y;
        return;
    }
    reveal_move(w, x, y);
    HitId h     = chrome_hit(w, x, y);
    bool status = t->status && *t->status;
    if (status)
        w->dirty |= DIRTY(L_STATUS);
    if (!w->page_down)
        set_hover(w, h);
    Tab* to = w->page_down ? t : tab_under(w, h);
    Rect at = to ? chrome_layer_rect(w, win_layer(to)) : (Rect){0};
    if (picture_drag(w, x, y) || picture_covers(w) || dev_overlay_covers(w))
        to = NULL;
    if (dev_overlay_covers(w))
        win_dirty(w, DIRTY(L_LIT));
    if (boost_covers(w)) {
        win_dirty(w, DIRTY(L_BOOST));
        to = to == t ? NULL : to;
    }
    if (to && to->page && !app.in_page) {
        MouseInfo mi = mouse_info(w, at, x, y, 0, 0, m, sx, sy);
        w->mx        = x;
        w->my        = y;
        if (!w->tip_on && w->hover_t < INFINITY)
            w->hover_t = now_ms();
        PG(page_mouse_move(to->page, &mi));
        link_dragged(w, x, y, NULL);
    }
    w->mx = x;
    w->my = y;
    inspect_move(w, x, y);
    panes_point(w);
}

/**
 * Forget what was hovered when the mouse leaves the window.
 * @param w (Win*)
 * @return (void)
 */
void win_mouse_leave(Win* w) {
    if (!w->tabs.n || w->page_down)
        return;
    w->mx = w->my = -1;
    leave_page(tab_under(w, w->hover));
    reveal_leave(w);
    w->hover  = (HitId){0, 0};
    w->tip_on = false;
    inspect_move(w, -1, -1);
    win_dirty(w, DIRTY_UI);
}

static void show_context(Win* w);
typedef VEC(MenuItem) MenuItems;

/**
 * Return the menu item that moves a tab or a folder to a space; the text lasts until the next call
 * for it.
 * @param i (int)
 * @return (const char*)
 */
const char* space_label(int i) {
    static char text[SPACE_MAX][160];
    Str n = space_name(i);
    snprintf(text[i], sizeof text[i], tr("Move to " STR_FMT), STR_ARG(n));
    return text[i];
}

/**
 * Move a tab to another space without showing it.
 * @param w (Win*)
 * @param i (int)
 * @param space (int)
 * @return (void)
 */
void tab_to_space(Win* w, int i, int space) {
    Tab* t = w->tabs.p[i];
    if (t->fav)
        return;
    if (i == w->active)
        win_step_off(w, true);
    if (t->win != w)
        return;
    tab_set_space(t, space);
    win_dirty(w, DIRTY_UI);
    session_touch();
}

/**
 * Tell whether closing the tabs after a place, or all others, closes tab k as well.
 * @param w (const Win*)
 * @param k (int)
 * @param stay (int) the tab that stays, with its view
 * @return (bool)
 */
static bool goes_too(const Win* w, int k, int stay) {
    const Tab *t = w->tabs.p[k], *s = w->tabs.p[stay];
    return t != s && !(t->split && t->split == s->split) && !t->pinned && tab_shown(w, t) &&
           t->away != AWAY_SHOWN;
}

/**
 * Tell whether there is a tab from place `from` on that goes_too.
 * @param w (const Win*)
 * @param from (int)
 * @param stay (int)
 * @return (bool)
 */
static bool any_goes(const Win* w, int from, int stay) {
    for (int k = from; k < (int)w->tabs.n; k++)
        if (goes_too(w, k, stay))
            return true;
    return false;
}

/**
 * Close the tabs of this space after one, or all others, but for pinned ones, and offer to bring
 * them back.
 * @param w (Win*)
 * @param stay (const Tab*)
 * @param all (bool) also those before it
 * @return (void)
 */
static void close_others(Win* w, const Tab* stay, bool all) {
    VEC(Tab*) go = {0};
    int n = 0, back = 0, at = tabs_find(w, stay);
    for (int k = all ? 0 : at + 1; k < (int)w->tabs.n; k++)
        if (goes_too(w, k, at))
            vec_push(&go, w->tabs.p[k]);
    for (int pass = 0; pass < 2; pass++)
        for (size_t k = go.n; k-- > 0;) {
            int i = tabs_find(w, go.p[k]);
            if (i < 0 || (view_returns(go.p[k]) > 0) != pass)
                continue;
            int size = split_count(go.p[k]), kept = view_returns(go.p[k]);
            bool gone = user_close(w, i);
            n += gone ? size : 0;
            back += gone ? kept : 0;
        }
    vec_free(&go);
    char m[160];
    snprintf(m, sizeof m, trn((u64)n, "Closed one tab", "Closed %d tabs"), n);
    if (n && !w->closing)
        win_toast(w, m, back);
}

/**
 * Load the page of a tab again, also of one that is asleep.
 * @param t (Tab*)
 * @return (void)
 */
void tab_reload(Tab* t) {
    t = same_home(t);
    tab_ensure(t);
    t->seen = wall_ms();
    if (t->page)
        PG(page_reload(tab_web_page(t), false));
}

/**
 * Close all other tabs than one, or those after it.
 * @param w (Win*)
 * @param i (int) that one, which comes to the front unless one before it stays there
 * @param after (bool)
 * @return (void)
 */
static void close_beside(Win* w, int i, bool after) {
    Tab* stay = w->tabs.p[i];
    if (!after || w->active > i)
        stay = win_select_tab(w, stay);
    if (stay)
        close_others(w, stay, !after);
}

/**
 * Do what was chosen in the context menu of tab i.
 * @param w (Win*)
 * @param i (int)
 * @param r (int) number of the menu item
 * @return (void)
 */
static void tab_choice(Win* w, int i, int r) {
    if (live_tab_choice(w, w->tabs.p[i], r))
        return;
    if (folder_choice(w, w->tabs.p[i], r))
        return;
    switch (r) {
    case 1:
        win_open(w, S(""), true, i + 1);
        break;
    case 2:
        win_open_from(w, w->tabs.p[i], str_c(w->tabs.p[i]->url), true, i + 1);
        break;
    case 3:
        if (win_select_tab(w, w->tabs.p[i]))
            win_command(w, CMD_MOVE_TAB_WINDOW);
        break;
    case 4:
        tab_reload(w->tabs.p[i]);
        break;
    case 18:
        fav_add(w->tabs.p[i], INT_MAX);
        break;
    case 5:
        user_close(w, i);
        break;
    case 9:
        tab_pin(w->tabs.p[i], !w->tabs.p[i]->pinned);
        break;
    case 10:
        if (w->tabs.p[i]->split)
            split_apart(w->tabs.p[i]);
        else
            panes_join(w, w->tabs.p[i]);
        break;
    case 11:
        win_tidy(w);
        break;
    case 12:
        if (tab_may_sleep(same_home(w->tabs.p[i])))
            tab_sleep(same_home(w->tabs.p[i]));
        else
            win_toast(w, "This tab is in use and stays awake", 0);
        break;
    case 13:
        sleep_set_never(str_c(w->tabs.p[i]->url), !sleep_never(str_c(w->tabs.p[i]->url)));
        break;
    case 14:
        tab_rename(w, w->tabs.p[i]);
        break;
    case 17:
        if (link_opens_in(str_c(w->tabs.p[i]->url), w->space))
            link_site_usual(w, str_c(w->tabs.p[i]->url));
        else
            link_site_place(w, str_c(w->tabs.p[i]->url), LINK_SPACE, w->space);
        break;
    case 6:
    case 7:
        close_beside(w, i, r == 7);
        break;
    case 8:
        win_command(w, CMD_REOPEN);
        break;
    default:
        if (r >= 20)
            tab_to_space(w, i, r - 20);
        break;
    }
}

/**
 * Show the context menu of tab i and do what is chosen.
 * @param w (Win*)
 * @param i (int)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void tab_menu(Win* w, int i, f32 x, f32 y) {
    if (w->tabs.p[i]->fav) {
        fav_menu(w, i, x, y);
        return;
    }
    if (pick_menu(w, i, x, y))
        return;
    const Tab* t  = w->tabs.p[i];
    bool side     = win_side(w);
    MenuItem it[] = {
        {side ? "New Tab Below" : "New Tab to the Right", 1, 0, 0},
        {"Rename\xE2\x80\xA6", 14, 0, 0},
        {"Duplicate", 2, 0, 0},
        {"Move to New Window", 3, (int)w->tabs.n <= split_count(t), 0},
        {0},
        {t->pinned ? "Unpin" : "Pin", 9, 0, 0},
        {t->till > 0 ? "Change How Long It Is Kept\xE2\x80\xA6" : "Keep for a While\xE2\x80\xA6",
         19, app.prof.incognito || w->quick, 0},
        {"Favorite in Every Space", 18, !fav_can(t) || t->split, 0},
        {t->split ? "End Split View" : "Open Beside This Page", 10, !t->split && i == w->active, 0},
        {"Reload", 4, 0, 0},
        {"Put to Sleep", 12, !tab_awake(t) || t->away == AWAY_SHOWN || win_layer(t) != L__N, 0},
        {"Never Put This Site to Sleep", 13, !url_host_of(str_c(t->url)).n,
         sleep_never(str_c(t->url))},
        {"Always Open Links to This Site Here", 17,
         app.prof.incognito || !url_host_of(str_c(t->url)).n,
         link_opens_in(str_c(t->url), w->space)},
        {0},
        {t->split ? "Close These Pages" : "Close Tab", 5, 0, 0},
        {"Close Other Tabs", 6, !any_goes(w, 0, i), 0},
        {side ? "Close Tabs Below" : "Close Tabs to the Right", 7, !any_goes(w, i + 1, i), 0},
        {0},
        {"Reopen Closed Tab", 8, !archive_all()->n, 0},
        {"Tidy Up Tabs", 11, !tidy_count(w), 0}};
    MenuItems v = {0};
    vec_reserve(&v, LIVE_ITEMS);
    v.n = (size_t)live_tab_items(t, v.p);
    for (size_t k = 0; k < ARRAY_LEN(it); k++)
        vec_push(&v, it[k]);
    vec_reserve(&v, v.n + FOLDER_ITEMS);
    v.n += (size_t)folder_items(w, w->tabs.p[i], v.p + v.n);
    if (space_count() > 1) {
        vec_push(&v, (MenuItem){0});
        for (int k = 0; k < space_count(); k++)
            if (k != w->space)
                vec_push(&v, (MenuItem){space_label(k), 20 + k, false, false});
    }
    int r = plat_menu(w, x, y, v.p, (int)v.n);
    vec_free(&v);
    if ((size_t)i >= w->tabs.n)
        return;
    if (r == 19)
        until_menu(w, (HitId){H_TAB, w->tabs.p[i]->id}, x, y);
    else
        tab_choice(w, i, r);
}

/**
 * Show the context menu of the focused field and do what is chosen.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void field_menu(Win* w, f32 x, f32 y) {
    TextField* f = win_field(w);
    if (!f)
        return;
    bool sel = f->caret != f->anchor, addr = w->focus == FOCUS_ADDR;
    MenuItem it[] = {{"Cut", 1, !sel, 0},
                     {"Copy", 2, !sel, 0},
                     {"Paste", 3, 0, 0},
                     {"Paste and Go", 4, !addr, 0},
                     {"Paste and Search", 6, !addr, 0},
                     {0},
                     {"Select All", 5, !f->text.n, 0}};
    switch (plat_menu(w, x, y, it, ARRAY_LEN(it))) {
    case 1:
        win_edit(w, "cut");
        break;
    case 2:
        win_edit(w, "copy");
        break;
    case 3:
        win_edit(w, "paste");
        break;
    case 4:
        win_edit(w, "selectAll");
        win_edit(w, "paste");
        addr_enter(w, false);
        break;
    case 6:
        win_command(w, CMD_PASTE_SEARCH);
        break;
    case 5:
        win_edit(w, "selectAll");
        break;
    default:
        break;
    }
}

/**
 * Show the context menu of the address in the sidebar, which is no field, and do what is chosen.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void pill_menu(Win* w, f32 x, f32 y) {
    bool ck;
    MenuItem it[] = {{"Copy Address", CMD_COPY_URL, !win_command_enabled(w, CMD_COPY_URL, &ck), 0},
                     {"Paste and Go", CMD_PASTE_GO, !win_command_enabled(w, CMD_PASTE_GO, &ck), 0},
                     {0},
                     {"Site Settings", CMD_SITE, !win_command_enabled(w, CMD_SITE, &ck), 0}};
    const int cmd = plat_menu(w, x, y, it, ARRAY_LEN(it));
    if (cmd)
        win_command(w, cmd);
}

/**
 * Place the caret or select in a field, by the number of clicks.
 * @param w (Win*)
 * @param f (TextField*)
 * @param box (Rect)
 * @param x (f32)
 * @param clicks (int)
 * @param shift (bool)
 * @return (void)
 */
void win_field_press(Win* w, TextField* f, Rect box, f32 x, int clicks, bool shift) {
    u32 at       = field_hit(w, f, box, x);
    w->selecting = true;
    w->sel_a = w->sel_b = 0;
    w->drag.start_x     = x;
    field_unmark(f);
    if (clicks >= 3) {
        field_select(f, 0, (u32)f->text.n);
        w->selecting = false;
    } else if (clicks == 2) {
        field_word_at(f, at, &w->sel_a, &w->sel_b);
        field_select(f, w->sel_a, w->sel_b);
    } else
        field_select(f, shift ? f->anchor : at, at);
}

/**
 * Show the menu of the tab, bookmark, field or free place of the browser that was pressed.
 * @param w (Win*)
 * @param h (HitId)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void chrome_menu(Win* w, HitId h, f32 x, f32 y) {
    if (h.kind == H_TAB || h.kind == H_TAB_CLOSE)
        tab_menu(w, h.i, x, y);
    else if (h.kind == H_SPACE)
        space_menu(w, h.i, x, y);
    else if (h.kind == H_FOLDER || h.kind == H_FOLDER_ADD)
        folder_menu(w, h.i, x, y);
    else if (h.kind == H_FOLDER_NAME)
        field_menu(w, x, y);
    else if (h.kind == H_MARK)
        marks_context(w, marks_top(&app.prof, h.i), x, y);
    else if (h.kind == H_PANE)
        panes_menu(w, h.i / PP__N, x, y);
    else if (h.kind == H_INSPECT && inspect_typing(h.i))
        field_menu(w, x, y);
    else if (h.kind == H_INSPECT)
        inspect_menu(w, h.i, x, y);
    else if (h.kind == H_PILL)
        pill_menu(w, x, y);
    else if (h.kind == H_EXT)
        ext_button_menu(w, h.i, x, y);
    else if (h.kind == H_ADDR || h.kind == H_FIND_FIELD) {
        Focus f = h.kind == H_ADDR ? FOCUS_ADDR : FOCUS_FIND;
        if (w->focus != f) {
            win_focus(w, f);
            if (f == FOCUS_ADDR)
                win_edit(w, "selectAll");
        }
        field_menu(w, x, y);
    } else if (h.kind == H_CHROME || h.kind == H_SPACE_ADD) {
        bool on = app.prof.set.bookmarks_bar, side = app.prof.set.sidebar;
        MenuItem it[]           = {{"Show Bookmarks Bar", 1, side, on && !side},
                                   {"Tabs in Sidebar", 2, 0, side},
                                   {"Tidy Up Tabs", 3, !tidy_count(w), 0},
                                   {"New Folder", 5, !side, 0},
                                   {"New Space\xE2\x80\xA6", 4, 0, 0},
                                   {0},
                                   {"Command Bar", 6, 0, 0},
                                   {"Full Page View", 7, 0, w->bare.on}};
        static const int cmds[] = {0,        CMD_BOOKMARKS_BAR, CMD_SIDEBAR_MODE,
                                   CMD_TIDY, CMD_SPACE_NEW,     CMD_FOLDER_NEW,
                                   CMD_BAR,  CMD_FULL_PAGE};
        int r                   = plat_menu(w, x, y, it, ARRAY_LEN(it));
        if (r)
            win_command(w, cmds[r]);
    }
}

/**
 * Show the context menu of a control below it, as for a key or assistive technology.
 * @param w (Win*)
 * @param h (HitId)
 * @return (void)
 */
void win_menu(Win* w, HitId h) {
    Rect r = ax_rect(w, h);
    if (h.kind == H_SHIELD || h.kind == H_MARK_MORE)
        win_press(w, h);
    else if (!app.in_page)
        chrome_menu(w, h.kind >= H_BACK && h.kind <= H_RELOAD ? (HitId){H_CHROME, 0} : h, r.x + 8,
                    r.y + r.h + 2);
}

/**
 * Select the pressed tab and get ready to drag it.
 * @param w (Win*)
 * @param i (int)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void press_tab(Win* w, int i, f32 x, f32 y) {
    Tab *t = w->tabs.p[i], *was = win_base(w);
    bool on = was == t;
    win_select(w, i);
    t = same_here(w, t);
    if (!w->closing && t->win == w)
        drag_start(w, t, x, y, on ? tabs_recent(w, t) : was);
}

/**
 * Get ready to drag a pressed tab.
 * @param w (Win*)
 * @param t (Tab*)
 * @param x (f32)
 * @param y (f32)
 * @param from (Tab*) the one that was active before, to show it beside; or NULL
 * @return (void)
 */
void drag_start(Win* w, Tab* t, f32 x, f32 y, Tab* from) {
    w->drag.from    = from;
    w->drag.grab_y  = y - t->vy;
    w->drag.start_y = y;
    w->drag.on      = true;
    w->drag.moved   = false;
    w->drag.tab     = t;
    w->drag.grab    = x - t->vx;
    w->drag.start_x = w->drag.x = x;
    w->drag.y                   = y;
    folder_grab(w, t->folder, x);
}

/**
 * Handle a press on our developer tools; in one of their fields it moves the caret.
 * @param w (Win*)
 * @param i (int) IControl
 * @param x (f32)
 * @param y (f32)
 * @param clicks (int)
 * @param shift (bool)
 * @return (void)
 */
static void press_inspect(Win* w, int i, f32 x, f32 y, int clicks, bool shift) {
    const TextField* was = inspect_field(w);
    inspect_press(w, i, x, y, clicks);
    if (!inspect_typing(i) || !inspect_field(w))
        return;
    w->fresh_click = false;
    win_field_press(w, win_field(w), field_box(w), x, clicks, shift && was == inspect_field(w));
}

/**
 * Handle a press of the main button on a part of the browser that acts at once.
 * @param w (Win*)
 * @param t (Tab*)
 * @param h (HitId)
 * @param x (f32)
 * @param y (f32)
 * @param clicks (int)
 * @param shift (bool)
 * @return (void)
 */
static void press_chrome(Win* w, Tab* t, HitId h, f32 x, f32 y, int clicks, bool shift) {
    bool was = w->focus == FOCUS_ADDR;
    switch (h.kind) {
    case H_TAB:
        press_tab(w, h.i, x, y);
        break;
    case H_FOLDER:
        if (clicks == 2) {
            folder_toggle(w, h.i);
            w->press = (HitId){0, 0};
            folder_rename(w, w->folders.list.p[h.i]);
        } else
            folder_press(w, h.i, x, y);
        break;
    case H_FOLDER_NAME:
        w->fresh_click = false;
        win_field_press(w, &w->folders.name, field_box(w), x, clicks, shift);
        break;
    case H_TITLEBAR:
    case H_CHROME:
        w->press = (HitId){0, 0};
        if (was && !t->addr_dirty)
            win_focus(w, FOCUS_PAGE);
        if (clicks == 2 && h.kind == H_TITLEBAR)
            plat_titlebar_double_click(w);
        else
            plat_drag_window(w);
        break;
    case H_PILL:
        win_command(w, CMD_LOCATION);
        w->press = (HitId){0, 0};
        break;
    case H_MARK:
        marks_press(w, h.i, x);
        break;
    case H_SIDE_EDGE:
        if (clicks == 2)
            app.prof.set.side_w = 244;
        break;
    case H_SPLIT_BAR:
    case H_PANE:
        panes_press(w, h, x, y, clicks);
        break;
    case H_ADDR:
        if (!was)
            win_focus(w, FOCUS_ADDR);
        if (!win_tab(w))
            break;
        win_field_press(w, addr_field(w), w->g.addr_text, x, clicks, was && shift);
        w->fresh_click = !was && clicks == 1;
        break;
    case H_INSPECT:
        press_inspect(w, h.i, x, y, clicks, shift);
        break;
    case H_FIND_FIELD:
        win_focus(w, FOCUS_FIND);
        w->fresh_click = false;
        win_field_press(w, &w->find, w->g.find_text, x, clicks, shift);
        break;
    default:
        break;
    }
}

/**
 * Close the downloads panel, unless the press is on it or on its button.
 * @param w (Win*)
 * @param kind (u8) what is pressed
 * @return (void)
 */
static void close_downloads(Win* w, u8 kind) {
    if (!w->dl_open || kind == H_DLP || dl_part(kind) || kind == H_DL_ALL || kind == H_DOWNLOADS)
        return;
    w->dl_open = false;
    win_dirty(w, DIRTY_UI);
}

/**
 * Tell whether a press leaves the keyboard where it is: a folder's name keeps it in its field, and
 * the card about the site on itself and on what opens and closes it.
 * @param w (const Win*)
 * @param kind (u8) what is pressed
 * @return (bool)
 */
static bool press_keeps_focus(const Win* w, u8 kind) {
    return w->focus == FOCUS_SITE     ? kind == H_SITE || kind == H_SECURITY || kind == H_SHIELD
           : w->focus == FOCUS_FOLDER ? kind == H_FOLDER_NAME
           : w->focus == FOCUS_KEPT   ? kind == H_KEPT
                                      : w->focus != FOCUS_CHROME || pick_holds(w, kind);
}

/**
 * Take the keyboard from the chrome, a folder's name or the card about the site, when something
 * else is pressed.
 * @param w (Win*)
 * @param h (HitId*) what is pressed; found again, as the page that gets the focus may close tabs
 * @param x (f32)
 * @param y (f32)
 * @param button (int)
 * @return (bool) whether that is all: it was the rest of the folder's row, or the window has gone
 */
static bool press_ends_focus(Win* w, HitId* h, f32 x, f32 y, int button) {
    if (h->kind == H_SITE)
        w->site.ring = false;
    if (press_keeps_focus(w, h->kind))
        return false;
    bool same =
        folder_renaming(w) && h->kind == H_FOLDER && w->folders.list.p[h->i] == w->folders.renaming;
    win_focus(w, FOCUS_PAGE);
    if (w->closing || (same && button == 0))
        return true;
    chrome_layout(w);
    *h = chrome_hit(w, x, y);
    return false;
}

/**
 * Return the bit that a button has among those that are held down.
 * @param button (int) as in the DOM
 * @return (int)
 */
static int button_bit(int button) { return button == 0 ? 1 : button == 2 ? 2 : 4; }

/**
 * Tell whether a press comes too soon for a page of ours that asks: whoever sent the user there may
 * have asked for a double click, whose second half would be the answer.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool press_too_soon(const Tab* t) {
    const Url* u  = t->page ? page_url(t->page) : NULL;
    const Str url = u ? u->href : S("");
    const bool asks =
        (t->danger && *t->danger && t->failed) ||
        (str_starts(url, S("about:extensions?")) && !str_starts(url, S("about:extensions?t=")));
    return asks && !pressed_after(t->came, 500);
}

/**
 * Give a press to the page, which gets the keyboard too, unless the start page takes it, and show
 * the menu it may ask for.
 * @param w (Win*)
 * @param t (Tab*) the active one
 * @param mi (MouseInfo*) without the buttons that are down
 * @param x (f32) in the window
 * @param y (f32)
 * @return (void)
 */
static void press_page(Win* w, Tab* t, MouseInfo* mi, f32 x, f32 y) {
    if (t->away) {
        win_select(w, w->active);
        win_focus(w, FOCUS_PAGE);
        return;
    }
    if (mi->button == 0 && start_press(w, x, y))
        return;
    if (w->focus != FOCUS_PAGE)
        win_focus(w, FOCUS_PAGE);
    if (reader_veil(t, NULL) || press_too_soon(t))
        return;
    w->buttons |= button_bit(mi->button);
    mi->buttons  = w->buttons;
    w->page_down = true;
    if (t->page && !app.in_page)
        PG(page_mouse_button(t->page, mi, true));
    if (w->ctx_on)
        show_context(w);
}

/**
 * Handle a press of a button, numbered as in the DOM, at a window point.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param button (int)
 * @param clicks (int)
 * @param m (Mods)
 * @param sx (f32)
 * @param sy (f32)
 * @return (void)
 */
void win_mouse_down(Win* w, f32 x, f32 y, int button, int clicks, Mods m, f32 sx, f32 sy) {
    x = mirror_x(w, x);
    locks_touch(w);
    Tab* t = win_tab(w);
    if (!t)
        return;
    if (w->lock) {
        MouseInfo mi = mouse_info(w, mirror_rect(w, w->g.page), x, y, button, clicks, m, sx, sy);
        press_page(w, t, &mi, x, y);
        return;
    }
    if (switch_mouse(w, x, y, true, m.ctrl))
        return;
    swipe_finish(w);
    if (w->closing || !w->tabs.n)
        return;
    chrome_layout(w);
    HitId h = chrome_hit(w, x, y);
    set_hover(w, h);
    tip_off(w);
    w->mx = x;
    w->my = y;
    if (button == 3 || button == 4) {
        win_command(w, button == 3 ? CMD_BACK : CMD_FORWARD);
        return;
    }
    close_downloads(w, h.kind);
    if (h.kind != H_PAGE && h.kind != H_EXT && ext_popup_close(w)) {
        if (h.kind == H_SCRIM || h.kind == H_PAGE2)
            return;
        chrome_layout(w);
        h = chrome_hit(w, x, y);
    }
    if (press_ends_focus(w, &h, x, y, button))
        return;
    t = win_tab(w);
    if (h.kind == H_SCRIM) {
        close_or_sleep(w, w->active);
        return;
    }
    if (h.kind == H_PAGE2 && tab_under(w, h)) {
        win_select(w, tabs_find(w, tab_under(w, h)));
        chrome_layout(w);
        t = win_tab(w);
        h = (HitId){H_PAGE, 0};
        set_hover(w, h);
    }
    if (h.kind == H_PAGE) {
        if (dev_overlay_press(w, button) || picture_down(w, x, y, button) ||
            boost_press(w, button, clicks))
            return;
        MouseInfo mi = mouse_info(w, mirror_rect(w, w->g.page), x, y, button, clicks, m, sx, sy);
        press_page(w, t, &mi, x, y);
        return;
    }
    if (button == 2) {
        chrome_menu(w, h, x, y);
        return;
    }
    w->press = h;
    win_dirty(w, DIRTY_UI);
    if (button == 0 && !pick_press(w, h, m, x, y))
        press_chrome(w, t, h, x, y, clicks, m.shift);
}

/**
 * Cancel a running download, show a finished one in its folder, or start a failed one again.
 * @param d (Download*)
 * @return (void)
 */
static void download_action(Download* d) {
    if (d->state == DL_ACTIVE) {
        app_download_cancel(d);
        return;
    }
    if (d->state == DL_DONE) {
        plat_reveal(d->path);
        return;
    }
    app_download_again(d);
}

/**
 * Do what a click in the downloads panel or on its button does.
 * @param w (Win*)
 * @param h (HitId)
 * @return (void)
 */
static void click_downloads(Win* w, HitId h) {
    if (h.kind == H_DOWNLOADS) {
        w->dl_open = !w->dl_open;
        if (w->dl_open)
            omni_clear(&w->omni);
        if (w->focus == FOCUS_SITE)
            win_focus(w, FOCUS_PAGE);
        win_dirty(w, DIRTY_UI);
        return;
    }
    if (h.kind == H_DL_ALL) {
        w->dl_open = false;
        win_open(w, S("about:downloads"), true, w->active + 1);
        return;
    }
    if ((size_t)h.i >= app.prof.dls.n)
        return;
    if ((h.kind == H_DL_KEEP || h.kind == H_DL_ROW) && pressed_at > 0 &&
        !pressed_after(w->dl_came, 500))
        return;
    Download* d = app.prof.dls.p[h.i];
    if (h.kind == H_DL_ACTION)
        download_action(d);
    else if (h.kind == H_DL_PAUSE)
        app_download_pause(d);
    else if (h.kind == H_DL_KEEP)
        app_download_keep(d);
    else if (h.kind == H_DL_DELETE)
        app_download_delete(d);
    else if (d->state == DL_DONE) {
        app_download_open(d);
        w->dl_open = false;
        win_dirty(w, DIRTY_UI);
    }
}

/**
 * Do what a click on a card means that wants an answer.
 * @param w (Win*)
 * @param h (HitId)
 * @return (void)
 */
static void click_card(Win* w, HitId h) {
    switch (h.kind) {
    case H_PERMIT:
        permit_press(w, h.i);
        break;
    case H_KEPT:
        kept_press(w, h.i, w->mx, 1, false);
        break;
    case H_PERMIT_ICON:
        permit_icon_press(w);
        break;
    case H_LOGIN:
        login_press(w, h.i);
        break;
    case H_PASSKEY:
        passkey_press(w, h.i);
        break;
    case H_PICTURE:
        picture_press(w, h.i);
        break;
    case H_AGENT:
        agents_press(w, h.i);
        break;
    default:
        break;
    }
}

/**
 * Do what a click on the sidebar, a preview or a message means.
 * @param w (Win*)
 * @param h (HitId)
 * @return (void)
 */
static void click_more(Win* w, HitId h) {
    switch (h.kind) {
    case H_SHIELD:
    case H_SECURITY:
        site_open(w, h.kind);
        break;
    case H_SITE:
        site_press(w, h.i);
        break;
    case H_READER:
        win_command(w, CMD_READER);
        break;
    case H_MENU:
        caption_menu(w);
        break;
    case H_CAPTION:
        plat_caption(w, h.i);
        break;
    case H_SIDE_TOGGLE:
        win_command(w, CMD_SIDEBAR);
        break;
    case H_SPACE:
        space_glide(w, h.i);
        break;
    case H_SPACE_ADD:
        sidebar_new_menu(w);
        break;
    case H_FOLDER:
        folder_toggle(w, h.i);
        break;
    case H_TIDY:
        win_tidy(w);
        break;
    case H_TOAST_ACT:
        toast_undo(w);
        break;
    case H_KEEP:
        win_command(w, CMD_QUICK_KEEP);
        break;
    case H_KEEP_MENU:
        quick_menu(w);
        break;
    case H_FULL_LEAVE:
        win_command(w, CMD_FULL_PAGE);
        break;
    case H_BOOST_ACT:
        boost_click(w, h.i);
        break;
    case H_EXT:
        ext_button_press(w, h.i);
        break;
    case H_PLAYER:
        player_click(w, h.i);
        break;
    case H_PEEK_OPEN:
    case H_PEEK_SPLIT:
        peek_expand(w, h.kind == H_PEEK_SPLIT);
        break;
    case H_PEEK_CLOSE:
        close_or_sleep(w, w->active);
        break;
    case H_PANE:
        panes_click(w, h.i);
        break;
    default:
        click_card(w, h);
    }
}

/**
 * Do what a row below the field says.
 * @param w (Win*)
 * @param row (int)
 * @param bg (bool) in a new tab, or behind the page in front
 * @return (void)
 */
static void click_row(Win* w, int row, bool bg) {
    if (palette_on(w))
        palette_run(w, row, bg);
    else if (row < w->omni.n)
        bar_run(w, row, bg);
}

/**
 * Do what a click on a control does, with the middle button or Command in a new tab.
 * @param w (Win*)
 * @param h (HitId)
 * @param button (int)
 * @param m (Mods)
 * @return (void)
 */
static void click(Win* w, HitId h, int button, Mods m) {
    Tab* t  = win_tab(w);
    bool bg = m.meta || button == 1;
    switch (h.kind) {
    case H_TAB:
        if (button == 1)
            close_or_sleep(w, h.i);
        else
            pick_click(w, h.i);
        break;
    case H_TAB_CLOSE:
        close_or_sleep(w, h.i);
        break;
    case H_NEW_TAB:
        win_command(w, CMD_NEW_TAB);
        break;
    case H_BACK:
        win_command(w, CMD_BACK);
        break;
    case H_FORWARD:
        win_command(w, CMD_FORWARD);
        break;
    case H_RELOAD:
        win_command(w, t->loading ? CMD_STOP : m.shift ? CMD_RELOAD_HARD : CMD_RELOAD);
        break;
    case H_STAR:
        win_command(w, CMD_BOOKMARK);
        break;
    case H_MARK:
        if (h.i < (int)w->g.marks.n)
            marks_open(w, marks_top(&app.prof, h.i), w->g.marks.p[h.i].x, w->g.marks.p[h.i].y + 26,
                       bg);
        break;
    case H_MARK_MORE:
        marks_rest(w);
        break;
    case H_SUG:
        click_row(w, h.i, bg);
        break;
    case H_FIND_PREV:
        find_run(w, false);
        break;
    case H_FIND_NEXT:
        find_run(w, true);
        break;
    case H_FIND_CLOSE:
        find_close(w);
        break;
    case H_DOWNLOADS:
    case H_DL_ALL:
        click_downloads(w, h);
        break;
    case H_FOLDER_ADD:
        folder_new_inside(w, h.i);
        break;
    case H_PHONE:
        phone_press(w, h.i);
        break;
    default:
        if (dl_part(h.kind))
            click_downloads(w, h);
        else
            click_more(w, h);
        break;
    }
}

/**
 * Do what a click on a control does, for assistive technology.
 * @param w (Win*)
 * @param h (HitId)
 * @return (void)
 */
void win_press(Win* w, HitId h) {
    Tab* t          = win_tab(w);
    const bool stop = h.kind == H_AGENT && h.i == AG_STOP;
    if (!t || (app.in_page && !stop))
        return;
    if (h.kind == H_TAB)
        win_select(w, h.i);
    else if (h.kind == H_SWITCH)
        switch_pick(w, h.i);
    else if (h.kind == H_ADDR || h.kind == H_PILL)
        win_command(w, CMD_LOCATION);
    else if (h.kind == H_FIND_FIELD)
        win_focus(w, FOCUS_FIND);
    else if (h.kind == H_PAGE2 && tab_under(w, h))
        win_select(w, tabs_find(w, tab_under(w, h)));
    else if (h.kind == H_PAGE) {
        if (t->away)
            win_select(w, w->active);
        win_focus(w, FOCUS_PAGE);
    } else if (h.kind == H_INSPECT) {
        const Rect r = inspect_rect(w, h.i);
        inspect_press(w, h.i, r.x + r.w / 2, r.y + r.h / 2, 1);
    } else
        click(w, h, 0, (Mods){0});
}

/**
 * Give the release of a mouse button to the page it was pressed in.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param button (int)
 * @param clicks (int)
 * @param m (Mods)
 * @param sx (f32)
 * @param sy (f32)
 * @return (void)
 */
static void page_release(Win* w, f32 x, f32 y, int button, int clicks, Mods m, f32 sx, f32 sy) {
    Tab* t    = win_tab(w);
    Buf link  = {0};
    bool land = button == 0 && link_dragged(w, x, y, &link);
    if (land)
        PG(page_drag_stop(t->page));
    w->buttons &= ~button_bit(button);
    w->page_down = w->buttons != 0;
    bool moved   = start_drop(w) || land;
    if (t->page && !app.in_page) {
        MouseInfo mi  = mouse_info(w, mirror_rect(w, w->g.page), moved ? -9999 : x, y, button,
                                   clicks, m, sx, sy);
        w->want_peek  = button == 0 && m.shift && !m.meta && !m.alt && !w->quick;
        w->fresh_peek = false;
        PG(page_mouse_button(t->page, &mi, false));
        w->want_peek = false;
        if (w->fresh_peek && t->page && t->win)
            PG(page_mouse_leave(t->page); page_focus(t->page, false));
    }
    if (land && !w->closing) {
        Browser* b = tab_browser(t);
        page_lead(b, t->page);
        panes_land(w, asked_by(win_open(w, buf_str(&link), false, w->active + 1), t->page));
        page_lead(b, NULL);
    }
    buf_free(&link);
    if (w->closing)
        return;
    if (button == 0 && !moved)
        login_look(w, false);
    if (w->ctx_on)
        show_context(w);
    if (!w->page_down)
        set_hover(w, chrome_hit(w, x, y));
}

/**
 * Let go of a dragged tab: beside another page, in a window of its own, or where it is.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param tab (Tab*)
 * @return (void)
 */
static void end_drag(Win* w, f32 x, f32 y, Tab* tab) {
    bool torn = win_side(w) ? x > w->g.side.w + 40 || x < -40 : fabsf(y - w->g.strip_h / 2) > 70;
    bool over = w->folders.onto;
    if (w->panes.at) {
        panes_land(w, tab);
        return;
    }
    if (pick_drop(w, tab, torn)) {
        w->folders.into = NULL;
        if (!w->closing) {
            chrome_layout(w);
            set_hover(w, chrome_hit(w, x, y));
        }
        return;
    }
    if (tab != win_base(w))
        tab = win_select_tab(w, tab);
    if (!tab) {
        w->folders.into = NULL;
        return;
    }
    if (torn && !tab->fav)
        win_command(w, CMD_MOVE_TAB_WINDOW);
    else if (torn || !fav_drop(w, tab, x, y)) {
        if (!torn) {
            w->drag.on  = true;
            w->drag.tab = tab;
            drag_tab(w, x, y);
            w->drag.on = false;
        }
    } else if (!folder_pair(w, tab)) {
        if (over)
            drag_tab(w, x, y);
        if (w->folders.into)
            folder_put(w, w->folders.into, tab);
        chrome_layout(w);
        set_hover(w, chrome_hit(w, x, y));
    }
    w->folders.into = NULL;
}

/**
 * Handle a release of a button; the end of a drag, or a click if it is where it was pressed.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param button (int)
 * @param clicks (int)
 * @param m (Mods)
 * @param sx (f32)
 * @param sy (f32)
 * @return (void)
 */
void win_mouse_up(Win* w, f32 x, f32 y, int button, int clicks, Mods m, f32 sx, f32 sy) {
    x      = mirror_x(w, x);
    Tab* t = win_tab(w);
    if (!t)
        return;
    chrome_layout(w);
    if (picture_up(w))
        return;
    if (w->page_down && w->buttons & button_bit(button)) {
        page_release(w, x, y, button, clicks, m, sx, sy);
        return;
    }
    if (w->selecting) {
        w->selecting = false;
        if (w->fresh_click) {
            TextField* f = win_field(w);
            if (f)
                field_select(f, 0, (u32)f->text.n);
        }
        w->fresh_click = false;
        w->press       = (HitId){0, 0};
        win_dirty(w, DIRTY_UI);
        return;
    }
    bool dragged = w->drag.on && w->drag.moved;
    Tab* tab     = w->drag.on ? w->drag.tab : NULL;
    w->drag.on   = false;
    if (w->press.kind == H_SIDE_EDGE)
        profile_save_settings(&app.prof);
    HitId h = chrome_hit(w, x, y), p = w->press;
    w->press = (HitId){0, 0};
    win_dirty(w, DIRTY_UI);
    if (marks_drop(w) || folder_drop(w) || panes_drop(w, x, y)) {
        chrome_layout(w);
        set_hover(w, chrome_hit(w, x, y));
        return;
    }
    if (dragged)
        end_drag(w, x, y, tab);
    else if (p.kind && p.kind == h.kind && p.i == h.i)
        click(w, h, button, m);
}

/**
 * Return where an item of the page on show is in its window.
 * @param w (Win*)
 * @param it (const WebAxItem*)
 * @return (Rect) empty without a page
 */
Rect webax_rect(Win* w, const WebAxItem* it) {
    Tab* t = win_tab(w);
    if (!t || !t->page)
        return (Rect){0};
    f32 sx, sy, z = page_zoom(t->page) * dev_scale(t);
    page_scroll_pos(t->page, &sx, &sy);
    Rect g = mirror_rect(w, w->g.page);
    return (Rect){(it->r.x - sx) * z + g.x, (it->r.y - sy) * z + g.y, it->r.w * z, it->r.h * z};
}

/**
 * Scroll to an element of the page and click it, or only focus it.
 * @param w (Win*)
 * @param node (const Node*)
 * @param focus_only (bool)
 * @return (void)
 */
void win_web_press(Win* w, const Node* node, bool focus_only) {
    Tab* t = win_tab(w);
    f32 x = 0, y = 0;
    WebAxPress did;
    if (!t || !t->page || app.in_page)
        return;
    win_focus(w, FOCUS_PAGE);
    if (win_tab(w) != t || !t->page)
        return;
    PG(did = webax_press(t->page, node, focus_only, &x, &y));
    plat_wake();
    if (did != WEBAX_CLICK || win_tab(w) != t)
        return;
    x = x * dev_scale(t) + mirror_rect(w, w->g.page).x;
    y = y * dev_scale(t) + w->g.page.y;
    win_mouse_move(w, x, y, (Mods){0}, 0, 0);
    win_mouse_down(w, x, y, 0, 1, (Mods){0}, 0, 0);
    win_mouse_up(w, x, y, 0, 1, (Mods){0}, 0, 0);
}

/**
 * Scroll the list of tabs; what is being dragged stays at the pointer and finds a new place.
 * @param w (Win*)
 * @param dy (f32)
 * @return (void)
 */
static void scroll_list(Win* w, f32 dy) {
    f32 was       = w->tab_scroll;
    w->tab_scroll = CLAMP(was + dy, 0, MAX(0, w->g.list_h - w->g.list.h));
    chrome_layout(w);
    if (w->tab_scroll == was)
        return;
    chrome_settle(w);
    if (w->drag.on)
        drag_tab(w, w->drag.x, w->drag.y);
    else if (w->folders.moved)
        folder_drag(w, w->folders.drag_x, w->folders.drag_y);
    win_dirty(w, DIRTY(L_CHROME));
}

/**
 * Zoom by the wheel with Control, one step for each notch or as much on a touchpad.
 * @param w (Win*)
 * @param dy (f32)
 * @return (void)
 */
static void wheel_zoom(Win* w, f32 dy) {
    const f32 notch = 90;
    if (w->wheel_zoom * dy < 0)
        w->wheel_zoom = 0;
    w->wheel_zoom += dy;
    if (fabsf(w->wheel_zoom) < notch)
        return;
    w->wheel_zoom = 0;
    win_command(w, dy < 0 ? CMD_ZOOM_IN : CMD_ZOOM_OUT);
}

/**
 * Deliver TouchEvent to the page under a point; true when the page cancelled it.
 * @param w (Win*)
 * @param phase (int) TOUCH_
 * @param id (int) the finger that changed
 * @param x (f32)
 * @param y (f32)
 * @param t (const TouchInfo*) fingers in window points
 * @return (bool)
 */
bool win_touch(Win* w, int phase, int id, f32 x, f32 y, const TouchInfo* t) {
    Tab* tab = win_tab(w);
    if (!tab || !tab->page || app.in_page || !t)
        return false;
    x       = mirror_x(w, x);
    HitId h = chrome_hit(w, x, y);
    Tab* to = tab_under(w, h.kind == H_NONE ? (HitId){H_PAGE, 0} : h);
    if (phase == TOUCH_START) {
        if (!to || !to->page)
            return false;
        w->touching = true;
    } else if (!w->touching)
        return false;
    else if (!to || !to->page)
        to = tab;
    if (!to || !to->page)
        return false;
    const Rect at = chrome_layer_rect(w, win_layer(to));
    const f32 k   = dev_scale(to);
    TouchInfo e   = *t;
    e.phase       = phase;
    e.changed     = id;
    for (int i = 0; i < e.n; i++) {
        e.p[i].screen_x = e.p[i].x;
        e.p[i].screen_y = e.p[i].y;
        e.p[i].x        = (mirror_x(w, e.p[i].x) - at.x) / k;
        e.p[i].y        = (e.p[i].y - at.y) / k;
    }
    bool taken;
    PG(taken = page_touch(to->page, &e));
    if ((phase == TOUCH_END && t->n <= 1) || phase == TOUCH_CANCEL)
        w->touching = false;
    return taken;
}

/**
 * Show or hide the handles of a selection on a phone.
 * @param w (Win*)
 * @param on (bool)
 * @return (void)
 */
void win_grips_show(Win* w, bool on) {
    if (!w || w->grips.on == on)
        return;
    w->grips.on   = on;
    w->grips.drag = 0;
    win_dirty(w, DIRTY(L_PAGE));
}

/**
 * Drag a selection handle, or put the handles away; true when the finger is for them.
 * @param w (Win*)
 * @param phase (int) TOUCH_
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
bool win_grips(Win* w, int phase, f32 x, f32 y) {
    if (!w || !win_phone(w))
        return false;
    Tab* t = win_tab(w);
    if (!t || !t->page)
        return false;
    x = mirror_x(w, x);
    if (phase == TOUCH_START) {
        int hit = phone_grip_at(w, x, y);
        if (hit) {
            w->grips.drag = hit;
            return true;
        }
        if (w->grips.on) {
            win_grips_show(w, false);
            return false;
        }
        return false;
    }
    if (!w->grips.drag)
        return false;
    if (phase == TOUCH_MOVE) {
        const Rect at = chrome_layer_rect(w, win_layer(t));
        const f32 k   = dev_scale(t);
        PG(page_select_to(t->page, w->grips.drag, (x - at.x) / k, (y - at.y) / k));
        win_dirty(w, DIRTY(L_PAGE));
        return true;
    }
    w->grips.drag = 0;
    return true;
}

/**
 * Scroll what the pointer is on: a page, also one without the input, or the sidebar, whose spaces
 * are gone through sideways.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param dx (f32)
 * @param dy (f32)
 * @param m (Mods)
 * @param phase (WheelPhase)
 * @return (void)
 */
void win_fingers(Win* w, f32 x, f32 y, f32 dx, f32 dy, Mods m, WheelPhase phase) {
    Tab* t = win_tab(w);
    if (!t || app.in_page)
        return;
    x             = mirror_x(w, x);
    const f32 lay = mirrored() ? -dx : dx;
    HitId h       = chrome_hit(w, x, y);
    if (h.kind == H_INSPECT && inspect_wheel(w, x, y, dx, dy))
        return;
    if (palette_on(w) && in_rect(w->g.card, x, y)) {
        palette_wheel(w, dy);
        return;
    }
    if (win_side(w) && h.kind != H_SITE && in_rect(w->g.side, x, y)) {
        tip_off(w);
        if (!swipe_wheel(w, lay, dy, phase))
            scroll_list(w, dy);
        return;
    }
    if (phase == WHEEL_END)
        swipe_wheel(w, 0, 0, phase);
    Tab* to = tab_under(w, h.kind == H_NONE ? (HitId){H_PAGE, 0} : h);
    if (!to || !to->page || (dx == 0 && dy == 0))
        return;
    tip_off(w);
    MouseInfo mi = mouse_info(w, chrome_layer_rect(w, win_layer(to)), x, y, 0, 0, m, 0, 0);
    mi.wheel_x   = dx;
    mi.wheel_y   = dy;
    mi.dx = mi.dy = 0;
    w->tip_on     = false;
    bool ours;
    PG(ours = page_wheel(to->page, &mi));
    if (ours && m.ctrl && !os_brand.meta_keys)
        wheel_zoom(w, dy);
    win_dirty(w, 0);
}

/**
 * Scroll as a wheel does, which does not tell when it begins and ends.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param dx (f32)
 * @param dy (f32)
 * @param m (Mods)
 * @return (void)
 */
void win_wheel(Win* w, f32 x, f32 y, f32 dx, f32 dy, Mods m) {
    locks_touch(w);
    win_fingers(w, x, y, dx, dy, m, WHEEL_LOOSE);
}

enum {
    CTX_LINK_TAB = 1,
    CTX_LINK_WINDOW,
    CTX_LINK_PEEK,
    CTX_LINK_SPLIT,
    CTX_LINK_SAVE,
    CTX_LINK_COPY,
    CTX_IMG_TAB,
    CTX_IMG_SAVE,
    CTX_IMG_COPY,
    CTX_CUT,
    CTX_COPY,
    CTX_PASTE,
    CTX_SELECT_ALL,
    CTX_SEARCH,
    CTX_BACK,
    CTX_FORWARD,
    CTX_RELOAD,
    CTX_BOOKMARK,
    CTX_SAVE_PAGE,
    CTX_SOURCE,
    CTX_SITE_PIN,
    CTX_SITE_UNPIN,
    CTX_SITE_LEFT,
    CTX_SITE_RIGHT,
    CTX_SITE_REMOVE,
    CTX_LINK_PRIVATE,
    CTX_STYLE,
    CTX_HIDE,
    CTX_PIP,
    CTX_TEXT_MARKDOWN,
    CTX_PAGE_MARKDOWN,
    CTX_SAVE_MARKDOWN,
    CTX_TABLE_COPY,
    CTX_TABLE_CSV,
    CTX_TABLE_JSON,
    CTX_HIGHLIGHT,
    CTX_SPELL,
    CTX_SPELL_LAST = CTX_SPELL + SPELL_ITEMS - 1
};

/**
 * Add an item to a menu; the title is borrowed and must live until the menu is shown.
 * @param v (MenuItems*)
 * @param title (const char*)
 * @param id (int)
 * @param off (bool)
 * @return (void)
 */
static void menu_add(MenuItems* v, const char* title, int id, bool off) {
    vec_push(v, (MenuItem){title, id, off, false});
}

/**
 * Add a separator to a menu, unless it is empty or ends with one.
 * @param v (MenuItems*)
 * @return (void)
 */
static void menu_separator(MenuItems* v) {
    if (v->n && v->p[v->n - 1].title)
        vec_push(v, (MenuItem){0});
}

/**
 * Add what can be done with a site when it was right-clicked on the start page.
 * @param w (Win*)
 * @param v (MenuItems*)
 * @return (void)
 */
static void site_items(Win* w, MenuItems* v) {
    StartSites l = {0};
    if (pages_is_new_tab(tab_url(win_tab(w))))
        start_sites(&app.prof, &l);
    for (size_t i = 0; i < l.n; i++) {
        if (!str_eq(str_c(l.p[i].url), str_c(w->ctx[0])))
            continue;
        menu_add(v, l.p[i].pinned ? "Unpin" : "Pin", CTX_SITE_PIN + l.p[i].pinned, false);
        menu_add(v, "Move Left", CTX_SITE_LEFT, !i);
        menu_add(v, "Move Right", CTX_SITE_RIGHT, i + 1 >= l.n);
        menu_add(v, "Remove from This Page", CTX_SITE_REMOVE, false);
        menu_separator(v);
        break;
    }
    start_sites_free(&l);
}

/**
 * Do what an item of site_items() says.
 * @param w (Win*)
 * @param item (int) a CTX_SITE_ number
 * @return (void)
 */
static void site_run(Win* w, int item) {
    Profile* p = &app.prof;
    Str url    = str_c(w->ctx[0]);
    if (item == CTX_SITE_PIN || item == CTX_SITE_UNPIN)
        start_pin(p, url, item == CTX_SITE_PIN);
    else if (item == CTX_SITE_REMOVE)
        start_remove(p, url);
    else
        start_move(p, url, start_place(p, url) + (item == CTX_SITE_LEFT ? -1 : 1));
    start_changed(NULL);
}

/**
 * Add what can be done with the table that was right-clicked, if one was.
 * @param w (Win*)
 * @param v (MenuItems*)
 * @return (void)
 */
static void table_items(Win* w, MenuItems* v) {
    if (!w->ctx_table || !export_can(win_tab(w)))
        return;
    menu_separator(v);
    menu_add(v, "Copy Table", CTX_TABLE_COPY, false);
    menu_add(v, "Save Table as CSV\xE2\x80\xA6", CTX_TABLE_CSV, false);
    menu_add(v, "Save Table as JSON\xE2\x80\xA6", CTX_TABLE_JSON, false);
}

/**
 * Build the context menu for what h_context has kept.
 * @param w (Win*)
 * @param v (MenuItems*)
 * @param search (Buf*) keeps the title of the search item
 * @return (void)
 */
static void context_items(Win* w, MenuItems* v, Buf* search) {
    const bool own = !boost_can(win_tab(w));
    bool ck, selected = str_trim(str_c(w->ctx[2])).n;
    site_items(w, v);
    if (str_c(w->ctx[0]).n) {
        menu_add(v, "Open Link in New Tab", CTX_LINK_TAB, false);
        if (!app.prof.incognito)
            menu_add(v, "Open Link in New Window", CTX_LINK_WINDOW, false);
        menu_add(v, "Open Link in New Private Window", CTX_LINK_PRIVATE, false);
        menu_add(v, "Preview Link", CTX_LINK_PEEK, w->peek || w->quick);
        menu_add(v, "Open Link Beside This Page", CTX_LINK_SPLIT, w->peek || w->quick);
        menu_add(v, "Download Linked File", CTX_LINK_SAVE, false);
        menu_add(v, "Copy Link", CTX_LINK_COPY, false);
    }
    if (str_c(w->ctx[1]).n) {
        menu_separator(v);
        menu_add(v, "Open Image in New Tab", CTX_IMG_TAB, false);
        menu_add(v, "Save Image to Downloads", CTX_IMG_SAVE, false);
        menu_add(v, "Copy Image Address", CTX_IMG_COPY, false);
    }
    if (w->ctx_video) {
        menu_separator(v);
        menu_add(v, "Picture in Picture", CTX_PIP, false);
        menu_separator(v);
    }
    if (w->ctx_editable) {
        MenuItem spell[SPELL_ITEMS];
        const Str wrong = str_c(w->ctx[3]);
        for (int i = 0, n = wrong.n ? spell_items(wrong, CTX_SPELL, spell) : 0; i < n; i++)
            vec_push(v, spell[i]);
        menu_separator(v);
        menu_add(v, "Cut", CTX_CUT, !selected);
        menu_add(v, "Copy", CTX_COPY, !selected);
        menu_add(v, "Paste", CTX_PASTE, false);
        menu_separator(v);
        menu_add(v, "Select All", CTX_SELECT_ALL, false);
    } else if (selected) {
        menu_separator(v);
        menu_add(v, "Copy", CTX_COPY, false);
        menu_add(v, "Copy as Markdown", CTX_TEXT_MARKDOWN, !export_can(win_tab(w)));
        menu_add(v, "Highlight", CTX_HIGHLIGHT, !export_can(win_tab(w)));
        buf_printf(search, tr("Search with %s"), engine_name(app.prof.set.engine));
        buf_putc(search, 0);
        menu_add(v, search->p, CTX_SEARCH, false);
    }
    if (v->n) {
        table_items(w, v);
        if (own)
            return;
        menu_separator(v);
        menu_add(v, "Hide Element\xE2\x80\xA6", CTX_HIDE, false);
        return;
    }
    bool marked = profile_mark_find(&app.prof, str_c(win_tab(w)->url)) >= 0;
    menu_add(v, "Back", CTX_BACK, !win_command_enabled(w, CMD_BACK, &ck));
    menu_add(v, "Forward", CTX_FORWARD, !win_command_enabled(w, CMD_FORWARD, &ck));
    menu_add(v, "Reload", CTX_RELOAD, false);
    menu_separator(v);
    menu_add(v, marked ? "Edit This Bookmark" : "Keep This Page", CTX_BOOKMARK, false);
    menu_add(v, "Save Page As\xE2\x80\xA6", CTX_SAVE_PAGE, false);
    menu_add(v, "Save Page as Markdown\xE2\x80\xA6", CTX_SAVE_MARKDOWN, !export_can(win_tab(w)));
    menu_add(v, "Copy Page as Markdown", CTX_PAGE_MARKDOWN, !export_can(win_tab(w)));
    table_items(w, v);
    menu_separator(v);
    menu_add(v, "Style This Site\xE2\x80\xA6", CTX_STYLE, own);
    menu_add(v, "Hide Element\xE2\x80\xA6", CTX_HIDE, own);
    menu_separator(v);
    menu_add(v, "View Page Source", CTX_SOURCE, false);
}

/**
 * Search the web for the start of a text in a new tab.
 * @param w (Win*)
 * @param text (Str)
 * @return (void)
 */
static void search_text(Win* w, Str text) {
    Buf u = {0};
    engine_url(app.prof.set.engine, str_sub(text, 0, 1000), &u);
    win_open(w, buf_str(&u), true, w->active + 1);
    buf_free(&u);
}

/**
 * Do what an item of the context menu says that is one of a group, if it is.
 * @param w (Win*)
 * @param item (int) a CTX_ number or 0
 * @return (void)
 */
static void context_group(Win* w, int item) {
    if (item >= CTX_SITE_PIN && item <= CTX_SITE_REMOVE)
        site_run(w, item);
    else if (item >= CTX_SPELL && item <= CTX_SPELL_LAST && win_tab(w)->page)
        spell_run(win_tab(w)->page, str_c(w->ctx[3]), item - CTX_SPELL);
    else if (item >= CTX_TEXT_MARKDOWN && item <= CTX_TABLE_JSON)
        export_run(w, (ExportJob)(EXPORT_COPY_TEXT + item - CTX_TEXT_MARKDOWN));
    else if (item == CTX_HIGHLIGHT)
        win_command(w, CMD_HIGHLIGHT);
}

/**
 * Open a link in a window of its own; other items are ignored.
 * @param from (const Tab*) where the link is
 * @param link (Str)
 * @param item (int) CTX_LINK_WINDOW or CTX_LINK_PRIVATE
 * @return (void)
 */
static void link_to_window(const Tab* from, Str link, int item) {
    Win* n = item == CTX_LINK_WINDOW ? win_new(NULL, false) : NULL;
    if (n) {
        n->space = MAX(0, from->space);
        asked_by(win_open_from(n, from, link, true, -1), from->page);
    } else if (item == CTX_LINK_PRIVATE)
        asked_by(private_window(link), from->page);
}

/**
 * Download what a page shows or links to.
 * @param w (Win*)
 * @param url (Str)
 * @return (void)
 */
static void save_linked(Win* w, Str url) {
    const Tab* t = win_tab(w);
    Str origin   = t->page ? page_origin(t->page) : S("");
    app_download_from(t->jar, url, S(""), NULL, str_starts(origin, S("https://")) ? origin : S(""),
                      S(""));
}

/**
 * Do what an item of the context menu says.
 * @param w (Win*)
 * @param item (int) a CTX_ number or 0
 * @return (void)
 */
static void context_run(Win* w, int item) {
    Str link = str_c(w->ctx[0]), img = str_c(w->ctx[1]);
    Tab* t = win_tab(w);
    switch (item) {
    case CTX_LINK_TAB:
        asked_by(win_open_from(w, t, link, false, w->active + 1), t->page);
        break;
    case CTX_LINK_PEEK: {
        Tab* p = tab_make(w, link, S(""));
        tab_follow(p, t);
        peek_show(w, asked_by(p, t->page));
        break;
    }
    case CTX_LINK_SPLIT:
        panes_join(w, asked_by(win_open_from(w, t, link, false, w->active + 1), t->page));
        break;
    case CTX_LINK_SAVE: {
        Buf b = {0};
        address_tidy(link, &b);
        save_linked(w, buf_str(&b));
        buf_free(&b);
        break;
    }
    case CTX_LINK_COPY:
        address_copy(link);
        break;
    case CTX_IMG_TAB:
        win_open_from(w, t, img, false, w->active + 1);
        break;
    case CTX_IMG_SAVE:
        save_linked(w, img);
        break;
    case CTX_IMG_COPY:
        address_copy(img);
        break;
    case CTX_CUT:
        win_edit(w, "cut");
        break;
    case CTX_COPY:
        win_edit(w, "copy");
        break;
    case CTX_PASTE:
        win_edit(w, "paste");
        break;
    case CTX_SELECT_ALL:
        win_edit(w, "selectAll");
        break;
    case CTX_SEARCH:
        search_text(w, str_trim(str_c(w->ctx[2])));
        break;
    case CTX_BACK:
        win_command(w, CMD_BACK);
        break;
    case CTX_FORWARD:
        win_command(w, CMD_FORWARD);
        break;
    case CTX_RELOAD:
        win_command(w, CMD_RELOAD);
        break;
    case CTX_BOOKMARK:
        win_command(w, CMD_BOOKMARK);
        break;
    case CTX_SAVE_PAGE:
        win_command(w, CMD_SAVE_PAGE);
        break;
    case CTX_SOURCE:
        win_command(w, CMD_SOURCE);
        break;
    case CTX_STYLE:
        win_command(w, CMD_STYLE_SITE);
        break;
    case CTX_HIDE:
        win_command(w, CMD_HIDE_ELEMENT);
        break;
    case CTX_PIP:
        player_pip_of(win_tab(w), w->ctx_video);
        break;
    default:
        if (item == CTX_LINK_WINDOW || item == CTX_LINK_PRIVATE)
            link_to_window(t, link, item);
        else
            context_group(w, item);
        break;
    }
}

static void show_context(Win* w);

/**
 * Show a context menu whose page has answered only after the button was let go, as one in another
 * process may.
 * @return (void)
 */
static void late_context(void) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w       = app.wins.p[i];
        const Tab* t = w->ctx_on && !w->closing ? win_tab(w) : NULL;
        if (!t || !page_is_far(t->page))
            continue;
        KEEP_APP;
        app_enter(w->owner);
        show_context(w);
        return;
    }
}

/**
 * Show the context menu for what h_context has kept and do what is chosen.
 * @param w (Win*)
 * @return (void)
 */
static void show_context(Win* w) {
    w->ctx_on    = false;
    w->page_down = false;
    w->buttons   = 0;
    if (!win_tab(w))
        return;
    MenuItems v = {0};
    Buf search  = {0};
    context_items(w, &v, &search);
    MenuItem more[60];
    const int nmore = ext_menu_items(w, NULL, more, ARRAY_LEN(more));
    if (nmore)
        menu_separator(&v);
    for (int i = 0; i < nmore; i++)
        vec_push(&v, more[i]);
    int item = plat_menu(w, w->ctx_x, w->ctx_y, v.p, (int)v.n);
    vec_free(&v);
    buf_free(&search);
    if (w->closing || ext_menu_run(w, item))
        return;
    Browser* b = tab_browser(win_tab(w));
    bool leads = (item >= CTX_LINK_TAB && item <= CTX_LINK_SPLIT) || item == CTX_LINK_PRIVATE ||
                 item == CTX_IMG_TAB;
    page_lead(b, leads ? win_tab(w)->page : NULL);
    context_run(w, item);
    page_lead(b, NULL);
}

/**
 * Append the file: URL of a path.
 * @param p (Str)
 * @param u (Buf*)
 * @return (void)
 */
static void path_to_url(Str p, Buf* u) {
    buf_puts(u, S("file://"));
    url_percent_encode(p, "path", u);
}

/**
 * Tell the page under a drag about it, and the others of the view that it is not on them.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param phase (int) as for page_drag
 * @param paths (const Str*)
 * @param n (int)
 * @param text (Str)
 * @return (bool) the page takes it
 */
static bool drag_pages(Win* w, f32 x, f32 y, int phase, const Str* paths, int n, Str text) {
    HitId h   = chrome_hit(w, x, y);
    Tab* over = phase == 1 ? NULL : tab_under(w, h);
    bool took = false;
    for (int l = L_PAGE; l >= L_PAGE6 && !app.in_page && !w->closing; l--) {
        Tab* t = win_shown(w, (LayerId)l);
        if (!t || !t->page)
            continue;
        MouseInfo mi = mouse_info(w, chrome_layer_rect(w, (LayerId)l), x, y, 0, 0, (Mods){0}, 0, 0);
        bool ok      = false;
        PG(ok = page_drag(t->page, &mi, t == over ? phase : 1, paths, n, text));
        took |= t == over && ok;
    }
    return took;
}

/**
 * Follow a drag over the window, or its end; true when a drop here would do something.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param paths (const Str*)
 * @param n (int)
 * @param text (Str)
 * @param left (bool)
 * @return (bool)
 */
bool win_drag_over(Win* w, f32 x, f32 y, const Str* paths, int n, Str text, bool left) {
    if (!win_tab(w))
        return false;
    x = mirror_x(w, x);
    if (left)
        reveal_leave(w);
    else
        reveal_move(w, x, y);
    chrome_layout(w);
    HitId h   = chrome_hit(w, x, y);
    bool took = drag_pages(w, x, y, left ? 1 : 0, paths, n, text);
    Buf u     = {0};
    bool url  = n == 1 || omni_classify(text, app.prof.set.engine, &u) == OMNI_URL;
    buf_free(&u);
    if (left || took || !url || !tab_under(w, h) || !panes_aim(w, x, y, .2f))
        panes_aim_off(w);
    if (left)
        return false;
    return took || n || (text.n && (h.kind != H_PAGE || url));
}

/**
 * Open what was dropped: at the place that is shown for it, in a tab, or in the page's own.
 * @param w (Win*)
 * @param url (Str)
 * @param tab (bool)
 * @param fg (bool)
 * @return (void)
 */
static void open_dropped(Win* w, Str url, bool tab, bool fg) {
    if (w->panes.at)
        panes_land(w, win_open(w, url, false, w->active + 1));
    else if (tab)
        win_open(w, url, fg, -1);
    else
        win_navigate(w, url);
}

/**
 * Drop files or text: on the page if it takes them, else open them as addresses.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param paths (const Str*)
 * @param n (int)
 * @param text (Str)
 * @return (void)
 */
void win_drop(Win* w, f32 x, f32 y, const Str* paths, int n, Str text) {
    if (!win_tab(w))
        return;
    chrome_layout(w);
    const f32 given = x;
    x               = mirror_x(w, x);
    HitId h         = chrome_hit(w, x, y);
    if (tab_under(w, h)) {
        win_drag_over(w, given, y, paths, n, text, false);
        if (drag_pages(w, x, y, 2, paths, n, text) || w->closing)
            return;
        if (h.kind == H_PAGE2)
            win_select(w, tabs_find(w, tab_under(w, h)));
    }
    bool page = h.kind == H_PAGE || h.kind == H_PAGE2, strip = !page && h.kind != H_ADDR;
    Buf u = {0};
    for (int i = 0; i < n; i++) {
        u.n = 0;
        path_to_url(paths[i], &u);
        open_dropped(w, buf_str(&u), i || strip, i == 0);
    }
    if (!n) {
        char* s    = str_dupz(text);
        OmniKind k = omni_classify(str_c(s), app.prof.set.engine, &u);
        if (k == OMNI_URL || (k == OMNI_SEARCH && !page))
            open_dropped(w, buf_str(&u), strip, true);
        free(s);
    }
    panes_aim_off(w);
    buf_free(&u);
}

static const f32 zooms[] = {.25f,  .33f, .5f,   .67f, .75f, .8f, .9f, 1, 1.1f,
                            1.25f, 1.5f, 1.75f, 2,    2.5f, 3,   4,   5};

/**
 * Set the zoom of the active tab and remember it for the site.
 * @param w (Win*)
 * @param z (f32)
 * @return (void)
 */
static void set_zoom(Win* w, f32 z) {
    Tab* t = win_tab(w);
    if (!t || !t->page || app.in_page)
        return;
    PG(page_set_zoom(t->page, z));
    if (!t->reader)
        profile_set_zoom(&app.prof, url_host_of(str_c(t->url)), z);
    win_dirty(w, DIRTY(L_PAGE));
}

/**
 * Multiply the zoom of the active tab and return it; close to 1 it becomes 1.
 * @param w (Win*)
 * @param k (f32)
 * @return (f32)
 */
f32 win_zoom_by(Win* w, f32 k) {
    Tab* t = win_tab(w);
    if (!t || !t->page)
        return 1;
    f32 z = CLAMP(page_zoom(t->page) * k, .25f, 5);
    if (fabsf(z - 1) < .04f)
        z = 1;
    set_zoom(w, z);
    return z;
}

/**
 * Panel callback: open a file, in the current tab if that is a new one.
 * @param ud (void*)
 * @param p (Str)
 * @return (void)
 */
static void open_one(void* ud, Str p) {
    Win* w = ud;
    Buf u  = {0};
    path_to_url(p, &u);
    Tab* t = win_tab(w);
    if (t && pages_is_new_tab(str_c(t->url)))
        win_navigate(w, buf_str(&u));
    else
        win_open(w, buf_str(&u), true, w->active + 1);
    buf_free(&u);
}

/**
 * Show one of our own pages, reusing a tab that already does.
 * @param w (Win*)
 * @param url (const char*)
 * @return (void)
 */
void show_page(Win* w, const char* url) {
    for (size_t i = 0; i < w->tabs.n; i++)
        if (str_starts(str_c(w->tabs.p[i]->url), str_c(url))) {
            bool shown = tab_awake(w->tabs.p[i]);
            win_select(w, (int)i);
            Tab* t = win_tab(w);
            if (shown && t->page && !app.in_page && !pages_live(str_c(url)))
                PG(page_reload(t->page, false));
            return;
        }
    Tab* t = win_tab(w);
    if (t && pages_is_new_tab(str_c(t->url)) && !t->addr_dirty)
        win_navigate(w, str_c(url));
    else
        win_open(w, str_c(url), true, w->active + 1);
}

/**
 * Tell whether a URL is http(s) or file, so that it has a source and can be bookmarked.
 * @param u (Str)
 * @return (bool)
 */
bool is_web_url(Str u) { return url_of_web(u) || str_starts(u, S("file://")); }

/**
 * Tell whether a CMD_ can be run even when no window is open.
 * @param cmd (int)
 * @return (bool)
 */
static bool runs_anywhere(int cmd) {
    static const int always[] = {
        CMD_NEW_TAB,     CMD_NEW_WINDOW,    CMD_ABOUT,     CMD_QUIT,          CMD_SETTINGS,
        CMD_HISTORY,     CMD_BOOKMARKS,     CMD_DOWNLOADS, CMD_CLEAR_HISTORY, CMD_OPEN_FILE,
        CMD_LOCATION,    CMD_BOOKMARKS_BAR, CMD_SIDEBAR,   CMD_SIDEBAR_MODE,  CMD_THEME_AUTO,
        CMD_THEME_LIGHT, CMD_THEME_DARK,    CMD_IMPORT,    CMD_COMPACT,       CMD_WELCOME,
        CMD_NEW_PRIVATE, CMD_PASSWORDS,     CMD_PRIVACY,   CMD_CREDITS,       CMD_CRASHES,
        CMD_SHORTCUTS,   CMD_QUICK,         CMD_LINKS,     CMD_EXTENSIONS,    CMD_PASSKEYS,
        CMD_SEARCHES,    CMD_SPELLING,      CMD_AUTOFILL,  CMD_BAR,           CMD_LIVE,
        CMD_ARCHIVE,     CMD_BACKUPS,       CMD_DEV_SERVE, CMD_SYNC,          CMD_AGENTS,
        CMD_PHONE};
    for (size_t i = 0; i < ARRAY_LEN(always); i++)
        if (cmd == always[i])
            return true;
    return cmd >= CMD_MARK_0;
}

/**
 * Tell whether the menu item of a command has a check mark.
 * @param w (Win*) or NULL
 * @param cmd (int)
 * @return (bool)
 */
static bool is_checked(Win* w, int cmd) {
    const Settings* set = &app.prof.set;
    Tab* t              = win_base(w);
    switch (cmd) {
    case CMD_BOOKMARKS_BAR:
        return set->bookmarks_bar && !set->sidebar;
    case CMD_SIDEBAR:
        return set->sidebar && !set->side_hidden;
    case CMD_SIDEBAR_MODE:
        return set->sidebar;
    case CMD_COMPACT:
        return set->compact;
    case CMD_SPELLING:
        return set->spelling;
    case CMD_PIN:
        return t && t->pinned && !t->fav;
    case CMD_FAV:
        return t && t->fav;
    case CMD_BLOCK_SITE:
        return t && block_on(str_c(t->url));
    case CMD_FOLLOW_SITE:
        return t && follow_barred(t);
    case CMD_READER:
        return w && win_tab(w) && win_tab(w)->reader;
    default:
        return false;
    }
}

/**
 * Tell whether a picture, a link, the search of a page or tools for it can be had, if the
 * command is about that.
 * @param t (const Tab*)
 * @param cmd (int)
 * @return (bool)
 */
static bool goes_out(const Tab* t, int cmd) {
    return cmd == CMD_PICTURE                         ? picture_can(t)
           : cmd == CMD_SHARE                         ? share_can(t)
           : cmd == CMD_PHONE_SEND                    ? phones_can_send(t)
           : cmd == CMD_SEARCH_ADD                    ? searches_offered(t)
           : cmd == CMD_INSPECT || cmd == CMD_CONSOLE ? t->page && dev_can(t)
                                                      : true;
}

/**
 * Tell whether a command makes sense for the page of a tab, if it is about that.
 * @param w (Win*)
 * @param t (const Tab*)
 * @param cmd (int)
 * @return (bool)
 */
static bool fits_page(Win* w, const Tab* t, int cmd) {
    switch (cmd) {
    case CMD_SITE:
        return !pages_is_new_tab(tab_url(t));
    case CMD_QUICK_KEEP:
        return w->quick;
    case CMD_BLOCK_SITE:
        return app.prof.set.block && str_starts(str_c(t->url), S("http"));
    case CMD_FOLLOW_SITE:
        return app.prof.set.no_follow && str_starts(str_c(t->url), S("http"));
    case CMD_READER:
        return t->reader || (t->page && is_web_url(str_c(t->url)) && !page_pdf(t->page, NULL));
    case CMD_PRINT:
        return t->page && !pages_is_new_tab(tab_url(t));
    case CMD_FILL_PASSWORD:
    case CMD_CODE_FROM_PAGE:
        return t->page && !t->reader && str_starts(str_c(t->url), S("http"));
    case CMD_SOURCE:
        return is_web_url(str_c(t->url)) && !(t->page && page_pdf(t->page, NULL));
    case CMD_COPY_URL:
    case CMD_BOOKMARK:
    case CMD_SAVE_PAGE:
        return is_web_url(str_c(t->url));
    default:
        return panes_fit(w, cmd) && goes_out(t, cmd) && more_fits(w, t, cmd);
    }
}

/**
 * Tell whether a command that is about the place of a tab makes sense for one that is a favorite,
 * or for one that is none.
 * @param t (const Tab*) in the list of its window
 * @param cmd (int)
 * @return (bool)
 */
static bool fits_kind(const Tab* t, int cmd) {
    if (cmd == CMD_FAV)
        return t->fav || fav_can(t);
    return !t->fav || (cmd != CMD_PIN && cmd != CMD_MOVE_TAB_WINDOW && cmd != CMD_FOLDER_TAB &&
                       cmd != CMD_FOLDER_MOVE && cmd != CMD_TAB_RENAME);
}

/**
 * Tell whether there is something to stop: a tab that loads, or a page that waits for a tool.
 * @param t (const Tab*)
 * @return (bool)
 */
static bool can_stop(const Tab* t) { return t->loading || dev_stands(t); }

/**
 * Tell whether a command makes sense for a tab and what its window shows.
 * @param w (Win*)
 * @param t (const Tab*)
 * @param cmd (int)
 * @return (bool)
 */
static bool fits_tab(Win* w, const Tab* t, int cmd) {
    switch (cmd) {
    case CMD_BACK:
    case CMD_FORWARD:
        return t->page && page_can_go(tab_web_page(t), cmd == CMD_BACK ? -1 : 1);
    case CMD_STOP:
        return can_stop(t);
    case CMD_STOP_RECORDING:
        return permit_in_use(t) != 0;
    case CMD_FIND_NEXT:
    case CMD_FIND_PREV:
        return w->find.text.n > 0;
    case CMD_NEXT_TAB:
    case CMD_PREV_TAB:
    case CMD_MOVE_TAB_WINDOW:
        return (int)w->tabs.n > split_count(win_base(w));
    case CMD_TIDY:
        w->tidy_t = 0;
        return tidy_count(w) > 0;
    case CMD_SLEEP_OTHERS:
        return sleep_has_others(w);
    case CMD_PEEK_OPEN:
        return w->peek != NULL;
    case CMD_SPACE_NEXT:
    case CMD_SPACE_PREV:
        return space_count() > 1;
    case CMD_FOLDER_NEW:
    case CMD_FOLDER_TAB:
    case CMD_FOLDER_MOVE:
    case CMD_FOLDER_OUT:
    case CMD_FOLDERS_OPEN:
    case CMD_FOLDERS_SHUT:
        return folder_can(w, cmd);
    case CMD_STYLE_SITE:
    case CMD_HIDE_ELEMENT:
        return boost_can(t);
    default:
        return fits_page(w, t, cmd);
    }
}

/**
 * Tell whether a CMD_ can be run now; *checked tells its check mark.
 * @param w (Win*)
 * @param cmd (int)
 * @param checked (bool*)
 * @return (bool)
 */
bool win_command_enabled(Win* w, int cmd, bool* checked) {
    if (w && w->quick && !quick_fits(cmd))
        w = NULL;
    *checked = fullpage_checked(w, cmd, is_checked(w, cmd));
    if (cmd == CMD_BOOKMARKS_BAR || cmd == CMD_COMPACT)
        return app.prof.set.sidebar == (cmd == CMD_COMPACT);
    if ((cmd == CMD_SPACE_NEW || cmd == CMD_CLEAR_SPACE) && app.prof.incognito)
        return false;
    if (w && w->cover && !locks_allow(cmd))
        return false;
    if (cmd == CMD_LOCK_SPACE)
        return w && (size_t)w->space < app.prof.set.spaces.n &&
               app.prof.set.spaces.p[w->space].lock;
    if (cmd == CMD_REOPEN)
        return archive_all()->n > 0;
    if (cmd == CMD_UPDATE || runs_anywhere(cmd))
        return cmd != CMD_UPDATE || update_ready();
    if (until_can(w, cmd))
        return true;
    Tab* t = w ? bar_tab(w) : NULL;
    return t && fits_kind(win_base(w), cmd) && fits_tab(w, t, cmd);
}

/**
 * Get the URL of the page a tab shows; empty when t is NULL.
 * @param t (const Tab*)
 * @return (Str)
 */
static Str shown_url(const Tab* t) { return t ? str_c(t->url) : S(""); }

/**
 * Make a name for a file from the title of a page.
 * @param title (Str)
 * @param ext (const char*) with the dot
 * @param out (Buf*) ends with a zero byte
 * @return (void)
 */
void win_file_name(Str title, const char* ext, Buf* out) {
    for (size_t i = 0; i < MIN(title.n, (size_t)120); i++)
        buf_putc(out, title.p[i] == '/' || title.p[i] == ':' ? '-' : title.p[i]);
    if (!out->n)
        buf_puts(out, tr_text(S("page")));
    buf_puts(out, str_c(ext));
    buf_putc(out, 0);
}

/**
 * Make a file name of the title of a tab, which may be that of a PDF file.
 * @param t (const Tab*)
 * @param ext (const char*)
 * @param out (Buf*) empty; gets a NUL that counts
 * @return (void)
 */
void win_page_name(const Tab* t, const char* ext, Buf* out) {
    const Str title  = str_c(t->title);
    const bool named = title.n >= 4 && str_ieq(str_sub(title, title.n - 4, title.n), S(".pdf"));
    win_file_name(named ? str_sub(title, 0, title.n - 4) : title, ext, out);
}

/**
 * Ask where to save the page of a tab and download it there.
 * @param w (Win*)
 * @param t (Tab*)
 * @return (void)
 */
static void save_page(Win* w, Tab* t) {
    Buf name = {0}, path = {0}, file = {0};
    const bool pdf = t->page && page_pdf(t->page, &file);
    win_page_name(t, pdf ? ".pdf" : ".html", &name);
    if (plat_save_panel(w, name.p, &path)) {
        buf_putc(&path, 0);
        if (!pdf)
            app_download(t->jar, str_c(t->url), S(""), path.p);
        else if (!file_write(path.p, buf_str(&file)))
            win_toast(w, "The file could not be saved", 0);
    }
    buf_free(&file);
    buf_free(&name);
    buf_free(&path);
}

/**
 * Open the find bar with the selected text of the page, if there is some, and find it.
 * @param w (Win*)
 * @param p (Page*)
 * @return (void)
 */
static void find_selection(Win* w, Page* p) {
    Buf b = {0};
    page_eval(p, S("'=' + getSelection()"), &b);
    const Str s = str_trim(str_sub(buf_str(&b), 1, b.n));
    if (s.n && s.n < 500 && b.p[0] == '=') {
        field_set(&w->find, s, false);
        w->find_open = true;
        find_run(w, true);
    }
    buf_free(&b);
}

/**
 * Go to the next zoom level above or below the present one.
 * @param w (Win*)
 * @param p (Page*)
 * @param in (bool)
 * @return (void)
 */
static void zoom_step(Win* w, Page* p, bool in) {
    f32 z    = page_zoom(p);
    size_t i = in ? 0 : ARRAY_LEN(zooms) - 1;
    if (in)
        while (i + 1 < ARRAY_LEN(zooms) && zooms[i] <= z + .005f)
            i++;
    else
        while (i && zooms[i] >= z - .005f)
            i--;
    set_zoom(w, zooms[i]);
}

/**
 * Forget where the open and the sleeping tabs were before, which the session file tells too.
 * @return (void)
 */
static void trails_clear(void) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        for (size_t k = 0; k <= w->tabs.n; k++) {
            const Tab* t = k < w->tabs.n ? w->tabs.p[k] : w->peek;
            if (t && t->page)
                page_trail_erase(t->page);
            if (t && t->memo)
                page_state_trail_erase(t->memo);
        }
        win_dirty(w, DIRTY_UI);
    }
    app_save_session();
}

/**
 * Ask, then have history, closed tabs, backups, cookies, site data and cached files erased.
 * @param w (Win*)
 * @return (void)
 */
static void clear_history(Win* w) {
    if (!plat_dialog(w, 1, "Clear all history?",
                     S("The lists of pages you visited and of downloads, site icons, the archive "
                       "of closed tabs, copies of earlier sessions, cookies, site data and cached "
                       "files will be erased. Pages that are open load again, but not where you "
                       "have typed something. Downloaded files, bookmarks and extensions stay. "
                       "This cannot be undone."),
                     S(""), NULL, NULL))
        return;
    app.erase_due = true;
    plat_wake();
}

/**
 * Erase all that clear_history has asked about; never while a page is on the stack.
 * @return (void)
 */
static void erase_history(void) {
    app.erase_due = false;
    pages_let_go(-1, S(""));
    profile_clear_history(&app.prof);
    pages_history_erased();
    archive_clear();
    backup_erase();
    live_forget();
    agents_forget();
    jars_clear();
    trails_clear();
    pages_downloads_erase();
    used_clear();
    plat_marks_changed();
    pages_show_again();
}

/**
 * Move the active tab to a window of its own; the live page moves along and nothing reloads.
 * @param w (Win*)
 * @return (void)
 */
static void tab_to_window(Win* w) {
    if (win_base(w)->fav)
        return;
    if (same_window(w, NULL)) {
        same_to_window(w, split_head(win_base(w)));
        return;
    }
    if (!w->tabs.n || (int)w->tabs.n == split_count(win_base(w)))
        return;
    if (w->peek)
        peek_close(w);
    Tab* t = win_base(w);
    if (!t || t->fav)
        return;
    win_step_off(w, true);
    if (t->win != w || w->closing)
        return;
    t          = split_head(t);
    w->drag.on = false;
    panes_aim_off(w);
    Tab* now = win_behind(w);
    if (split_head(now) == t)
        return;
    folder_leave(t);
    split_scatter(w, t);
    vec_remove(&w->tabs, (size_t)tabs_find(w, t));
    w->active = tabs_find(w, now);
    Rect f;
    bool have = plat_window_frame(w, &f);
    if (have) {
        f.x += 30;
        f.y -= 30;
    }
    Win* n = win_new(have ? &f : NULL, false);
    for (int i = 0; i < split_count(t); i++)
        split_tab(t, i)->win = n;
    n->space = t->space;
    vec_push(&n->tabs, t);
    split_gather(n);
    n->active = tabs_find(n, t);
    favs_fit();
    chrome_layout(n);
    chrome_settle(n);
    plat_backdrop(n);
    win_select(n, tabs_find(n, t));
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}

/**
 * Close what has the input: a preview, one page of a view, or a tab.
 * @param w (Win*)
 * @return (void)
 */
static void close_shown(Win* w) {
    Tab* t = win_base(w);
    if (!w->peek && t->split && !t->pinned)
        pane_close(t);
    else
        close_or_sleep(w, w->active);
}

/**
 * Go to the space or the tab that a command names by its number; false when cmd is none.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool)
 */
static bool number_command(Win* w, int cmd) {
    if (cmd >= CMD_SPACE_1 && cmd <= CMD_SPACE_9) {
        space_glide(w, cmd - CMD_SPACE_1);
        return true;
    }
    if (cmd < CMD_TAB_1 || cmd > CMD_TAB_9)
        return false;
    int k = cmd == CMD_TAB_9 ? favs_count(w, true) + tabs_count(w, true) + tabs_count(w, false) - 1
                             : cmd - CMD_TAB_1;
    while (cmd == CMD_TAB_9 && k > 0 && tabs_nth(w, k) < 0)
        k--;
    win_select(w, tabs_nth(w, k));
    return true;
}

/**
 * Run a command about windows and tabs; false when cmd is none.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool)
 */
static bool tab_command(Win* w, int cmd) {
    bool ck;
    switch (cmd) {
    case CMD_NEW_TAB:
        ck = w->tabs.n && (app.prof.set.sidebar || app_home()->prof.set.keys == KEYS_SIDEBAR);
        if (ck && !w->peek && pages_is_new_tab(tab_url(win_base(w))))
            win_command(w, CMD_LOCATION);
        else if (ck)
            bar_open(w, BAR_NEW_TAB);
        else
            win_open(w, S(""), true, -1);
        return true;
    case CMD_NEW_WINDOW:
        win_new(NULL, true);
        return true;
    case CMD_CLOSE_TAB:
        close_shown(w);
        return true;
    case CMD_CLOSE_WINDOW:
        if (win_may_end(w))
            plat_window_close(w);
        return true;
    case CMD_REOPEN:
        reopen_tab(w, true, false);
        return true;
    case CMD_NEXT_TAB:
        win_select(w, tabs_step(w, 1));
        return true;
    case CMD_PREV_TAB:
        win_select(w, tabs_step(w, -1));
        return true;
    case CMD_DUP_TAB:
        win_open_from(w, win_tab(w), shown_url(win_tab(w)), true, w->active + 1);
        return true;
    case CMD_MOVE_TAB_WINDOW:
        tab_to_window(w);
        return true;
    case CMD_PIP:
        player_toggle_pip(w);
        return true;
    default:
        return number_command(w, cmd);
    }
}

/**
 * Run a command that acts on a live page; false when cmd is none.
 * @param w (Win*)
 * @param p (Page*)
 * @param cmd (int)
 * @return (bool)
 */
static bool page_command(Win* w, Page* p, int cmd) {
    Tab* t = win_tab(w);
    int d  = cmd == CMD_BACK ? -1 : 1;
    switch (cmd) {
    case CMD_RELOAD:
    case CMD_RELOAD_HARD:
        t->loading  = true;
        t->t_load   = now_ms();
        t->progress = 0;
        PG(page_reload(p, cmd == CMD_RELOAD_HARD));
        win_dirty(w, DIRTY(L_CHROME));
        return true;
    case CMD_STOP:
        PG(page_stop(p));
        h_loading(t, false, 1);
        return true;
    case CMD_BACK:
    case CMD_FORWARD:
        if (page_can_go(p, d)) {
            PG(page_go(p, d));
            win_dirty(w, DIRTY_UI);
        }
        return true;
    case CMD_FIND_SELECTION:
        find_selection(w, p);
        return true;
    case CMD_ZOOM_IN:
    case CMD_ZOOM_OUT:
        zoom_step(w, p, cmd == CMD_ZOOM_IN);
        return true;
    default:
        return boost_command(w, cmd);
    }
}

/**
 * Run a command of the find bar or the address field; false when cmd is none.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool)
 */
static bool bar_command(Win* w, int cmd) {
    switch (cmd) {
    case CMD_LOCATION:
        w->bar = BAR_EDIT;
        win_focus(w, FOCUS_ADDR);
        win_edit(w, "selectAll");
        return true;
    case CMD_FIND:
        if (inspect_seek(w))
            return true;
        w->find_open = true;
        win_focus(w, FOCUS_FIND);
        field_select(&w->find, 0, (u32)w->find.text.n);
        if (w->find.text.n)
            find_run(w, true);
        return true;
    case CMD_FIND_NEXT:
    case CMD_FIND_PREV:
        if (w->find.text.n) {
            w->find_open = true;
            find_run(w, cmd == CMD_FIND_NEXT);
        }
        return true;
    default:
        return palette_command(w, cmd);
    }
}

/**
 * Open the view-source page of a tab in a new one, if the tab shows a page of the web.
 * @param w (Win*)
 * @param t (Tab*)
 * @return (void)
 */
static void show_source(Win* w, Tab* t) {
    if (!is_web_url(shown_url(t)))
        return;
    Buf u = {0};
    buf_puts(&u, S("view-source:"));
    buf_puts(&u, shown_url(t));
    win_open_from(w, t, buf_str(&u), true, w->active + 1);
    buf_free(&u);
}

/**
 * Go to the page, history entry or bookmark that a menu command stands for, or stop recording.
 * @param w (Win*)
 * @param cmd (int)
 * @return (void)
 */
static void place_command(Win* w, int cmd) {
    static const struct {
        int cmd;
        const char* url;
    } pages[] = {{CMD_SETTINGS, "about:settings"}, {CMD_IMPORT, "about:import"},
                 {CMD_LINKS, "about:links"},       {CMD_PASSWORDS, "about:passwords"},
                 {CMD_PASSKEYS, "about:passkeys"}, {CMD_PERMISSIONS, "about:permissions"},
                 {CMD_AUTOFILL, "about:autofill"}, {CMD_EXTENSIONS, "about:extensions"},
                 {CMD_SEARCHES, "about:searches"}, {CMD_SYNC, "about:sync"},
                 {CMD_AGENTS, "about:agents"},     {CMD_PHONE, "about:phone"}};

    if (live_run(w, cmd))
        return;
    for (size_t i = 0; i < ARRAY_LEN(pages); i++)
        if (cmd == pages[i].cmd) {
            show_page(w, pages[i].url);
            return;
        }
    if (cmd == CMD_FILL_PASSWORD)
        login_seek(w);
    else if (cmd == CMD_CODE_FROM_PAGE)
        code_from_page(w);
    else if (cmd == CMD_STOP_RECORDING)
        permit_stop(win_tab(w));
    else if (cmd == CMD_SPELLING)
        spell_switch(!app.prof.set.spelling);
    else if (cmd == CMD_EXPORT_MARKS)
        marks_save_as(w);
    else if (cmd == CMD_SEARCH_ADD)
        searches_add_page(w);
    else if (cmd == CMD_PICTURE)
        picture_open(w);
    else if (cmd == CMD_SHARE)
        share_page(w);
    else if (cmd == CMD_PHONE_SEND)
        phones_send(w);
    else if (cmd >= CMD_HIST_0) {
        size_t k = (size_t)(cmd - CMD_HIST_0);
        if (k < app.prof.hist.n)
            win_navigate(w, str_c(app.prof.hist.p[k]->url));
    } else if (cmd >= CMD_MARK_0) {
        size_t k = (size_t)(cmd - CMD_MARK_0);
        if (k < app.prof.marks.n && !mark_is_folder(&app.prof.marks.p[k]))
            win_navigate(w, str_c(app.prof.marks.p[k].url));
    }
}

/**
 * Return the window that a command still has to run in, or NULL; run it while no window is open or
 * when it belongs to windows of the other kind.
 * @param w (Win*) or NULL
 * @param cmd (int)
 * @return (Win*)
 */
static Win* window_for(Win* w, int cmd) {
    bool ck;
    if (print_give_way(w, cmd) || private_elsewhere(cmd) || quick_command(w, cmd))
        return NULL;
    if (w) {
        swipe_finish(w);
        bool shut = !w->closing && ext_popup_close(w) && cmd == CMD_CLOSE_TAB;
        return w->closing || shut || locks_refuse(w, cmd) ? NULL : w;
    }
    if (cmd == CMD_QUIT)
        plat_quit();
    else if (cmd == CMD_ABOUT)
        plat_about();
    else if (win_command_enabled(NULL, cmd, &ck)) {
        w = win_new(NULL, cmd != CMD_REOPEN);
        return cmd == CMD_NEW_TAB || cmd == CMD_NEW_WINDOW || cmd == CMD_LOCATION ? NULL : w;
    }
    return NULL;
}

/**
 * Show or hide the sidebar, or move the tabs from the side to the top and back, in all windows.
 * @param mode (bool) where the tabs are, not whether they show
 * @return (void)
 */
static void switch_sidebar(bool mode) {
    Settings* set = &app.prof.set;
    if (mode || !set->sidebar)
        set->sidebar = !set->sidebar;
    else
        set->side_hidden = !set->side_hidden;
    if (!set->sidebar || mode)
        set->side_hidden = false;
    profile_save_settings(&app.prof);
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w        = app.wins.p[i];
        w->tab_scroll = 0;
        if (w->focus == FOCUS_FOLDER)
            win_focus(w, FOCUS_PAGE);
        w->show_active = true;
        w->side_away   = set->sidebar && !set->side_hidden && !mode ? 1 - w->side_a : 0;
        w->chrome_away = mode;
        w->side_a      = !w->bare.on;
        w->side_open   = false;
        w->side_close = w->side_due = 0;
        if (w->focus == FOCUS_CHROME && set->side_hidden)
            win_focus(w, FOCUS_PAGE);
        chrome_layout(w);
        chrome_settle(w);
        win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    }
    start_changed(NULL);
}

/**
 * Switch between low and normal rows in the sidebar; the tabs glide to their new places.
 * @return (void)
 */
static void switch_density(void) {
    app.prof.set.compact = !app.prof.set.compact;
    profile_save_settings(&app.prof);
    for (size_t i = 0; i < app.wins.n; i++) {
        app.wins.p[i]->show_active = true;
        win_dirty(app.wins.p[i], DIRTY_UI);
    }
}

/**
 * Turn blocking on or off for the site of the active page and load it again.
 * @param w (Win*)
 * @return (void)
 */
static void switch_blocking(Win* w) {
    Str url = tab_url(win_tab(w));
    bool on = block_on(url);
    block_set_site(url, !on);
    win_tab(w)->blocked = 0;
    if (w->focus != FOCUS_SITE)
        win_toast(w, on ? "Ads and trackers allowed on this site" : "Blocking on for this site", 0);
    win_command(w, CMD_RELOAD);
}

/**
 * Carry out a command about spaces or favorites that can be run now.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another command
 */
static bool space_command(Win* w, int cmd) {
    Tab* t = win_base(w);
    int n  = space_count();
    switch (cmd) {
    case CMD_FAV:
        if (t->fav)
            fav_remove(t);
        else
            fav_add(t, INT_MAX);
        return true;
    case CMD_CLEAR_SPACE:
        space_clear(w, w->space);
        return true;
    case CMD_LOCK_SPACE:
        locks_toggle(w);
        return true;
    case CMD_SPACE_NEW:
        space_new(w);
        return true;
    case CMD_SPACE_NEXT:
    case CMD_SPACE_PREV:
        space_glide(w, (w->space + (cmd == CMD_SPACE_NEXT ? 1 : n - 1)) % n);
        return true;
    default:
        return false;
    }
}

/**
 * Show one of the pages about the application, or restart into a new version of it.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another command
 */
static bool about_command(Win* w, int cmd) {
    static const struct {
        int cmd;
        const char* url;
    } shows[] = {{CMD_WELCOME, "about:welcome"},
                 {CMD_PRIVACY, "about:privacy"},
                 {CMD_CREDITS, "about:credits"},
                 {CMD_CRASHES, "about:crashes"}};

    for (size_t i = 0; i < ARRAY_LEN(shows); i++)
        if (cmd == shows[i].cmd)
            show_page(w, shows[i].url);
    if (cmd == CMD_UPDATE)
        update_restart();
    return cmd == CMD_UPDATE || cmd == CMD_WELCOME || cmd == CMD_PRIVACY || cmd == CMD_CREDITS ||
           cmd == CMD_CRASHES;
}

/**
 * Keep third parties apart on the site of the active page, or no longer, and load it again.
 * @param w (Win*)
 * @return (void)
 */
static void switch_follow(Win* w) {
    bool on = follow_barred(win_tab(w));
    follow_set_site(win_tab(w), !on);
    if (w->focus != FOCUS_SITE)
        win_toast(w,
                  on ? "Cross-site tracking allowed on this site"
                     : "Cross-site tracking prevented on this site",
                  0);
    win_command(w, CMD_RELOAD);
}

/**
 * Carry out a command about the site of the active page.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another command
 */
static bool site_command(Win* w, int cmd) {
    if (cmd == CMD_SITE)
        site_open(w, H_NONE);
    else if (cmd == CMD_BLOCK_SITE)
        switch_blocking(w);
    else if (cmd == CMD_FOLLOW_SITE)
        switch_follow(w);
    else
        return false;
    return true;
}

/**
 * Run a command about developer tools.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is about something else
 */
static bool tools_command(Win* w, int cmd) {
    if (cmd == CMD_STOP)
        return dev_give_up();
    if (cmd == CMD_DEV_SERVE)
        dev_offer(w);
    else if (cmd == CMD_INSPECT || cmd == CMD_CONSOLE)
        inspect_open(w, cmd == CMD_CONSOLE ? INSPECT_CONSOLE : -1);
    else
        return false;
    return true;
}

/**
 * Carry out a command about the sidebar, spaces, panes, the appearance or the keyboard.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another command
 */
static bool view_command(Win* w, int cmd) {
    bool ck;
    if (fullpage_command(w, cmd))
        return true;
    if (!win_tab(w) || !win_command_enabled(w, cmd, &ck))
        return false;
    switch (cmd) {
    case CMD_SIDEBAR:
    case CMD_SIDEBAR_MODE:
        if (win_phone(w))
            phone_drawer(w, !w->side_open);
        else
            switch_sidebar(cmd == CMD_SIDEBAR_MODE);
        return true;
    case CMD_COMPACT:
        switch_density();
        return true;
    case CMD_PIN:
        tab_pin(win_base(w), !win_base(w)->pinned);
        return true;
    case CMD_TIDY:
        win_tidy(w);
        return true;
    case CMD_SLEEP_OTHERS:
        sleep_others(w);
        return true;
    case CMD_COPY_URL:
        address_copy(str_c(win_tab(w)->url));
        win_toast(w, "Address copied", 0);
        return true;
    case CMD_PEEK_OPEN:
        peek_expand(w, false);
        return true;
    case CMD_THEME_AUTO:
    case CMD_THEME_LIGHT:
    case CMD_THEME_DARK:
        app.prof.set.theme = (u8)(THEME_AUTO + cmd - CMD_THEME_AUTO);
        plat_apply_theme(app.prof.set.theme);
        profile_save_settings(&app.prof);
        return true;
    default:
        return space_command(w, cmd) || panes_command(w, cmd) || site_command(w, cmd) ||
               tools_command(w, cmd) || about_command(w, cmd) || folder_run(w, cmd) ||
               until_run(w, cmd) || more_command(w, cmd);
    }
}

/**
 * Run a CMD_; with w NULL, one that needs a window opens it.
 * @param w (Win*)
 * @param cmd (int)
 * @return (void)
 */
void win_command(Win* w, int cmd) {
    w = window_for(w, cmd);
    if (!w || print_command(w, cmd) || pick_command(w, cmd))
        return;
    same_command(w, cmd);
    Tab* t  = win_tab(w);
    Page* p = t && !app.in_page ? t->page : NULL;
    if (tab_command(w, cmd) || bar_command(w, cmd) || (p && page_command(w, p, cmd)) ||
        view_command(w, cmd))
        return;
    switch (cmd) {
    case CMD_OPEN_FILE:
        plat_open_panel(w, true, false, S(""), open_one, w);
        break;
    case CMD_SAVE_PAGE:
        save_page(w, t);
        break;
    case CMD_HOME:
        win_navigate(w, S("about:newtab"));
        break;
    case CMD_ZOOM_RESET:
        set_zoom(w, 1);
        break;
    case CMD_BOOKMARK:
        keep_toggle(w, t);
        break;
    case CMD_BOOKMARKS_BAR:
        app.prof.set.bookmarks_bar = !app.prof.set.bookmarks_bar;
        profile_save_settings(&app.prof);
        marks_changed();
        break;
    case CMD_BOOKMARKS:
        show_page(w, "about:bookmarks");
        break;
    case CMD_HISTORY:
        show_page(w, "about:history");
        break;
    case CMD_CLEAR_HISTORY:
        clear_history(w);
        break;
    case CMD_DOWNLOADS:
        show_page(w, "about:downloads");
        break;
    case CMD_SOURCE:
        show_source(w, t);
        break;
    case CMD_ABOUT:
        plat_about();
        break;
    case CMD_FULLSCREEN:
        plat_fullscreen(w);
        break;
    case CMD_QUIT:
        plat_quit();
        break;
    default:
        place_command(w, cmd);
    }
}

#define TIP_MS 700
#define BLINK_MS 530
#define DRAG_EDGE 24.f

/**
 * Tell whether the page on a layer has not been given the size of its place.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (bool)
 */
static bool unfit(Win* w, LayerId l) {
    Tab* t = win_shown(w, l);
    if (!t || !t->page || app.in_page)
        return false;
    if (rect_empty(chrome_layer_rect(w, l)))
        return false;
    int pw, ph;
    f32 dpr;
    page_size(t, &pw, &ph, &dpr);
    return t->pw != pw || t->ph != ph || t->pdpr != dpr;
}

static const LayerId page_layers[] = {L_PAGE, L_PAGE2, L_PAGE3, L_PAGE4, L_PAGE5, L_PAGE6};

/**
 * Tell whether a window shows a spinner.
 * @param w (const Win*)
 * @return (bool)
 */
static bool spins(const Win* w) {
    if (w->peek && tab_spins(w->peek))
        return true;
    for (size_t i = 0; i < w->tabs.n; i++)
        if (tab_spins(w->tabs.p[i]))
            return true;
    return false;
}

/**
 * Tell whether a window has something to draw or animate.
 * @param w (Win*)
 * @return (bool)
 */
bool win_has_news(Win* w) {
    Tab* t = win_tab(w);
    if (!t)
        return false;
    if (w->dirty || w->last_anim > 0)
        return true;
    for (size_t i = 0; i < ARRAY_LEN(page_layers); i++) {
        Tab* s = win_shown(w, page_layers[i]);
        if (s && s->page && !app.in_page &&
            (tab_needs_paint(s) || tab_video_news(s) || unfit(w, page_layers[i])))
            return true;
    }
    return w->spun || spins(w);
}

/**
 * Tell whether pictures of a page in a window come without a word, for whoever looks at each beat.
 * @param w (Win*)
 * @return (bool)
 */
bool win_follows(Win* w) {
    bool any = false;
    for (size_t i = 0; i < ARRAY_LEN(page_layers) && win_tab(w); i++) {
        Tab* s = win_shown(w, page_layers[i]);
        any |= s && s->page && page_streams(s->page);
    }
    return any;
}

/**
 * Tell whether the display of a window is to go on calling.
 * @param w (Win*)
 * @return (bool)
 */
bool win_wants_frame(Win* w) { return win_follows(w) || win_has_news(w); }

/**
 * Tell whether all pages in sight have processes of their own, so that a frame changes nothing in
 * this one.
 * @param w (Win*)
 * @return (bool)
 */
bool win_all_far(Win* w) {
    for (size_t i = 0; i < ARRAY_LEN(page_layers); i++) {
        const Tab* s = win_shown(w, page_layers[i]);
        if (s && s->page && !page_is_far(s->page))
            return false;
    }
    return true;
}

/**
 * Scroll the list while a row is dragged near its upper or lower end, faster the nearer it is.
 * @param w (Win*)
 * @param now (f64)
 * @return (bool) true while it scrolls
 */
static bool drag_scroll(Win* w, f64 now) {
    Rect l   = w->g.list;
    f32 dt   = (f32)CLAMP(now - w->drag.scroll_t, 0, 32);
    bool tab = w->drag.on && w->drag.moved && w->drag.x < w->g.side.w;
    f32 y    = tab ? w->drag.y : w->folders.drag_y;
    f32 up = y - l.y - DRAG_EDGE, low = y - l.y - l.h + DRAG_EDGE;
    w->drag.scroll_t = now;
    if (!win_side(w) || !(tab || w->folders.moved) || (up >= 0 && low <= 0))
        return false;
    f32 was = w->tab_scroll;
    scroll_list(w, CLAMP(up < 0 ? up : low, -DRAG_EDGE, DRAG_EDGE) * dt * .02f);
    return w->tab_scroll != was;
}

/**
 * Give the pages on show the size of their places, but for those that wait for a divider.
 * @param w (Win*)
 * @param now (f64)
 * @return (void)
 */
static void fit_pages(Win* w, f64 now) {
    for (size_t i = 0; i < ARRAY_LEN(page_layers); i++) {
        Tab* t = win_shown(w, page_layers[i]);
        if (unfit(w, page_layers[i]) && !panes_wait(w, t, now)) {
            tab_fit(t);
            w->dirty |= DIRTY(page_layers[i]);
        }
    }
}

/**
 * Advance animations and layout to the time now, in ms, before a frame is painted.
 * @param w (Win*)
 * @param now (f64)
 * @return (void)
 */
void win_frame(Win* w, f64 now) {
    Tab* t = win_tab(w);
    if (!t)
        return;
    Rect r[L__N];
    for (int i = 0; i < L__N; i++)
        r[i] = chrome_layer_rect(w, (LayerId)i);
    chrome_layout(w);
    boost_frame(w);
    picture_frame(w);
    dev_overlay_frame(w);
    inspect_frame(w);
    if (login_mode(w) || login_offer(w) || fill_offer(w))
        login_frame(w);
    if (!win_tab(w))
        return;
    bool scrolls = drag_scroll(w, now);
    const f32 dt = motion_dt(w, now);
    f32 side = w->side_a, card = w->site.h;
    chrome_animate(w, now);
    bool slides = side > 0 && w->side_a > 0;
    if (w->side_a != side || w->site.h != card)
        chrome_layout(w);
    if (layers_animate(w, dt) || scrolls)
        w->last_anim = now;
    fit_pages(w, now);
    for (int i = 0; i < L__N; i++) {
        Rect q = chrome_layer_rect(w, (LayerId)i);
        if (i == L_CHROME && slides && r[i].w == q.w)
            r[i].x = q.x;
        if (memcmp(&q, &r[i], sizeof q) && !chrome_opaque((LayerId)i))
            w->dirty |= DIRTY(i);
    }
    bool on = spins(w);
    if ((on || w->spun) && now - w->last_spin > 30) {
        w->dirty |= DIRTY(L_CHROME) | DIRTY(L_PEEK);
        w->last_spin = now;
        w->spun      = on;
    }
    if (w->dirty & DIRTY(L_CHROME))
        w->dirty |= (w->sw.shown ? DIRTY(L_POPUP) : 0) | (w->sw.preview ? DIRTY(L_TIP) : 0) |
                    (w->g.panes.npanes ? DIRTY(L_BAR_LAST + 1) - DIRTY(L_BAR1) : 0);
}

/**
 * Step the page of every open tab; those out of sight get a quarter of the time.
 * @param budget (f64)
 * @return (f64) when the first of them wants to go on
 */
static f64 step_pages(f64 budget) {
    f64 next    = INFINITY;
    VEC(Tab*) v = {0};
    for (size_t i = 0; i < app.wins.n; i++) {
        if (app.wins.p[i]->peek && app.wins.p[i]->peek->page)
            vec_push(&v, app.wins.p[i]->peek);
        if (app.wins.p[i]->cover && app.wins.p[i]->cover->page)
            vec_push(&v, app.wins.p[i]->cover);
        for (size_t k = 0; k < app.wins.p[i]->tabs.n; k++)
            if (app.wins.p[i]->tabs.p[k]->page)
                vec_push(&v, app.wins.p[i]->tabs.p[k]);
    }
    for (size_t i = 0; i < v.n; i++) {
        Tab* t = v.p[i];
        if (!t->win)
            continue;
        tab_see(t);
        if (t->src_reload) {
            t->src_reload = false;
            PG(page_reload(t->page, false));
        }
        PG(page_step(t->page, win_layer(t) != L__N ? budget : budget / 4));
        if (t->win)
            next = MIN(next, t->print ? print_step(t, budget) : reader_step(t, budget));
        if (t->win)
            next = MIN(next, page_next_wake(t->page));
    }
    vec_free(&v);
    return MIN(next, workers_step());
}

/**
 * Blink the caret of the focused field of a window.
 * @param w (Win*)
 * @param now (f64)
 * @return (f64) when it changes again
 */
static f64 blink_field(Win* w, f64 now) {
    TextField* f = win_field(w);
    if (!f || !w->key)
        return INFINITY;
    int phase = (int)((now - f->blink0) / BLINK_MS);
    if (phase != w->blink) {
        w->blink = phase;
        win_dirty(w, w->focus == FOCUS_FIND      ? DIRTY(L_FIND)
                     : w->focus == FOCUS_INSPECT ? DIRTY(L_INSPECT)
                                                 : DIRTY(L_CHROME) | DIRTY(L_POPUP));
    }
    return f->blink0 + (phase + 1) * BLINK_MS + 1;
}

/**
 * Show the tip of a control when the mouse has been on it for a while.
 * @param w (Win*)
 * @param now (f64)
 * @return (f64) when to look again
 */
static f64 show_tip(Win* w, f64 now) {
    const bool title = pagetip_text(w).n > 0;
    if (!w->hover.kind || (tab_under(w, w->hover) && !title) || w->tip_on || w->press.kind ||
        w->omni.open || !w->key || (w->focus == FOCUS_SITE && w->hover.kind != H_SITE))
        return INFINITY;
    f64 preview = preview_wait(w), wait = preview < 0 ? TIP_MS : preview;
    if (now - w->hover_t < wait)
        return w->hover_t + wait + 1;
    Buf b         = {0};
    w->sw.preview = preview >= 0;
    if (w->sw.preview || title || chrome_tip(w, &b)) {
        w->tip_on = true;
        w->tip_x  = w->mx;
        w->tip_y  = w->my;
        win_dirty(w, DIRTY(L_TIP));
    } else
        w->hover_t = INFINITY;
    buf_free(&b);
    return INFINITY;
}

/**
 * Show or hide a sidebar that is not always there, and hide a message that was shown long enough.
 * @param w (Win*)
 * @param now (f64)
 * @return (f64) when to look again
 */
static f64 expire(Win* w, f64 now) {
    access_tick(w, now);
    tab_name_tick(w);
    f64 next = MIN(MIN(reveal_tick(w, now), fullpage_tick(w, now)), stage_tick(w, now));
    if (!rect_empty(w->g.toast) && now >= w->toast.until)
        win_dirty(w, DIRTY(L_TOAST));
    else if (!rect_empty(w->g.toast))
        next = MIN(next, w->toast.until);
    return MIN(next, MIN(folder_spring(w, now), pick_expire(w, now)));
}

/**
 * Collect garbage and give free memory back to the system.
 * @return (void)
 */
static void trim_memory(void) {
    app.trim_due = 0;
    jars_trim();
    mem_trim();
}

/**
 * Step pages and timers for about budget_ms; return when to call again, in now_ms() time.
 * @param budget (f64)
 * @return (f64)
 */
f64 app_pump(f64 budget) {
    f64 now = now_ms();
    if (dev_waits())
        return dev_wait_pump(now);
    if (app.in_page)
        return now + 50;
    if (print_nested())
        return print_pump(budget);
    print_later();
    late_context();
    stuck_over();
    bury_all();
    if (app.erase_due)
        erase_history();
    space_wipe();
    links_pump();
    spaces_pump();
    welcome_pump();
    f64 lock = locks_pump(now);
    jars_fit();
    same_run();
    pages_refresh();
    f64 next = MIN(lock, step_pages(budget));
    jars_pump();
    judge_pump();
    next = MIN(next, ranges_pump(now_ms()));
    next = MIN(next, dns_turn(now_ms()));
    proxies_pump();
    next = MIN(next, ext_pump(now_ms(), budget));
    next = MIN(next, MIN(danger_pump(), MIN(lists_pump(), cosmetic_pump(now_ms()))));
    next = MIN(next, MIN(picture_pump(now_ms()), export_pump(now_ms())));
    next = MIN(next, MIN(keep_pump(now_ms()), translate_pump(now_ms())));
    now  = now_ms();
    next = MIN(next, player_pump(now));
    next = MIN(next, MIN(login_pump(now), MIN(start_pump(now), sleep_run(now))));
    if (!app.prof.incognito)
        next = MIN(next, MIN(permit_pump(now), agents_pump(now)));
    next = MIN(next, passkey_pump(now));
    next = MIN(next, MIN(crash_pump(now), MIN(update_pump(now), install_pump(now))));
    next = MIN(next,
               MIN(saving_pump(now), MIN(trouble_pump(now), MIN(power_pump(now), remove_pump()))));
    next = MIN(next, shelf_run(now));
    next = MIN(next, live_pump(now));
    if (!app.prof.incognito)
        next = MIN(next, MIN(dev_pump(now), MIN(sync_pump(now), phones_pump(now))));
    for (size_t i = 0; i < app.wins.n; i++) {
        f64 blink = blink_field(app.wins.p[i], now), tip = show_tip(app.wins.p[i], now);
        next = MIN(next, MIN(blink, MIN(tip, expire(app.wins.p[i], now))));
        next = MIN(next, switch_due(app.wins.p[i], now));
        find_follow(app.wins.p[i]);
    }
    for (size_t i = 0; i < app.wins.n; i++)
        next = MIN(next, swipe_run(app.wins.p[i], now));
    if (app.session_due && now >= app.session_due)
        app_save_session();
    else if (app.session_due)
        next = MIN(next, app.session_due);
    if (app.trim_due && now >= app.trim_due)
        trim_memory();
    else if (app.trim_due)
        next = MIN(next, app.trim_due);
    if (app.dead.n || app.dead_wins.n)
        next = now;
    return next;
}

/**
 * Write down all of a tab that a session keeps.
 * @param t (const Tab*) in a window whose folders were just written down
 * @return (SessTab)
 */
SessTab tab_record(const Tab* t) {
    const Tab* h = same_home((Tab*)t);
    Str u        = str_c(h->url);
    if (!u.n || u.n > 100000)
        u = S("about:newtab");
    SessTab x = {.url    = str_dupz(u),
                 .title  = str_dupz(tab_called(t)),
                 .home   = t->home ? str_dupz(str_c(t->home)) : NULL,
                 .pinned = t->pinned,
                 .space  = t->space,
                 .folder = folder_number(t),
                 .mate   = -1,
                 .seen   = h->seen,
                 .at     = -1,
                 .jar    = t->jar_own || t->fav ? t->jar + 1 : 0,
                 .fav    = fav_place(t) + 1,
                 .quiet  = tab_quiet(t),
                 .name   = t->name ? str_dupz(str_c(t->name)) : NULL,
                 .reader = h->reader || h->read_again,
                 .till   = t->till,
                 .id     = t->sync};
    x.ground  = ground_of(h);
    if (t->home && t->home_title && strcmp(t->home_title, x.title))
        x.home_title = str_dupz(str_c(t->home_title));
    sleep_trail(h, &x);
    live_note(t, &x);
    return x;
}

/**
 * Copy the tabs of a window for the session file.
 * @param w (Win*)
 * @param favs (bool) these, not the others
 * @param sw (SessWin*)
 * @return (void)
 */
static void sess_tabs(Win* w, bool favs, SessWin* sw) {
    for (int k = 0; k < (int)w->tabs.n; k++) {
        Tab* t = w->tabs.p[k];
        if ((t->fav != 0) != favs)
            continue;
        t->row = -1;
        if (favs && !t->page && !t->memo && k != w->active)
            continue;
        t->row = (int)sw->tabs.n;
        if (k == w->active)
            sw->active = t->row;
        vec_push(&sw->tabs, tab_record(t));
    }
}

/**
 * Write the open windows and tabs to the profile.
 * @return (void)
 */
void app_save_session(void) {
    app.session_due = 0;
    if (app.prof.incognito)
        return;
    if (!win_main()) {
        pins_save();
        live_save();
        return;
    }
    Session s = {0};
    bool have = false;
    same_run();
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        if (w->quick)
            continue;
        SessWin sw = {.frame = {0, 0, w->w, w->h}, .space = w->space};
        sw.zoomed  = w->zoomed;
        plat_window_frame(w, &sw.frame);
        if (w->same_in && have) {
            sw.same = true;
            for (int k = favs_count(w, false); k < w->active; k++)
                sw.active++;
            vec_push(&s, sw);
            continue;
        }
        have |= w->same_in;
        folders_save(w, &sw);
        sess_tabs(w, false, &sw);
        sess_tabs(w, true, &sw);
        split_save(w, &sw);
        if (sw.tabs.n)
            vec_push(&s, sw);
    }
    session_save(&app.prof, &s);
    session_free(&s);
    sync_changed();
    live_save();
}

/**
 * Tell whether the pages of each site live in a process of their own: on the Mac, Linux and
 * Android, unless BROWSER_PROCESSES is 0.
 * @return (bool)
 */
static bool pages_apart(void) {
    const char* say = getenv("BROWSER_PROCESSES");
#if defined(__APPLE__) || defined(__linux__) || defined(__ANDROID__)
    const bool usual = true;
#else
    const bool usual = false;
#endif
    return say ? strcmp(say, "0") != 0 : usual;
}

/**
 * Tell whether frames of other sites live in processes of their own: on the Mac, Linux and
 * Android, unless BROWSER_FRAMES is 0.
 * @return (bool)
 */
static bool frames_apart(void) {
    const char* say = getenv("BROWSER_FRAMES");
#if defined(__APPLE__) || defined(__linux__) || defined(__ANDROID__)
    const bool usual = true;
#else
    const bool usual = false;
#endif
    return say ? strcmp(say, "0") != 0 : usual;
}

/**
 * Give pages WebGPU if the settings say so; BROWSER_WEBGPU says otherwise.
 * @return (void)
 */
void webgpu_apply(void) {
    const char* say = getenv("BROWSER_WEBGPU");
    web_use_webgpu(say ? strcmp(say, "0") != 0 : app_home()->prof.set.webgpu);
}

/**
 * Make a browser of the App at work, with all that guards its pages.
 * @param dir (const char*) that it keeps things in, or NULL
 * @param apart (bool) see BrowserConfig
 * @return (Browser*) or NULL
 */
Browser* app_browser(const char* dir, bool apart) {
    Browser* b = browser_new(&(BrowserConfig){.profile_dir  = dir,
                                              .dark         = app.dark,
                                              .gpc          = true,
                                              .waiting      = plat_user_waits,
                                              .stuck        = app_stuck,
                                              .apart        = apart,
                                              .push_service = push_service_url()});
    if (b && browser_net(b)) {
        net_set_guard(browser_net(b), danger_warden());
        net_set_protection_all(browser_net(b), app.prof.set.no_follow);
        dns_apply_to(b);
        proxy_hold(b, 0);
    }
    if (b)
        block_watch(b);
    browser_set_comfort(b, app.reduce_motion, app.more_contrast);
    browser_spare(b, power_saving());
    browser_use_processes(b, pages_apart());
    browser_split_frames(b, frames_apart());
    webgpu_apply();
    browser_videos_beneath(b, app.videos_beneath);
    browser_parts(b, app.part_host);
    workers_host(b);
    return b;
}

/**
 * Make the browser for the profile of the App at work.
 * @return (void)
 */
void app_browse(void) { app.b = app_browser(app.prof.dir, app.prof.incognito); }

/**
 * Open the profile and create the browser; false when the profile is unusable or *busy.
 * @param dir (const char*)
 * @param dark (bool)
 * @param busy (bool*)
 * @return (bool)
 */
bool app_init(const char* dir, bool dark, bool* busy) {
    app = (App){.dark = dark, .prof = {.lock_fd = -1, .hist_fd = -1}};
    if (!profile_open(&app.prof, dir, busy))
        return false;
    habits_language();
    live_open();
    parts_clear();
    app_browse();
    jars_begin();
    if (app.b)
        danger_start();
    crash_begin(app.prof.dir);
    jars_set_resume(false);
    if (app.b)
        ext_init();
    update_open();
    if (app.b)
        jars_listen();
    shelf_begin();
    seek_source(keeps_seek);
    if (app.b)
        agents_begin();
    return app.b != NULL;
}

/**
 * Make a tab from what a session kept of it; it gets its page when it is shown.
 * @param w (Win*)
 * @param x (const SessTab*)
 * @return (Tab*)
 */
Tab* tab_from(Win* w, const SessTab* x) {
    Str u = str_c(x->url);
    if (str_starts(u, S("about:settings?")))
        u = S("about:settings");
    else if (str_starts(u, S("about:permissions?")))
        u = S("about:permissions");
    else if (str_starts(u, S("about:extensions?")))
        u = S("about:extensions");
    Tab* t        = tab_make(w, u, str_c(x->title));
    t->fresh      = false;
    t->space      = CLAMP(x->space, 0, space_count() - 1);
    t->jar_own    = x->jar > 0 && jar_used(x->jar - 1);
    t->jar        = t->jar_own ? x->jar - 1 : space_jar(t->space);
    t->seen       = x->seen > 0 ? x->seen : t->seen;
    t->name       = tab_name_new(str_c(x->name ? x->name : ""));
    t->read_again = x->reader;
    if (x->fav > 0 && (size_t)x->fav <= app.prof.set.favs.n) {
        const Fav* f = &app.prof.set.favs.p[x->fav - 1];
        t->fav       = f->id;
        t->jar       = MAX(0, x->jar - 1);
        t->space     = -1;
        t->pinned    = true;
        t->home      = str_dupz(str_c(f->url));
        set_z(&t->home_title, str_c(f->title));
    } else if (!x->fav && (x->pinned || x->home)) {
        t->pinned = x->pinned;
        t->home   = str_dupz(str_c(x->home ? x->home : x->url));
        if (x->home_title || !strcmp(t->home, x->url))
            set_z(&t->home_title, str_c(x->home_title ? x->home_title : x->title));
        t->till = x->till;
    }
    t->live        = x->live;
    t->entry       = x->entry;
    t->entry_state = x->entry_state;
    t->sync        = x->id;
    t->ground      = x->ground;
    jars_tab_back(t, t->jar);
    sleep_restore(t, x);
    return t;
}

/**
 * Make the tabs of a saved window again; only the one that shows gets a page.
 * @param w (Win*)
 * @param sw (const SessWin*)
 * @return (void)
 */
static void restore_tabs(Win* w, const SessWin* sw) {
    VEC(Tab*) made = {0};
    for (size_t k = 0; k < sw->tabs.n; k++)
        vec_push(&made, tab_from(w, &sw->tabs.p[k]));
    tabs_take(w, made.p, made.n);
    split_restore(w, sw, made.p);
    folders_restore(w, sw, made.p);
    w->space  = CLAMP(sw->space, 0, space_count() - 1);
    w->active = tabs_find(w, made.p[CLAMP(sw->active, 0, (int)made.n - 1)]);
    favs_fit();
    w->space = space_for(w, win_base(w));
    vec_free(&made);
}

/**
 * Open a saved window.
 * @param sw (const SessWin*) with at least one tab
 * @param instead (const char*) what to show instead of the tab that was active; NULL: that one
 * @return (void)
 */
void restore_window(const SessWin* sw, const char* instead) {
    Win* w = win_new(&sw->frame, false);
    if (sw->zoomed)
        plat_caption(w, CAPTION_MAX);
    restore_tabs(w, sw);
    if (instead && !str_starts(tab_url(w->tabs.p[w->active]), str_c(instead))) {
        Tab* t = tab_make(w, str_c(instead), S(""));
        tab_insert(w, t, -1);
        w->active = tabs_find(w, t);
    }
    chrome_layout(w);
    chrome_settle(w);
    plat_backdrop(w);
    win_select(w, w->active);
    win_focus(w, pages_is_new_tab(str_c(win_tab(w)->url)) ? FOCUS_ADDR : FOCUS_PAGE);
}

/**
 * Restore the last session if that is set and open n addresses.
 * @param urls (const Str*)
 * @param n (int)
 * @return (void)
 */
void app_open_initial(const Str* urls, int n) {
    Session s = {0};
    backup_start();
    session_load(&app.prof, &s);
    if (!app.prof.set.restore && !release_restoring)
        pins_of(&s);
    for (size_t i = 0; i < s.n; i++)
        if (!s.p[i].same)
            restore_window(&s.p[i], !crash_careful() ? NULL : i ? "about:newtab" : "about:crashes");
        else if (app.wins.n && app.prof.set.same_tabs && !crash_careful())
            same_open(win_new(&s.p[i].frame, false), NULL, s.p[i].active, false);
    session_free(&s);
    if (!app.wins.n && !n)
        win_new(NULL, true);
    for (int i = 0; i < n; i++)
        open_address(app.wins.n ? app_front() : win_new(NULL, false), urls[i]);
    if (app.wins.n && !win_tab(app_front()))
        win_open(app_front(), S(""), true, -1);
    crash_tabs_are_back();
    resume_offer(app_front());
}

/**
 * Close the windows of the App at work and free what it holds; nothing is asked.
 * @return (void)
 */
void app_drop(void) {
    app.quitting = true;
    if (!app.prof.incognito)
        dev_end();
    judge_finish();
    for (size_t i = app.prof.dls.n; i-- > 0;) {
        Download* d = app.prof.dls.p[i];
        app_download_stop(d);
        if (app.prof.incognito)
            app_download_delete(d);
    }
    while (app.wins.n) {
        Win* w = vec_last(&app.wins);
        win_free(w);
    }
    app.in_page = 0;
    bury_all();
    vec_free(&app.dead);
    vec_free(&app.dead_wins);
    vec_free(&app.wins);
    shelf_free();
    session_free(&app.kept);
    if (!app.prof.incognito) {
        update_close();
        crash_end();
    }
    for (size_t i = 0; i < app.dls_removed.n; i++)
        download_free(app.dls_removed.p[i]);
    vec_free(&app.dls_removed);
    boost_undo_clear();
    jars_end();
    live_close();
    searches_give_up();
    if (app.b) {
        if (!app.prof.incognito)
            ext_free();
        cosmetic_forget(app.b);
        permit_service_over(app.b);
        dev_browser_gone(app.b);
        browser_free(app.b);
    }
    app.b = NULL;
    free(app.said);
    app.said = NULL;
    permits_end();
    if (app_now == app_home())
        keeps_close();
    profile_close(&app.prof);
}

/**
 * Close everything and free the application; nothing is asked.
 * @return (void)
 */
void app_free(void) {
    picture_end();
    export_end();
    translate_end();
    keep_ends();
    private_end();
    contexts_end();
    app_enter(app_home());
    agents_end();
    links_free();
    lists_free();
    danger_stop();
    sync_close();
    phones_close();
    app_drop();
    session_key_forget();
}
