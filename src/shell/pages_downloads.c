#include "pages_priv.h"
#include "os.h"
#include <stdio.h>

/**
 * Return the file name of a download.
 * @param d (const Download*)
 * @return (Str)
 */
static Str file_name(const Download* d) {
    const char* slash = strrchr(d->path, '/');
    return str_c(slash ? slash + 1 : d->path);
}

/**
 * Tell whether a finished file is no longer where it was put.
 * @param d (const Download*)
 * @return (bool)
 */
static bool is_gone(const Download* d) { return d->state == DL_DONE && !os_exists(d->path); }

/**
 * Tell whether there is nothing left to do for a download.
 * @param d (const Download*)
 * @return (bool)
 */
static bool ended(const Download* d) { return d->state != DL_ACTIVE && !dl_asks(d); }

/**
 * Append what there is to know about a download below its name.
 * @param d (const Download*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_facts(const Download* d, Buf* b) {
    char at[16];
    Str host = d->host ? str_c(d->host) : short_host(str_c(d->url));
    if (d->state == DL_ACTIVE && d->queued)
        buf_puts(b, tr_text(S("Waiting for its turn")));
    else if (d->state == DL_ACTIVE) {
        const int n = ranges_busy(d);
        dl_progress(d, b);
        if (n > 1)
            buf_printf(b, tr(" \xC2\xB7 %d connections"), n);
        return;
    }
    if (dl_asks(d)) {
        held_words(d, b);
        host.n = 0;
        if (d->state == DL_HELD) {
            buf_puts(b, S(" \xC2\xB7 "));
            size_text(b, d->got);
        }
    } else if (is_gone(d))
        buf_puts(b, tr_text(S("Moved or deleted")));
    else if (d->state == DL_DONE)
        size_text(b, d->got);
    else if (d->state == DL_CANCELED)
        buf_puts(b, tr_text(S("Canceled")));
    else {
        buf_puts(b, tr_text(S("Failed")));
        if (d->err)
            buf_printf(b, ": %.200s", d->err);
    }
    if (host.n) {
        buf_puts(b, S(" \xC2\xB7 "));
        buf_puts(b, host);
    }
    clock_text(d->when, at);
    buf_printf(b, " \xC2\xB7 %s", at);
}

/**
 * Append a tile with the extension of a file name.
 * @param row (Element*)
 * @param name (Str)
 * @return (void)
 */
static void put_kind(Element* row, Str name) {
    char ext[5] = "";
    size_t dot  = name.n;
    while (dot && name.p[dot - 1] != '.')
        dot--;
    Str e = dot > 1 ? str_sub(name, dot, name.n) : S("");
    if (e.n < sizeof ext)
        for (size_t i = 0; i < e.n; i++) {
            if (!ch_alpha(e.p[i]) && !ch_digit(e.p[i])) {
                ext[0] = 0;
                break;
            }
            ext[i] = (char)(e.p[i] - (e.p[i] >= 'a' && e.p[i] <= 'z' ? 32 : 0));
        }
    Element* k = say(row, T_span, "kind", str_c(*ext ? ext : "FILE"));
    el_set(k, ATOM("aria-hidden"), S("true"));
}

/**
 * Append the row of download i.
 * @param p (Profile*)
 * @param l (Library*)
 * @param i (size_t)
 * @return (void)
 */
static void put_download(Profile* p, Library* l, size_t i) {
    const Download* d = p->dls.p[i];
    bool gone = is_gone(d), ready = d->state == DL_DONE && !gone, held = dl_asks(d);
    Str name   = file_name(d);
    Element* r = listed_row(day_block(l->list, d->when, NULL), gone ? "row gone" : "row");
    set_data(r, "data-i", "%zu", i);
    set_data(r, "data-state", "%d", d->state + (gone ? 10 : 0));
    el_set(r, ATOM("data-path"), str_c(d->path));
    put_kind(r, name);
    Element* t = add(r, T_div, "t");
    Element* n = ready ? put_button(t, "name", "open", "") : add(t, T_span, "name");
    if (!ready)
        el_set(n, A_tabindex, S("-1"));
    n = add(n, T_span, NULL);
    el_set(n, A_dir, S("ltr"));
    say_marked(n, &l->words, name);
    if (d->state == DL_ACTIVE) {
        Element* track = add(t, T_div, "track");
        el_set(track, A_role, S("progressbar"));
        el_set(track, ATOM("aria-label"), tr_text(S("Progress")));
        for (int k = 0; k < DL_BARS; k++)
            add(track, T_div, NULL);
    }
    Buf facts = {0};
    put_facts(d, &facts);
    say(t, T_span, "sub", buf_str(&facts));
    if (held) {
        facts.n = 0;
        held_hint(d, &facts);
        say(t, T_span, d->state == DL_HELD && d->verdict.trick ? "sub bad" : "sub",
            buf_str(&facts));
    }
    buf_free(&facts);
    Element* does = add(r, T_div, "does");
    if (d->state == DL_ACTIVE) {
        if (dl_can_pause(d))
            put_button(does, "flat", "pause", "Pause");
        put_button(does, "flat", "stop", "Cancel");
    } else if (held) {
        put_button(does, "flat", "trash", dl_verb(d, false));
        put_button(does, "flat", "keep", dl_verb(d, true));
    } else if (ready)
        put_button(does, "flat", "show", os_brand.show_file);
    else
        put_button(does, "flat", "again", gone ? "Download Again" : "Try Again");
    if (ended(d))
        put_cross(does, "del", "Remove from this list");
}

/**
 * Return the download a row stands for, or NULL when it is gone from the list.
 * @param p (Profile*)
 * @param row (const Element*)
 * @return (Download*)
 */
static Download* download_of(Profile* p, const Element* row) {
    size_t i = (size_t)num_data(row, "data-i");
    return i < p->dls.n && str_eq(str_c(p->dls.p[i]->path), get_data(row, "data-path"))
               ? p->dls.p[i]
               : NULL;
}

/**
 * Show which parts of a file have come, each as a bar on its track.
 * @param l (Library*) with a page
 * @param d (const Download*)
 * @param track (Element*)
 * @return (void)
 */
static void show_parts(Library* l, const Download* d, Element* track) {
    DlBar part[DL_BARS];
    int n = ranges_bars(d, part), i = 0;
    for (Element* e = el_first_child(&track->n); e; e = el_next_sibling(e), i++) {
        f64 from = i < n ? part[i].from * 100 : 0, to = i < n ? part[i].to * 100 : 0;
        style_inline_table(
            page_style(l->page), e,
            (const CDecl[]){D(inset_inline_start, PCT(from)), D(width, PCT(to - from)), {0}});
    }
}

/**
 * Show how far the running downloads are.
 * @param p (Profile*)
 * @param l (Library*)
 * @return (bool) false when rows have to be made anew, as something began or ended
 */
static bool update_progress(Profile* p, Library* l) {
    if (num_data(l->list, "data-n") != (f64)p->dls.n)
        return false;
    Atom row = ATOM("row");
    Buf b    = {0};
    bool ok  = true;
    for (Node* n = &l->list->n; n && ok; n = node_next(n, &l->list->n)) {
        if (!is_el(n) || !el_has_class((Element*)n, row))
            continue;
        const Download* d = download_of(p, (Element*)n);
        ok                = d && (int)num_data((Element*)n, "data-state") % 10 == d->state;
        if (!ok || d->state != DL_ACTIVE)
            continue;
        Element *sub = part_of((Element*)n, "sub"), *track = el_prev_sibling(sub);
        el_set(track, A_class, d->total > 0 ? S("track") : S("track unknown"));
        if (d->total > 0 && l->page) {
            f64 part = CLAMP((f64)d->got / (f64)d->total, 0, 1) * 100;
            set_data(track, "aria-valuenow", "%.0f", part);
            show_parts(l, d, track);
        }
        b.n = 0;
        put_facts(d, &b);
        node_set_text_content(&sub->n, buf_str(&b));
    }
    buf_free(&b);
    return ok;
}

/**
 * Make all rows anew.
 * @param p (Profile*)
 * @param l (Library*)
 * @return (void)
 */
static void fill(Profile* p, Library* l) {
    bool any = false;
    library_empty(l);
    for (size_t i = p->dls.n; i-- > 0;) {
        const Download* d = p->dls.p[i];
        any |= ended(d);
        if (words_score(&l->words, file_name(d), str_c(d->url)) > 0)
            put_download(p, l, i);
    }
    set_data(l->list, "data-n", "%zu", p->dls.n);
    el_set(l->tools, A_class, any ? S("tools") : S("tools idle"));
    update_progress(p, l);
    if (!l->list->n.first)
        say(l->list, T_p, "dim after",
            library_searching(l) ? S("No download matches.")
                                 : S("Files you download will be listed here."));
}

/**
 * Build about:downloads, the latest first.
 * @param p (Profile*)
 * @param query (Str)
 * @param o (Doc*)
 * @return (void)
 */
void page_downloads(Profile* p, Str query, Doc* o) {
    Library l;
    library_build(o, S("Downloads"), "Search downloads", query, &l);
    put_button(l.tools, "flat", "clear", "Clear List");
    fill(p, &l);
    library_free(&l);
    library_listen(o->page, LIB_DOWNLOADS);
}

/**
 * Take one download or all that have ended off the list; their files stay where they are.
 * @param l (Library*)
 * @param one (const Download*) or NULL
 * @return (void)
 */
static void take_off(Library* l, const Download* one) {
    while (app.dls_removed.n && !library_undo(l->page))
        download_free(vec_pop(&app.dls_removed));
    size_t kept = 0, n = app.prof.dls.n, before = app.dls_removed.n;
    for (size_t i = 0; i < n; i++) {
        Download* d = app.prof.dls.p[i];
        if (ended(d) && (!one || d == one))
            vec_push(&app.dls_removed, d);
        else
            app.prof.dls.p[kept++] = d;
    }
    app.prof.dls.n = kept;
    if (app.dls_removed.n == before)
        return;
    profile_save_downloads(&app.prof);
    char n_text[200];
    snprintf(n_text, sizeof n_text, tr("%zu downloads from this list. The files stay."),
             app.dls_removed.n);
    if (app.dls_removed.n == 1)
        library_say(l, true, "Removed ", file_name(app.dls_removed.p[0]), " from this list");
    else
        library_say(l, true, "Removed ", S(""), n_text);
}

/**
 * Empty the list of all downloads that have ended, for good; the files stay.
 * @return (void)
 */
void pages_downloads_erase(void) {
    size_t kept = 0;
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        if (ended(d))
            download_free(d);
        else
            app.prof.dls.p[kept++] = d;
    }
    app.prof.dls.n = kept;
    while (app.dls_removed.n)
        download_free(vec_pop(&app.dls_removed));
    profile_save_downloads(&app.prof);
    pages_touch(LIB_DOWNLOADS);
}

/**
 * Put back what was taken off the list last.
 * @param l (Library*)
 * @return (void)
 */
static void undo(Library* l) {
    for (size_t i = 0; i < app.dls_removed.n; i++) {
        size_t at = 0;
        while (at < app.prof.dls.n && app.prof.dls.p[at]->when <= app.dls_removed.p[i]->when)
            at++;
        vec_insert(&app.prof.dls, at, app.dls_removed.p[i]);
    }
    app.dls_removed.n = 0;
    profile_save_downloads(&app.prof);
    library_quiet(l);
}

/**
 * Download a file again; the new row takes the place of the old one.
 * @param l (Library*)
 * @param d (Download*)
 * @return (void)
 */
static void again(Library* l, Download* d) {
    app_download_again(d);
    for (size_t i = 0; i < app.prof.dls.n; i++)
        if (app.prof.dls.p[i] == d) {
            vec_remove(&app.prof.dls, i);
            download_free(d);
            break;
        }
    library_quiet(l);
    if (app_front())
        app_front()->dl_open = false;
}

/**
 * Do what a button of the page says.
 * @param l (Library*)
 * @param act (Str)
 * @param row (Element*) around the button, or NULL
 * @return (void)
 */
static void act_on(Library* l, Str act, Element* row) {
    Download* d = row ? download_of(&app.prof, row) : NULL;
    int focused = library_focused_row(l);
    if (str_eq(act, S("clear")))
        take_off(l, NULL);
    else if (str_eq(act, S("undo")))
        undo(l);
    else if (d && str_eq(act, S("open")))
        app_download_open(d);
    else if (d && str_eq(act, S("show")))
        plat_reveal(d->path);
    else if (d && str_eq(act, S("stop")))
        app_download_cancel(d);
    else if (d && str_eq(act, S("pause")))
        app_download_pause(d);
    else if (d && str_eq(act, S("keep")))
        app_download_keep(d);
    else if (d && str_eq(act, S("trash")))
        app_download_delete(d);
    else if (d && str_eq(act, S("again")))
        again(l, d);
    else if (d && str_eq(act, S("del")) && ended(d))
        take_off(l, d);
    pages_touch(LIB_DOWNLOADS);
    fill(&app.prof, l);
    library_focus_row(l, focused);
}

/**
 * Handle an event in about:downloads.
 * @param ev (const LiveEvent*)
 * @return (bool) true: the page has dealt with it
 */
bool downloads_event(const LiveEvent* ev) {
    if (library_event(ev))
        return true;
    Library l;
    bool done = false;
    if (!library_of(ev->page, &l))
        return false;
    if (str_eq(ev->type, S("click")) && ev->act.n) {
        act_on(&l, ev->act, row_of(ev->button));
        done = true;
    } else if ((str_eq(ev->type, S("input")) && ev->target == l.search) ||
               (str_eq(ev->type, S("focus")) && !ev->target))
        fill(&app.prof, &l);
    else if (str_eq(ev->type, S("keydown")) && row_of(ev->target) &&
             (str_eq(ev->key, S("Backspace")) || str_eq(ev->key, S("Delete")))) {
        act_on(&l, S("del"), row_of(ev->target));
        done = true;
    }
    library_free(&l);
    return done;
}

/**
 * Make the rows anew for app.prof.
 * @param l (Library*)
 * @return (void)
 */
static void refill(Library* l) { fill(&app.prof, l); }

/**
 * Follow the downloads.
 * @param p (Page*)
 * @return (void)
 */
void downloads_refresh(Page* p) {
    Library l;
    if (library_of(p, &l) && !update_progress(&app.prof, &l))
        library_refill(&l, refill);
    library_free(&l);
}

/**
 * Append the settings about how many downloads run and how fast.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
void downloads_settings(Profile* p, Doc* o) {
    static const char* const speeds[] = {"No Limit", "100 KB/s", "500 KB/s", "1 MB/s", "5 MB/s"};
    Element* s                        = setting(o, "Downloads at a time");
    choice(s, "dlqueue", 0, !p->set.dl_at_once, "No Limit");
    choice(s, "dlqueue", 1, p->set.dl_at_once == 1, "1");
    choice(s, "dlqueue", 3, p->set.dl_at_once == 3, "3");
    s = setting(o, "Download speed");
    for (int i = 0; i < (int)ARRAY_LEN(speeds); i++)
        choice(s, "dlspeed", i, p->set.dl_speed == i, speeds[i]);
}

/**
 * Do what the address of the settings page asks about downloads.
 * @param p (Profile*)
 * @param q (const Query*)
 * @return (void)
 */
void downloads_action(Profile* p, const Query* q) {
    Str v;
    if ((v = query_get(q, "dlqueue")).n)
        p->set.dl_at_once = (u8)CLAMP(atoi(v.p), 0, 8);
    if ((v = query_get(q, "dlspeed")).n)
        p->set.dl_speed = (u8)CLAMP(atoi(v.p), 0, 4);
}
