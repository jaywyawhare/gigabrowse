#include "far.h"
#include "far_media.h"
#include "input.h"

enum {
    ACTED_MS   = 5000,
    TITLE_MAX  = 4096,
    ICON_MAX   = 1024,
    SAVE_MAX   = 100 << 20,
    PAGES_MAX  = 200,
    TABS_MOST  = 8,
    SAVES_MOST = 20
};

/**
 * Tell whether the user has just done something in the page, seen by this process itself.
 * @param f (const Far*)
 * @return (bool)
 */
bool far_acted(const Far* f) { return f->acted && now_ms() - f->acted < ACTED_MS; }

/**
 * Count something that a page does to the user against what one thing done by him is good for.
 * @param f (Far*)
 * @param n (u32*) of it since then
 * @param most (u32)
 * @return (bool) false: it is more than that
 */
static bool within(Far* f, u32* n, u32 most) {
    if (f->acted > f->counted) {
        f->counted = f->acted;
        f->tabs = f->saves = 0;
    }
    if (*n >= most)
        return false;
    ++*n;
    return true;
}

/**
 * Tell whether the user has just done something in any page of a renderer: a link or form in one
 * may lead another one elsewhere.
 * @param pr (const FarProcess*)
 * @return (bool)
 */
static bool user_acts_in(const FarProcess* pr) {
    for (size_t i = 0; i < pr->pages.n; i++)
        if (far_acted(pr->pages.p[i]))
            return true;
    return false;
}

/**
 * Tell whether a page may send the tab to an address, or open one.
 * @param f (const Far*)
 * @param url (Str)
 * @return (bool)
 */
bool far_may_go(const Far* f, Str url) {
    RmUrl to       = {url};
    IpcIncoming in = {.id = RM_NAVIGATE, .body = &to};
    return broker_check(&f->pr->who, &in) == SB_ALLOW;
}

/**
 * Tell whether the documents of two windows may have a hold of each other: a script here has opened
 * one of them, which the browser itself has put into a tab.
 * @param f (const Far*) one of them
 * @return (bool)
 */
static bool has_ties(const Far* f) {
    if (f->pr->b->apart)
        return far_tied(f);
    bool ties = f->number >= FAR_MADE;
    for (size_t i = 0; i < f->pr->pages.n && !ties; i++)
        ties = f->pr->pages.p[i]->number >= FAR_MADE;
    return ties;
}

/**
 * Tell whether a method is one that links and forms have.
 * @param method (Str) empty: GET
 * @return (bool)
 */
static bool is_plain(Str method) {
    return !method.n || str_eq(method, S("GET")) || str_eq(method, S("POST"));
}

/**
 * Go where a page wants its tab to go.
 * @param f (Far*)
 * @param m (const FmGo*)
 * @return (bool) false: only one that was taken over wants that
 */
static bool on_go(Far* f, const FmGo* m) {
    Page* p = f->p;
    if (m->doc != f->doc || f->reads)
        return true;
    if (m->tie) {
        buf_puts(&f->pr->now, m->body);
        if ((m->how == HIST_PUSH || m->how == HIST_REPLACE) && far_may_go(f, m->url) &&
            is_plain(m->method))
            far_tie_goes(f, m, buf_str(&f->pr->now));
        return true;
    }
    p = m->how == HIST_TRAVERSE ? page_top(p) : p;
    if (m->how == HIST_TRAVERSE && p->go_set)
        return true;
    if (m->how == HIST_TRAVERSE || (m->how == HIST_RELOAD && !far_up(f))) {
        engine_enter(p->b);
        if (m->how == HIST_TRAVERSE) {
            page_go(p, (int)m->steps - 1000);
        } else {
            f->asked = true;
            page_reload(p, m->anew);
        }
        engine_leave(p->b);
        return true;
    }
    if (m->how != HIST_RELOAD && !far_may_go(f, m->url))
        return true;
    if (!is_plain(m->method))
        return false;
    buf_puts(&f->pr->now, m->body);
    if ((m->number || far_up(f)) && far_frame_goes(f, m, buf_str(&f->pr->now)))
        return true;
    if (m->sandbox)
        p->sandbox = SB_ON | sandbox_both(m->sandbox, p->sandbox);
    const Str referrer = far_speaks_for(f->pr, m->referrer) ? m->referrer : S("");
    nav_far(p, m->url, m->method, m->type, buf_str(&f->pr->now),
            (FarOrigin){.referrer = referrer,
                        .policy   = m->policy,
                        .replace  = m->how != HIST_PUSH,
                        .held     = m->held && has_ties(f),
                        .by_user  = m->by_user && user_acts_in(f->pr)});
    return true;
}

/**
 * Give a tab that a page has opened the sandbox of that page, unless its tabs are free of it.
 * @param f (const Far*)
 * @param q (Page*) or NULL
 * @return (void)
 */
static void hand_on_sandbox(const Far* f, Page* q) {
    if (q && !q->dead && page_in_sandbox(f->p) && sandboxed(f->p, SB_ESCAPE))
        q->sandbox = SB_ON | sandbox_both(f->p->sandbox, f->p->csp_sandbox);
}

/**
 * Tell whether the mouse or the keys are in a page, so that its status and hints may be shown.
 * @param f (const Far*)
 * @return (bool)
 */
static bool is_pointed_at(const Far* f) {
    const FarTab* t = far_root(f)->tab;
    return t ? t->over == f->number || t->focus == f->number : !far_up(f);
}

/**
 * Open a tab for an address that a page has a link to.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (void)
 */
static void open_tab(Far* f, const FmAsk* m) {
    PageHost* h = far_host(f);
    if (h->open && far_acted(f) && far_may_go(f, m->a) && !sandboxed(f->p, SB_POPUPS) &&
        within(f, &f->tabs, TABS_MOST)) {
        page_lead(f->p->b, f->p);
        hand_on_sandbox(f, h->open(h->ud, m->a, S("_blank"), m->n));
        page_lead(f->p->b, NULL);
    } else if (h->popup_refused)
        h->popup_refused(h->ud, m->a);
}

/**
 * Save something, as a page wants.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (void)
 */
static void download(Far* f, const FmAsk* m) {
    const bool made = m->what == FAR_SAVE;
    if (made)
        buf_puts(&f->pr->now, m->b);
    RmDownload d   = {made ? S("data:,") : m->a, str_sub(made ? m->a : m->b, 0, 255)};
    SbIdentity who = f->pr->who;
    who.user_acted = true;
    IpcIncoming in = {.id = RM_DOWNLOAD, .body = &d};
    if (broker_check(&who, &in) != SB_ALLOW || !within(f, &f->saves, SAVES_MOST))
        return;
    if (!made)
        host_download(f->p, d.url, d.name, f->p->v->site);
    else if (str_starts(buf_str(&f->pr->now), S("data:")) && f->pr->now.n < SAVE_MAX)
        host_download(f->p, buf_str(&f->pr->now), d.name, f->p->v->site);
}

/**
 * Tell whether the user has allowed the site of a tab something.
 * @param f (const Far*)
 * @param what (Permission)
 * @return (bool)
 */
static bool allows(const Far* f, Permission what) {
    return far_host(f)->permission && far_permission(f, what) == PERM_ALLOW;
}

/**
 * Read what a notification says: its tag, title and body, a line feed after the first two.
 * @param text (Str)
 * @param flags (u32)
 * @param n (WebNotice*)
 * @return (void)
 */
void far_notice_read(Str text, u32 flags, WebNotice* n) {
    Str* parts[] = {&n->tag, &n->title, &n->body};
    n->silent    = flags & 1;
    n->renotify  = flags >> 1 & 1;
    n->stay      = flags >> 2 & 1;
    for (size_t i = 0; i < ARRAY_LEN(parts); i++) {
        const ptrdiff_t end =
            i + 1 < ARRAY_LEN(parts) ? str_find_ch(text, '\n') : (ptrdiff_t)text.n;
        *parts[i] = str_sub(text, 0, end < 0 ? text.n : (size_t)end);
        text      = str_sub(text, parts[i]->n + 1, text.n);
    }
}

/**
 * Show a notification of a page.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (bool)
 */
static bool notify(Far* f, const FmAsk* m) {
    PageHost* h      = far_host(f);
    const u32 number = (u32)strtoul(m->a.n ? m->a.p : "0", NULL, 10);
    WebNotice n      = {.id = number, .origin = page_origin(f->p), .url = f->p->v->url.href};
    far_notice_read(m->b, m->n, &n);
    return number && h->notify && allows(f, PERM_NOTIFY) && h->notify(h->ud, &n);
}

/**
 * Answer a page about a power that the user may give it.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool ask_power(Far* f, const FmAsk* m, Buf* out) {
    PageHost* h      = far_host(f);
    const Str origin = page_origin(page_top(f->p));
    if (m->what == FAR_PERMISSION) {
        const PermState is = far_permission(f, m->n);
        if (m->n == PERM_DIRECT && is == PERM_ALLOW)
            far_media_calls(f->pr->media);
        buf_printf(out, "%d", (int)is);
        return true;
    }
    if (m->what == FAR_NOTIFY)
        return notify(f, m);
    if (m->what == FAR_PRINTED) {
        if (h->print && !sandboxed(f->p, SB_MODALS))
            h->print(h->ud, f->p);
        return true;
    }
    u32 what = m->n & ((1u << PERM__N) - 1);
    for (u32 i = 0; far_up(f) && i < PERM__N; i++)
        if (what >> i & 1 && far_permission(f, i) == PERM_BLOCK)
            what &= ~(1u << i);
    const PageAsk a = {.ticket  = far_ticket(f, (u32)strtoul(m->a.n ? m->a.p : "0", NULL, 10)),
                       .what    = what,
                       .origin  = origin,
                       .clicked = far_acted(f)};
    return a.what && h->ask && h->ask(h->ud, &a);
}

/**
 * Do what a page says about things that the user has to allow.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (bool) false: end its process
 */
static bool about_powers(Far* f, const FmAsk* m) {
    PageHost* h = far_host(f);
    switch (m->what) {
    case FAR_LOGIN_SENT:
    case FAR_FILL_SENT:
        buf_puts(&f->pr->now, m->b);
        far_fields_sent(f, m);
        return true;
    case FAR_OUTSIDE:
        if (far_acted(f) && f->acted > f->launched && !sandboxed(f->p, SB_POPUPS) &&
            !f->p->hidden &&
            nav_outside(f->p, NULL, far_origin_of(f->pr, m->b) ? m->b : page_origin(f->p), m->a,
                        0) == OUT_GIVEN)
            f->launched = f->acted;
        return true;
    case FAR_ASK_OVER:
        if (h->ask_over)
            h->ask_over(h->ud, far_ticket(f, m->n));
        return true;
    case FAR_LOCATE:
        if (h->locate && (!m->n || allows(f, PERM_LOCATION)))
            h->locate(h->ud, m->n);
        return true;
    case FAR_NOTICE_OVER:
        if (h->notify_close)
            h->notify_close(h->ud, m->n);
        return true;
    default:
        return far_powers_told(f, m);
    }
}

/**
 * Take the title of a page over, if it is still the document on show.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (void)
 */
static void take_title(Far* f, const FmAsk* m) {
    PageHost* h = far_host(f);
    if (m->doc != f->doc || far_up(f))
        return;
    set_own(&f->title, str_sub(m->a, 0, TITLE_MAX));
    if (h->title)
        h->title(h->ud, f->title);
}

/**
 * Show a title, a status line, a tip or a line for the console.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (void)
 */
static void show_words(Far* f, const FmAsk* m) {
    const PageHost* h = far_host(f);
    if (m->what == FAR_TITLE)
        take_title(f, m);
    else if (m->a.n && m->what != FAR_CONSOLE && !is_pointed_at(f))
        return;
    else if (m->what == FAR_STATUS && h->status)
        h->status(h->ud, m->a);
    else if (m->what == FAR_TIP && h->tip)
        h->tip(h->ud, str_cut(m->a, TIP_BYTES));
    else if (m->what == FAR_CONSOLE && h->console)
        h->console(h->ud, (int)MIN(m->n, 4), m->b, m->a, 0);
}

/**
 * Take in what plays, or a picture for the small window.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (void)
 */
static void shows_film(Far* f, const FmAsk* m) {
    buf_puts(&f->pr->now, m->b);
    if (m->what == FAR_PLAYS)
        far_plays(f, m);
    else if (m->doc == f->doc || !m->n)
        far_pip_said(f, m);
}

/**
 * Close a tab as its page wants, if a script has opened it or it has been nowhere else.
 * @param f (Far*)
 * @return (void)
 */
static void close_tab(Far* f) {
    PageHost* h = far_host(f);
    if (!h->close || far_up(f) || (f->number < FAR_MADE && f->p->hist.n > 1))
        return;
    f->p->closing = true;
    h->close(h->ud);
}

/**
 * Do what a page says and expects no answer to.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (bool) false: end its process
 */
static bool on_tell(Far* f, const FmAsk* m) {
    PageHost* h = far_host(f);
    switch (m->what) {
    case FAR_COPY:
        if (far_acted(f) && h->clipboard) {
            buf_puts(&f->pr->now, m->b);
            h->clipboard(h->ud, true, &f->pr->now);
        }
        return true;
    case FAR_TITLE:
    case FAR_STATUS:
    case FAR_TIP:
    case FAR_CONSOLE:
        show_words(f, m);
        return true;
    case FAR_OPEN:
        open_tab(f, m);
        return true;
    case FAR_CLOSE:
        close_tab(f);
        return true;
    case FAR_DOWNLOAD:
    case FAR_SAVE:
        download(f, m);
        return true;
    case FAR_PLAYS:
    case FAR_PIP:
        shows_film(f, m);
        return true;
    case FAR_ATTENDS:
        f->attends = m->n;
        return true;
    case FAR_ARTICLE:
    case FAR_FOLLOW:
        far_reader_said(f, m);
        return true;
    case FAR_HOST_TELL:
        if (m->doc == f->doc)
            far_host_said(f, m, NULL);
        return true;
    case FAR_SPELL:
        far_spell_asked(f, m);
        return true;
    case FAR_REFUSED:
        if (h->popup_refused)
            h->popup_refused(h->ud, m->a);
        return true;
    default:
        return about_powers(f, m);
    }
}

/**
 * Let the user choose files for a page.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool choose(Far* f, const FmAsk* m, Buf* out) {
    PageHost* h = far_host(f);
    if (!h->choose_file || !far_acted(f) || f->p->hidden)
        return false;
    Element* e = keep(el_new(f->p->v->doc, NS_HTML, T_input));
    el_set(e, A_type, S("file"));
    el_set(e, A_accept, m->a);
    if (m->n & 1)
        el_set(e, A_multiple, S(""));
    if (m->n & 2)
        el_set(e, ATOM("webkitdirectory"), S(""));
    Page* p       = f->p;
    f->chosen.n   = 0;
    const bool on = f->choosing;
    f->choosing   = true;
    if (!on)
        h->choose_file(h->ud, e);
    drop(e);
    if (p->far != f)
        return false;
    f->choosing = on;
    buf_puts(out, buf_str(&f->chosen));
    return f->chosen.n > 0;
}

/**
 * Give a renderer the rules that the host has for a document, unless it is of a site that the
 * renderer has no document of.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param out (Buf*)
 * @return (void)
 */
static void rules(Far* f, const FmAsk* m, Buf* out) {
    const DocumentHooks* h = &f->p->b->hooks;
    if (h->rules && far_speaks_for(f->pr, m->a))
        h->rules(h->ud, f->p, m->a, m->n, out);
}

/**
 * Tell whether a page may read the clipboard: the user has just pasted, or lets the site read it
 * while he looks at it.
 * @param f (const Far*)
 * @return (bool)
 */
static bool may_paste(const Far* f) {
    const PageHost* h = far_host(f);
    return now_ms() < f->clipboard_until ||
           (allows(f, PERM_CLIPBOARD) && !f->p->hidden && (!h->attended || h->attended(h->ud)));
}

/**
 * Answer a page that waits.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (bool) false: end its process
 */
static bool on_ask(Far* f, const FmAsk* m) {
    PageHost* h     = far_host(f);
    Page* p         = f->p;
    FarProcess* pr  = f->pr;
    const u32 which = f->number;
    const f64 since = now_ms();
    Buf out         = {0};
    bool ok         = false;
    if (m->doc != f->doc && m->what != FAR_RULES)
        LOGD("engine", "a document that was left asks");
    else if (m->what == FAR_DIALOG && (m->n > 2 || !far_up(f)) &&
             (m->n < DIALOG_LOGIN || m->n == DIALOG_BARE) && h->dialog && !p->hidden)
        ok = h->dialog(h->ud, (int)m->n, m->a, m->b, &out) != 0;
    else if (m->what == FAR_CLIPBOARD && h->clipboard && may_paste(f))
        ok = h->clipboard(h->ud, false, &out);
    else if (m->what == FAR_FILES)
        ok = choose(f, m, &out);
    else if (m->what == FAR_RULES)
        rules(f, m, &out);
    else if (m->what == FAR_HOST_ASK) {
        far_host_said(f, m, &out);
        ok = true;
    } else if (!far_powers_ask(f, m, &out, &ok))
        ok = ask_power(f, m, &out);
    if (p->far == f)
        f->held += now_ms() - since;
    const Str left = far_send_parts(sandbox_channel(pr->process), buf_str(&out));
    far_send_process(pr, FM_ANSWER, which, &(FmAnswer){ok, left});
    buf_free(&out);
    return true;
}

/**
 * Note a change of the address or a new entry that the document made itself.
 * @param f (Far*)
 * @param m (const FmEntry*)
 * @return (bool)
 */
static bool on_entry(Far* f, const FmEntry* m) {
    Page* p = f->p;
    Url u;
    if (m->doc != f->doc || f->reads)
        return true;
    if (!url_parse(m->url, NULL, &u))
        return false;
    const bool ok = url_same_origin(&u, &p->v->url) && !u.username.n && !u.password.n;
    if (ok && far_up(f))
        far_frame_entry(f, m);
    else if (ok)
        history_far(p, (int)m->at, u.href);
    url_free(&u);
    return ok;
}

/**
 * Take over what a renderer says about the state of its page.
 * @param f (Far*)
 * @param m (const FmState*)
 * @return (void)
 */
static void on_state(Far* f, const FmState* m) {
    if (m->doc != f->doc)
        return;
    Page* p             = f->p;
    const PageHost* h   = far_host(f);
    const FarTab* t     = far_root(f)->tab;
    const bool was_busy = f->busy, filled = f->state.fullscreen;
    f->state = *m;
    f->busy  = m->loading;
    if (f->state.cursor > CUR_ZOOM_OUT)
        f->state.cursor = CUR_AUTO;
    if (h->cursor && (!t || t->over == f->number))
        h->cursor(h->ud, (int)f->state.cursor);
    if (p->b->apart)
        far_frame_state(f, was_busy, filled);
    if (!p->nav && !far_up(f))
        page_loading(p, m->loading, (f32)m->progress / 1000);
}

/**
 * There is a picture, and the renderer waits until it is taken.
 * @param f (Far*)
 * @return (void)
 */
static void on_frame(Far* f) {
    f->scene.told = true;
    far_scene_look(f);
    if (!f->scene.pending) {
        far_scene_taken(f);
        return;
    }
    if (!far_in_sight(f))
        return;
    if (far_up(f))
        page_top(f->p)->needs_paint = true;
    if (far_host(f)->invalidate)
        far_host(f)->invalidate(far_host(f)->ud);
}

/**
 * Return a link or picture that a renderer names, unless it is of this computer or a page of ours,
 * which its menu is not to open or save.
 * @param f (const Far*)
 * @param url (Str)
 * @return (Str)
 */
static Str menu_address(const Far* f, Str url) {
    Url u;
    if (!url_parse(url, NULL, &u))
        return S("");
    const bool ours = (str_eq(u.scheme, S("file")) && !str_eq(f->pr->who.site, S("file://"))) ||
                      (str_eq(u.scheme, S("about")) && !str_eq(u.path, S("blank"))) ||
                      str_eq(u.scheme, S("view-source"));
    url_free(&u);
    return ours ? S("") : url;
}

/**
 * Show the menu for what was clicked.
 * @param f (Far*)
 * @param m (const FmContext*)
 * @return (void)
 */
static void on_context(Far* f, const FmContext* m) {
    if (!far_host(f)->context_menu || !far_acted(f))
        return;
    f32 x = far_real(m->x), y = far_real(m->y);
    far_place(f, &x, &y);
    far_host(f)->context_menu(far_host(f)->ud,
                              &(ContextInfo){.x          = x,
                                             .y          = y,
                                             .link       = menu_address(f, m->link),
                                             .image      = menu_address(f, m->image),
                                             .selection  = m->selection,
                                             .editable   = m->editable,
                                             .table      = m->table,
                                             .misspelled = m->misspelled ? m->selection : S("")});
}

/**
 * Show the icon of a page.
 * @param f (Far*)
 * @param m (const FmIcon*)
 * @return (bool)
 */
static bool on_icon(Far* f, const FmIcon* m) {
    buf_puts(&f->pr->now, m->pixels);
    if (!m->w || !m->h || f->pr->now.n != (size_t)m->w * m->h * 4)
        return false;
    Surface* s = surface_new((int)m->w, (int)m->h);
    if (s && far_host(f)->favicon && !far_up(f)) {
        for (u32 y = 0; y < m->h; y++)
            memcpy(s->px + (size_t)y * (size_t)s->stride, f->pr->now.p + (size_t)y * m->w * 4,
                   (size_t)m->w * 4);
        far_host(f)->favicon(far_host(f)->ud, s);
    }
    surface_free(s);
    return true;
}

/**
 * Put a page that a script has made into a tab, or have it closed again.
 * @param f (Far*) that made it
 * @param m (const FmOpened*)
 * @return (bool)
 */
static bool on_opened(Far* f, const FmOpened* m) {
    PageHost* h    = far_host(f);
    FarProcess* pr = f->pr;
    if (m->number < FAR_MADE || far_of(pr, m->number))
        return false;
    Page* q = h->open && far_acted(f) && !sandboxed(f->p, SB_POPUPS) && pr->pages.n < PAGES_MAX &&
                      within(f, &f->tabs, TABS_MOST)
                  ? h->open(h->ud, S(""), m->target, true)
                  : NULL;
    if (!q || q->dead || q->far) {
        far_send_process(pr, FM_CLOSE, m->number, &(FmNothing){0});
        return true;
    }
    if (q->nav) {
        nav_drop(q->nav);
        q->nav = NULL;
    }
    hand_on_sandbox(f, q);
    far_enter(pr, q, m->number);
    if (pr->b->apart) {
        far_tie(f, q->far);
        if (!str_ieq(m->target, S("_blank")))
            page_set_name(q, m->target);
    }
    far_view(q);
    far_sheets(q, false);
    page_loading(q, false, 1);
    return true;
}

/**
 * Handle a message of a page that is there.
 * @param f (Far*)
 * @param in (const IpcIncoming*)
 * @return (bool) false: the process is to end
 */
static bool of_page(Far* f, const IpcIncoming* in) {
    const void* m = in->body;
    bool ok       = true;
    switch ((FarMessage)in->id) {
    case FM_ASK:
        return on_ask(f, m);
    case FM_TELL:
        return far_frame_tell(f, m, &ok) ? ok : on_tell(f, m);
    case FM_GO:
        return on_go(f, m);
    case FM_ENTRY:
        return on_entry(f, m);
    case FM_FRAME:
        on_frame(f);
        return true;
    case FM_STATE:
        on_state(f, m);
        return true;
    case FM_CONTEXT:
        on_context(f, m);
        return true;
    case FM_ICON:
        return on_icon(f, m);
    case FM_OPENED:
        return on_opened(f, m);
    default:
        return false;
    }
}

/**
 * Tell whether something that is asked or told is about cookies and stored data.
 * @param what (u32) FarAsk or FarTell
 * @return (bool)
 */
static bool is_stored(u32 what) {
    return what == FAR_COOKIES || what == FAR_STORE || what == FAR_SET_COOKIE ||
           what == FAR_SET_STORE || what == FAR_DB_READ || what == FAR_DB_LIST ||
           what == FAR_DB_WRITE || what == FAR_DB_DROP ||
           (what >= FAR_SW_LIST && what <= FAR_SW_NOTIFY) ||
           (what >= FAR_SW_WRITE && what <= FAR_SW_FRONT);
}

/**
 * Handle what belongs to the process, or to a page of it that may be gone already.
 * @param pr (FarProcess*)
 * @param in (const IpcIncoming*)
 * @param ok (bool*) false: the process is to end
 * @return (bool) false: it is about a page
 */
static bool of_process(FarProcess* pr, const IpcIncoming* in, bool* ok) {
    const void* m    = in->body;
    const FmAsk* ask = in->id == FM_ASK || in->id == FM_TELL ? m : NULL;
    switch ((FarMessage)in->id) {
    case FM_FETCH:
        *ok = far_fetch(pr, in->serial, m);
        return true;
    case FM_CANCEL:
        far_cancel(pr, in->serial, ((const FmId*)m)->id);
        return true;
    case FM_READ:
        far_read(pr, in->serial, m);
        return true;
    case FM_SOCKET:
        *ok = far_socket(pr, m);
        return true;
    case FM_SW_SAYS:
        *ok = far_sw_said(pr, m);
        return true;
    case FM_TELL:
        if (ask->what != FAR_PORT)
            break;
        *ok = far_port_tell(pr, ask);
        return true;
    case FM_FONT_ASK:
        *ok = sb_fonts_give(pr->process, m, FM_FONT_GIVE);
        return true;
    default:
        break;
    }
    if (!ask || !is_stored(ask->what))
        return false;
    *ok = far_serve(pr, in->serial, ask);
    return true;
}

/**
 * Handle one message, the parts before it being in pr->now.
 * @param pr (FarProcess*)
 * @param in (const IpcIncoming*) whose strings last until it returns
 * @return (bool) false: the process is to end
 */
bool far_handle(FarProcess* pr, const IpcIncoming* in) {
    bool ok = true;
    if (of_process(pr, in, &ok))
        return ok;
    Far* f = far_of(pr, in->serial);
    if (f && in->id == FM_RESULT) {
        const FmResult* r = in->body;
        FarWait* w        = f->waits;
        while (w && w->number != r->number)
            w = w->before;
        if (w) {
            w->result = *r;
            buf_puts(&pr->now, r->text);
            buf_puts(&w->text, buf_str(&pr->now));
            w->done = true;
        }
        return true;
    }
    if (f && !f->leaving)
        return of_page(f, in);
    if (in->id == FM_ASK)
        far_send_process(pr, FM_ANSWER, in->serial, &(FmAnswer){false, S("")});
    return true;
}
