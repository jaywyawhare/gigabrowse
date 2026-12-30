#include "pages_priv.h"
#include "shelf.h"
#include "os.h"
#include <stdio.h>
#include <time.h>

#define SHOWN 400

static const CRule style[] = {
    R(SEL(CLASS("copy")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(12)),
      D(margin, PX(0), PX(-10)), D(padding, PX(8), PX(10)), D(border_radius, PX(8))),
    R(SEL(CLASS("copy"), IS_(hover), OR, CLASS("copy"), IS_(focus_within)),
      D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("copy"), CHILD, CLASS("what")), D(flex, NUM(1)), D(min_width, NUM(0)), ELLIPSIS),
    R(SEL(CLASS("copy"), CHILD, CLASS("glyph")), D(flex, KW(none)), D(color, GREY)),
    R(SEL(CLASS("tab")), D(padding, PX(4), PX(10))),
    R(SEL(CLASS("tab"), CHILD, CLASS("what")), D(font_weight, NUM(400))),
    R(SEL(CLASS("place")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(12)),
      D(margin, PX(28), PX(0), PX(6)), D(padding_bottom, PX(6)), D(border_bottom, HAIR)),
    R(SEL(CLASS("place"), CHILD, TAG(h2)), D(margin, NUM(0)), D(flex, NUM(1))),
    R(SEL(CLASS("does")), D(flex, KW(none)), D(color, GREY), D(font_size, PX(13)),
      D(font_weight, NUM(500)), D(padding, PX(2), PX(8)), D(border_radius, PX(6))),
    R(SEL(CLASS("does"), IS_(hover)), D(background_color, LD(0xe3e3e8, 0x3c3c41)),
      D(color, LD(0x1d1d1f, 0xf1f1f3))),
    R(SEL(CLASS("n")), D(color, GREY), D(margin_inline_start, PX(8)), D(font_weight, NUM(400)),
      D(font_size, PX(13))),
    R(SEL(CLASS("d1")), D(padding_inline_start, PX(34))),
    R(SEL(CLASS("d2")), D(padding_inline_start, PX(58))),
    R(SEL(CLASS("d3")), D(padding_inline_start, PX(82))),
};

const char* const tidy_names[TIDY__N] = {"Never", "After 12 Hours", "After a Day", "After a Week"};

/**
 * Count the tabs of a window that can be brought back.
 * @param w (const SessWin*)
 * @param space (int) or -1
 * @param folder (int) number of the one they are in; -1: any
 * @return (size_t)
 */
static size_t count_tabs(const SessWin* w, int space, int folder) {
    size_t n = 0;
    for (size_t i = 0; i < w->tabs.n; i++) {
        const SessTab* x = &w->tabs.p[i];
        n += (space < 0 || x->space == space) &&
             (folder < 0 || backup_folder(w, (int)i) == folder) && !x->fav &&
             !pages_is_new_tab(str_c(x->url));
    }
    return n;
}

/**
 * Append a number with a word for what is counted.
 * @param b (Buf*)
 * @param n (size_t)
 * @param one (const char*)
 * @param many (const char*)
 * @return (void)
 */
static void put_n(Buf* b, size_t n, const char* one, const char* many) {
    if (!n)
        return;
    if (b->n)
        buf_puts(b, S(", "));
    if (n == 1)
        buf_puts(b, S("one "));
    else {
        put_count(b, n);
        buf_putc(b, ' ');
    }
    buf_puts(b, str_c(n == 1 ? one : many));
}

/**
 * Append when a backup was made.
 * @param b (Buf*)
 * @param when (f64)
 * @return (void)
 */
static void put_when(Buf* b, f64 when) {
    char day[80], at[16];
    f64 today, tomorrow;
    time_t t = (time_t)(when / 1000);
    struct tm tm;
    day_bounds(wall_ms(), &today, &tomorrow);
    os_local_time(t, &tm);
    clock_text(when, at);
    if (when >= today - DAY_MS && when < tomorrow) {
        buf_printf(b, when >= today ? tr("Today, %s") : tr("Yesterday, %s"), at);
        return;
    }
    words_time(day, sizeof day,
               when < today && when >= today - 300 * DAY_MS ? "%A, %d %B, " : "%d %B %Y, ", &tm);
    buf_printf(b, "%s%s", day, at);
}

/**
 * Append what is in a backup.
 * @param b (Buf*) empty
 * @param x (const Backup*)
 * @return (void)
 */
static void put_sum(Buf* b, const Backup* x) {
    size_t tabs = 0, folders = 0;
    for (size_t i = 0; i < x->s.n; i++) {
        tabs += count_tabs(&x->s.p[i], -1, -1);
        folders += x->s.p[i].folders.n;
    }
    put_n(b, x->s.n, "window", "windows");
    put_n(b, x->spaces.n, "space", "spaces");
    put_n(b, folders, "folder", "folders");
    put_n(b, tabs, "tab", "tabs");
    if (b->n && b->p[0] == 'o')
        b->p[0] = 'O';
}

/**
 * Append a link that brings a part of a backup back.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param when (f64)
 * @param k (BackupPart)
 * @param label (const char*)
 * @param what (Str) what it brings back, for those who do not see where the link is
 * @return (void)
 */
static void put_back(Element* parent, const char* cls, f64 when, BackupPart k, const char* label,
                     Str what) {
    char v[64], at[32];
    snprintf(v, sizeof v, "%d %d %d %d", k.win, k.space, k.folder, k.tab);
    snprintf(at, sizeof at, "at=%.0f", when / 1000);
    Element* a = act_link(parent, cls, "backups", "back", str_c(v), str_c(at));
    text(a, str_c(label));
    if (what.n) {
        Buf b = {0};
        buf_puts(&b, str_c(label));
        buf_puts(&b, S(": "));
        buf_puts(&b, what);
        el_set(a, ATOM("aria-label"), buf_str(&b));
        buf_free(&b);
    }
}

typedef struct Show {
    Doc* o;
    const Backup* b;
    int win, left;
} Show;

/**
 * Return how many pages the view of a tab has.
 * @param w (const SessWin*)
 * @param i (int)
 * @return (int) 1 when it is alone
 */
static int in_view(const SessWin* w, int i) {
    for (size_t k = 0; k < w->splits.n; k++)
        for (int j = 0; j < w->splits.p[k].plan.panes; j++)
            if (w->splits.p[k].tab[j] == i)
                return w->splits.p[k].plan.panes;
    return 1;
}

/**
 * Append the row of a tab.
 * @param s (Show*)
 * @param i (int)
 * @param depth (int)
 * @return (void)
 */
static void put_tab(Show* s, int i, int depth) {
    const SessTab* x = &s->b->s.p[s->win].tabs.p[i];
    char cls[16];
    if (x->fav || pages_is_new_tab(str_c(x->url)) || s->left-- <= 0)
        return;
    snprintf(cls, sizeof cls, "copy tab d%d", MIN(depth, 3));
    Element *r = add(s->o->main, T_div, cls), *t = add(r, T_span, "what");
    Str title = str_trim(str_c(x->name ? x->name : x->title));
    text(t, title.n ? title : str_c(x->url));
    if (title.n)
        say(t, T_span, "n", short_host(str_c(x->url)));
    int more = in_view(&s->b->s.p[s->win], i);
    if (more > 1)
        say(t, T_span, "n", more == 2 ? S("beside another page") : S("beside other pages"));
    put_back(r, "does", s->b->when, (BackupPart){s->win, -1, -1, i}, "Bring Back",
             title.n ? title : str_c(x->url));
}

/**
 * Append the folders in a folder, or in none, with their tabs.
 * @param s (Show*)
 * @param space (int)
 * @param up (int) number of the folder, or 0
 * @param depth (int)
 * @return (void)
 */
static void put_folders(Show* s, int space, int up, int depth) {
    const SessWin* w = &s->b->s.p[s->win];
    char cls[16];
    snprintf(cls, sizeof cls, "copy d%d", MIN(depth, 3));
    for (int i = up; i < (int)w->folders.n && depth <= FOLDER_DEPTH; i++) {
        const SessFolder* f = &w->folders.p[i];
        if (f->up != up || f->space != space)
            continue;
        size_t n   = count_tabs(w, -1, i + 1);
        Element* r = add(s->o->main, T_div, cls);
        glyph(r, IC_FOLDER, 16);
        Element* t = say(r, T_span, "what", str_c(f->name));
        Buf b      = {0};
        put_n(&b, n, "tab", "tabs");
        say(t, T_span, "n", buf_str(&b));
        buf_free(&b);
        put_back(r, "does", s->b->when, (BackupPart){s->win, -1, i + 1, -1}, "Bring Back",
                 str_c(f->name));
        put_folders(s, space, i + 1, depth + 1);
        for (int k = 0; k < (int)w->tabs.n; k++)
            if (backup_folder(w, k) == i + 1)
                put_tab(s, k, depth + 1);
    }
}

/**
 * Append what a window has in a space, unless that is nothing.
 * @param s (Show*)
 * @param space (int)
 * @return (void)
 */
static void put_space(Show* s, int space) {
    const SessWin* w = &s->b->s.p[s->win];
    size_t n = count_tabs(w, space, -1), folders = 0;
    for (size_t i = 0; i < w->folders.n; i++)
        folders += w->folders.p[i].space == space;
    if (!n && !folders)
        return;
    Str name = (size_t)space < s->b->spaces.n ? str_c(s->b->spaces.p[space].name) : S("Tabs");
    Buf b    = {0};
    buf_puts(&b, name);
    if (s->b->s.n > 1)
        buf_printf(&b, tr(" in window %d"), s->win + 1);
    Element *h = add(s->o->main, T_div, "place"), *title = say(h, T_h2, NULL, buf_str(&b));
    b.n = 0;
    put_n(&b, n, "tab", "tabs");
    say(title, T_span, "n", buf_str(&b));
    buf_free(&b);
    put_back(h, "does", s->b->when, (BackupPart){s->win, space, -1, -1}, "Bring Back", name);
    if (backup_hides(s->b, space)) {
        say(s->o->main, T_p, "dim", S("This space has a lock, so its tabs are not listed here."));
        return;
    }
    put_folders(s, space, 0, 0);
    for (int i = 0; i < (int)w->tabs.n; i++)
        if (w->tabs.p[i].space == space && backup_folder(w, i) <= 0)
            put_tab(s, i, 0);
}

/**
 * Build the page of one backup.
 * @param when (f64)
 * @param o (Doc*)
 * @return (void)
 */
static void put_one(f64 when, Doc* o) {
    Backup b = {0};
    Buf t    = {0};
    bool ok  = backup_read(when, &b);
    put_when(&t, when);
    Element* m = page_head(o, S("Backup"));
    say(m, T_h1, NULL, buf_str(&t));
    t.n = 0;
    if (ok)
        put_sum(&t, &b);
    say(m, T_p, "dim", ok ? buf_str(&t) : S("There is no such backup, or it cannot be read."));
    Element* row = add(m, T_div, "buttons");
    if (ok)
        put_back(row, "btn", when, (BackupPart){-1, -1, -1, -1}, "Open All in New Windows", S(""));
    link_to(row, "btn alt", S("about:backups"), S("All Backups"));
    Show s = {.o = o, .b = &b, .left = SHOWN};
    for (s.win = 0; ok && s.win < (int)b.s.n; s.win++)
        for (int i = 0; i < SPACE_MAX; i++)
            put_space(&s, i);
    if (s.left < 0) {
        t.n = 0;
        buf_puts(&t, tr_text(S("And ")));
        put_count(&t, (size_t)-s.left);
        buf_puts(&t, tr_text(S(" more tabs, which come back with their space, folder or window.")));
        say(m, T_p, "dim", buf_str(&t));
    }
    buf_free(&t);
    backup_free(&b);
}

/**
 * Build the list of all backups.
 * @param o (Doc*)
 * @return (void)
 */
static void put_all(Doc* o) {
    BackupTimes v = {0};
    Element* m    = page_head(o, S("Backups"));
    backup_times(&v);
    say(m, T_h1, NULL, S("Backups"));
    say(m, T_p, "dim",
        S("Your windows, spaces, folders and tabs are copied every few hours while you use them. "
          "The copies stay on this computer and go after five weeks, but the last three stay."));
    if (!v.n)
        say(m, T_p, "dim", S("There is no copy yet."));
    for (size_t i = 0; i < v.n; i++) {
        Backup b = {0};
        Buf t = {0}, href = {0};
        char at[32];
        bool ok    = backup_read(v.p[i], &b);
        Element *r = add(m, T_div, "copy"), *what = add(r, T_span, "what");
        put_when(&t, v.p[i]);
        buf_printf(&href, "about:backups?at=%.0f", v.p[i] / 1000);
        if (ok)
            link_to(what, NULL, buf_str(&href), buf_str(&t));
        else
            text(what, buf_str(&t));
        t.n = 0;
        put_sum(&t, &b);
        say(what, T_span, "sub", ok ? buf_str(&t) : S("This one is damaged"));
        if (ok)
            text(link_to(r, "does", buf_str(&href), S("")), S("Look"));
        snprintf(at, sizeof at, "%.0f", v.p[i] / 1000);
        text(act_link(r, "does", "backups", "delete", str_c(at), S("")), S("Delete"));
        buf_free(&t);
        buf_free(&href);
        backup_free(&b);
    }
    vec_free(&v);
}

/**
 * Do what the address of the page asks for.
 * @param q (const Query*)
 * @param when (f64) the backup
 * @return (void)
 */
static void act_on(const Query* q, f64 when) {
    Str v = query_get(q, "back");
    if (query_get(q, "delete").n) {
        backup_delete(strtod(query_get(q, "delete").p, NULL) * 1000);
        return;
    }
    ShelfTask t = {.what = TASK_BACKUP, .when = when};
    if (v.n && sscanf(v.p, "%d %d %d %d", &t.v[0], &t.v[1], &t.v[2], &t.v[3]) == 4)
        shelf_ask(t);
}

/**
 * Build about:backups.
 * @param q (const Query*)
 * @param act (bool) do what the address asks for
 * @param o (Doc*)
 * @return (void)
 */
static void page_backups(const Query* q, bool act, Doc* o) {
    Str at   = query_get(q, "at");
    f64 when = at.n ? strtod(at.p, NULL) * 1000 : 0;
    o->more  = style;
    o->nmore = ARRAY_LEN(style);
    if (act)
        act_on(q, when);
    if (when > 0 && when < 1e15)
        put_one(when, o);
    else
        put_all(o);
}

/**
 * Build about:archive, about:backups, about:live, about:sync or about:phone.
 * @param name (Str)
 * @param q (const Query*)
 * @param act (bool) do what the address asks for
 * @param o (Doc*)
 * @return (bool) false when it is another page
 */
bool shelf_build(Str name, const Query* q, bool act, Doc* o) {
    if (str_eq(name, S("archive")))
        page_archive(query_get(q, "q"), o);
    else if (str_eq(name, S("backups")))
        page_backups(q, act, o);
    else if (str_eq(name, S("live")))
        page_live(q, act, o);
    else if (str_eq(name, S("sync")))
        page_sync(o);
    else if (str_eq(name, S("phone")))
        page_phone(o);
    else
        return false;
    return true;
}

/**
 * Append the settings about tabs that are closed or not used.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
void closed_settings(Profile* p, Doc* o) {
    static const char* const keep[] = {"Never", "30 Days", "90 Days", "A Year", "Forever"};
    if (p->incognito)
        return;
    Element *s = setting(o, "Keep closed tabs"), *row = as_el(s->n.parent);
    el_set(row, A_id, S("archive"));
    link_to(say(as_el(row->n.first), T_span, "sub", S("")), "more", S("about:archive"),
            S("Open the archive"));
    for (int i = 0; i < (int)ARRAY_LEN(keep); i++)
        choice_at(s, "archive", "archive", i, p->set.archive == i, keep[i]);
    s   = setting(o, "Close unused tabs");
    row = as_el(s->n.parent);
    el_set(row, A_id, S("tidy"));
    say(as_el(row->n.first), T_span, "sub",
        S("They go to the archive. Never one that is pinned, plays sound, downloads or holds what "
          "you typed."));
    for (int i = 0; i < TIDY__N; i++)
        choice_at(s, "tidy", "tidy", i, p->set.tidy_after == i, tidy_names[i]);
    s = setting(o, "Backups of windows and tabs");
    link_to(s, NULL, S("about:backups"), S("Show Backups"));
    s = setting(o, "The same on your other devices");
    link_to(s, NULL, S("about:sync"), S("Sync"));
    s = setting(o, "Pages and codes from your phone");
    link_to(s, NULL, S("about:phone"), S("Connect a Phone"));
}

/**
 * Do what the settings or the welcome ask for about tabs that are closed or not used.
 * @param p (Profile*)
 * @param q (const Query*)
 * @return (void)
 */
void closed_action(Profile* p, const Query* q) {
    Str v;
    if ((v = query_get(q, "archive")).n) {
        int keep = CLAMP(atoi(v.p), ARCHIVE_NEVER, ARCHIVE_ALWAYS);
        if (keep == ARCHIVE_NEVER)
            shelf_ask((ShelfTask){.what = TASK_NEVER});
        else {
            p->set.archive = (u8)keep;
            archive_kept_changed();
        }
    }
    if ((v = query_get(q, "tidy")).n) {
        p->set.tidy_after = (u8)CLAMP(atoi(v.p), 0, TIDY__N - 1);
        shelf_look();
    }
}
