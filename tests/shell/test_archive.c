#define plat_menu answer_menu
#define plat_dialog answer_dialog
#include "../../src/shell/until.c"
#undef plat_menu
#undef plat_dialog
#define FAKE_ENGINE_NO_MAIN
#include "rows.h"
#include "../scratch.h"
#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>

static char dir[] = "/tmp/cbarchXXXXXX";
static const char* item;
static const char* typed;
static int asked;

/**
 * Stand in for plat_menu: choose the item that begins as wanted.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param it (const MenuItem*)
 * @param n (int)
 * @return (int) 0 when it is not there
 */
int answer_menu(Win* w, f32 x, f32 y, const MenuItem* it, int n) {
    for (int i = 0; item && i < n; i++)
        if (it[i].title && !it[i].disabled && str_starts(str_c(it[i].title), str_c(item)))
            return it[i].id;
    return 0;
}

/**
 * Stand in for plat_dialog: type what is wanted, once, then cancel.
 * @param w (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param mute (bool*)
 * @return (int)
 */
int answer_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out, bool* mute) {
    const char* s = typed;
    typed         = NULL;
    asked++;
    if (s && out)
        buf_puts(out, str_c(s));
    return s != NULL;
}

/**
 * Return the path of a file of the profile, good until the next call.
 * @param name (const char*)
 * @return (const char*)
 */
static const char* at(const char* name) {
    static char path[300];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return path;
}

/**
 * Read a file of the profile.
 * @param name (const char*)
 * @param out (Buf*) empty when there is none; ends with a NUL that is not counted
 * @return (void)
 */
static void slurp(const char* name, Buf* out) {
    FILE* f = fopen(at(name), "rb");
    char b[4096];
    out->n = 0;
    for (size_t n; f && (n = fread(b, 1, sizeof b, f)) > 0;)
        buf_puts(out, (Str){b, n});
    if (f)
        fclose(f);
    buf_putc(out, 0);
    out->n--;
}

/**
 * Replace a file of the profile.
 * @param name (const char*)
 * @param s (Str)
 * @return (void)
 */
static void put(const char* name, Str s) {
    FILE* f = fopen(at(name), "wb");
    CHECK(f && fwrite(s.p, 1, s.n, f) == s.n);
    if (f)
        fclose(f);
}

/**
 * Tell whether a file of the profile has a text.
 * @param name (const char*)
 * @param s (const char*)
 * @return (bool)
 */
static bool has(const char* name, const char* s) {
    Buf b = {0};
    slurp(name, &b);
    bool yes = str_find(buf_str(&b), str_c(s)) >= 0;
    buf_free(&b);
    return yes;
}

/**
 * Tell whether any file of the profile, or of its backups, has a text.
 * @param s (const char*)
 * @param visits (bool) also the history
 * @return (bool)
 */
static bool anywhere(const char* s, bool visits) {
    static const char* const in[] = {".", "backups"};
    bool yes                      = false;
    for (size_t i = 0; i < ARRAY_LEN(in); i++) {
        DIR* d = opendir(at(in[i]));
        for (struct dirent* e; d && (e = readdir(d));) {
            char name[300];
            snprintf(name, sizeof name, "%s/%s", in[i], e->d_name);
            yes |= e->d_type == DT_REG && (visits || strcmp(e->d_name, "history")) && has(name, s);
        }
        if (d)
            closedir(d);
    }
    return yes;
}

/**
 * Open the profile and the windows of its session.
 * @return (Win*) the first one
 */
static Win* begin(void) {
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    win_resize(app.wins.p[0], 1200, 800, 2);
    settle(app.wins.p[0]);
    return app.wins.p[0];
}

/**
 * Quit and start again.
 * @return (Win*)
 */
static Win* restart(void) {
    app_save_session();
    app_free();
    return begin();
}

/**
 * Let the browser look for what is over now.
 * @param w (Win*)
 * @return (void)
 */
static void look(Win* w) {
    usleep(31000);
    app_pump(1);
    shelf_look();
    app_pump(1);
    settle(w);
}

/**
 * Empty the archive and the window.
 * @param w (Win*)
 * @return (void)
 */
static void clean(Win* w) {
    start_over(w);
    archive_clear();
    w->toast.undo = 0;
}

/**
 * Return the entry that was closed last.
 * @return (ClosedTab*)
 */
static ClosedTab* last(void) { return &vec_last(&app.closed); }

/**
 * Find a tab by its address.
 * @param w (const Win*)
 * @param url (const char*)
 * @return (Tab*) NULL when there is none
 */
static Tab* tab_at(const Win* w, const char* url) {
    for (size_t i = 0; i < w->tabs.n; i++)
        if (!strcmp(w->tabs.p[i]->url, url))
            return w->tabs.p[i];
    return NULL;
}

/**
 * Check that closed tabs are there after a restart with all that is known about them, and that
 * Reopen goes on through them, one after the other.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* outliving(Win* w) {
    clean(w);
    Tab* a = win_open(w, S("https://a.example/one"), true, -1);
    win_navigate(w, S("https://a.example/two"));
    settle(w);
    tab_name_set(a, S("My\tname \\ \xC3\xA9"));
    win_close_tab(w, tabs_find(w, a));
    Tab* b = win_open(w, S("https://b.example/"), true, -1);
    tab_pin(b, true);
    folder_add(w, S("Trip"), NULL, w->space, 0, false);
    folder_put(w, w->folders.list.p[0], b);
    win_close_tab(w, tabs_find(w, b));
    win_close_tab(w, tabs_find(w, win_open(w, S("about:settings"), true, -1)));
    CHECK(app.closed.n == 3 && !archive_shows(last()) && !has("archive", "about:settings"));
    f64 when = app.closed.p[0].when;
    w        = restart();
    CHECK(!app.shelf.loaded);
    CHECK(archive_all()->n == 2 && last()->when > 0 && fabs(app.closed.p[0].when - when) < 1);
    CHECK_STR(closed_title(&app.closed.p[0]), S("My\tname \\ \xC3\xA9"));
    CHECK_STR(str_c(last()->path ? last()->path : ""), S("Trip"));
    CHECK(last()->past.pinned);
    win_command(w, CMD_REOPEN);
    settle(w);
    Tab* t = tab_at(w, "https://b.example/");
    CHECK(t && t->pinned && t->folder && !strcmp(t->folder->name, "Trip"));
    CHECK(app.closed.n == 1 && !has("archive", "b.example") && has("archive", "a.example"));
    win_command(w, CMD_REOPEN);
    t = tab_at(w, "https://a.example/two");
    CHECK(t && t->name && page_can_go(t->page, -1) && app.closed.n == 0);
    CHECK(!win_command_enabled(w, CMD_REOPEN, &(bool){false}) && !has("archive", "a.example"));
    return w;
}

/**
 * Check that a folder comes back from an earlier run where it was, with its tree; and one of its
 * tabs alone.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* trees(Win* w) {
    clean(w);
    Tab* t[4];
    open_pins(w, 4, t);
    folder_add(w, S("Out"), NULL, w->space, 0, false);
    Folder* out = w->folders.list.p[0];
    folder_put(w, out, t[0]);
    Folder* in = folder_add(w, S("In"), out, w->space, 0, false);
    folder_put(w, in, t[1]);
    Folder* deep = folder_add(w, S("Deep"), in, w->space, 0, false);
    folder_put(w, deep, t[2]);
    settle(w);
    char before[] = "(a(b(c)))d";
    CHECK(pins_are(w, before) || pins_are(w, "((b(c))a)d") || pins_are(w, "(((c)b)a)d"));
    folder_delete(w, folder_index(w, in));
    settle(w);
    CHECK(last()->folder && closed_tabs(last()) == 2 && !strcmp(last()->path, "Out"));
    w = restart();
    CHECK(archive_all()->n == 1 && w->folders.list.n == 1);
    int id = last()->id;
    CHECK(archive_back(w, id, 1, false, true) || archive_back(w, id, 0, false, true));
    settle(w);
    CHECK(app.closed.n == 1 && closed_tabs(last()) == 1);
    CHECK(archive_back(w, id, -1, false, true) && !archive_back(w, id, -1, false, true));
    settle(w);
    CHECK(w->folders.list.n == 3 && app.closed.n == 0 && sound(w));
    int level = 0;
    for (size_t i = 0; i < w->folders.list.n; i++)
        level = MAX(level, w->folders.list.p[i]->level);
    CHECK(level == 2);
    return w;
}

/**
 * Tell whether an entry has an address that holds a text (ArchivePick).
 * @param c (ClosedTab*)
 * @param ud (void*)
 * @return (bool)
 */
static bool with_url(ClosedTab* c, void* ud) { return str_find(str_c(c->url), str_c(ud)) >= 0; }

/**
 * Check forgetting: gone from the disk at once, back with Undo, by time, and all.
 * @param w (Win*)
 * @return (void)
 */
static void forgetting(Win* w) {
    ClosedList gone = {0};
    clean(w);
    for (int i = 0; i < 10; i++) {
        char url[60];
        snprintf(url, sizeof url, "https://%s.example/%d", i % 2 ? "odd" : "even", i);
        time_shift(i * HOUR_MS, i * HOUR_MS);
        win_close_tab(w, tabs_find(w, win_open(w, str_c(url), true, -1)));
    }
    CHECK(app.closed.n == 10 && has("archive", "odd.example"));
    CHECK(archive_forget(with_url, "odd", &gone) == 5 && gone.n == 5 && app.closed.n == 5);
    CHECK(!anywhere("odd.example", false) && has("archive", "even.example"));
    archive_unforget(&gone);
    CHECK(!gone.n && app.closed.n == 10 && has("archive", "odd.example/7"));
    for (size_t i = 1; i < app.closed.n; i++)
        CHECK(app.closed.p[i - 1].when <= app.closed.p[i].when);
    CHECK(archive_forget_time(wall_ms() - 2.5 * HOUR_MS, INFINITY, &gone) == 3);
    CHECK(!has("archive", "/9") && has("archive", "/6"));
    archive_drop_list(&gone);
    time_shift(0, 0);
    archive_clear();
    CHECK(app.closed.n == 0 && !anywhere("even.example", false));
}

/**
 * Check how long closed tabs are kept, and that there is no archive when the user wants none.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* lengths(Win* w) {
    clean(w);
    win_close_tab(w, tabs_find(w, win_open(w, S("https://old.example/"), true, -1)));
    time_shift(80 * DAY_MS, 80 * DAY_MS);
    look(w);
    win_close_tab(w, tabs_find(w, win_open(w, S("https://new.example/"), true, -1)));
    CHECK(app.closed.n == 2);
    time_shift(91 * DAY_MS, 91 * DAY_MS);
    look(w);
    CHECK(app.closed.n == 1 && !anywhere("old.example", false));
    app.prof.set.archive = ARCHIVE_ALWAYS;
    time_shift(9000 * DAY_MS, 9000 * DAY_MS);
    look(w);
    CHECK(app.closed.n == 1);
    time_shift(0, 0);
    typed = NULL;
    shelf_ask((ShelfTask){.what = TASK_NEVER});
    app_pump(1);
    CHECK(app.closed.n == 1 && app.prof.set.archive == ARCHIVE_ALWAYS);
    typed = "";
    shelf_ask((ShelfTask){.what = TASK_NEVER});
    app_pump(1);
    CHECK(app.closed.n == 0 && app.prof.set.archive == ARCHIVE_NEVER);
    for (int i = 0; i < CLOSED_MAX + 5; i++)
        win_close_tab(w, tabs_find(w, win_open(w, S("https://quiet.example/"), true, -1)));
    CHECK(app.closed.n == CLOSED_MAX && !has("archive", "quiet"));
    w = restart();
    CHECK(archive_all()->n == 0 && app.prof.set.archive == ARCHIVE_NEVER);
    app.prof.set.archive = ARCHIVE_90;
    profile_save_settings(&app.prof);
    archive_kept_changed();
    win_close_tab(w, tabs_find(w, win_open(w, S("https://again.example/"), true, -1)));
    CHECK(has("archive", "again"));
    return w;
}

/**
 * Check that a file cut anywhere, or with nonsense in it, costs at most the damaged entries.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* damage(Win* w) {
    Buf b = {0};
    clean(w);
    for (int i = 0; i < 3; i++) {
        char url[] = "https://a.example/";
        url[8]     = (char)('a' + i);
        win_close_tab(w, tabs_find(w, win_open(w, str_c(url), true, -1)));
    }
    slurp("archive", &b);
    size_t ends[3], n = 0;
    for (size_t i = 0; i + 2 < b.n + 1 && n < 3; i++)
        if (!memcmp(b.p + i, "\nz\n", MIN(b.n - i, (size_t)3)) && i + 3 <= b.n)
            ends[n++] = i + 3;
    CHECK(n == 3 && ends[2] == b.n);
    app_save_session();
    app_free();
    for (size_t cut = 0; cut <= b.n; cut += 7) {
        put("archive", (Str){b.p, cut});
        bool busy;
        CHECK(app_init(dir, false, &busy));
        size_t whole = (cut >= ends[0]) + (cut >= ends[1]) + (cut >= ends[2]);
        CHECK(archive_all()->n == whole);
        app_free();
    }
    static const char bad[] =
        "z\nz\na\na\t\t\t\t\t\nz\na\t5\t0\t0\t0\t\nw\nz\na\tnan\t9\t-9\t99\tx\nw\t0\t0\t0\t0\t0\n"
        "t\thttps://x.example/\tX\nz\na\t1e999\t0\t0\t0\t\nw\t0\t0\t0\t0\t0\nt\tu\tt\nz\n"
        "a\t1.8e12\t77\t-5\t-1\tNo\\nwhere\nw\t0\t0\t0\t0\t9\nspace\t99\nfolder\t0\t0\t0\tF\n"
        "in\t7\nup\t9\nz\na\t1.8e12\t0\t0\t0\t\nw\t0\t0\t0\t0\t0\nt\thttps://good.example/\tG\n"
        "+\t1\t0\t-1\t0\t\nin\t5\ntill\tx\nz\n\0\0a\t";
    put("archive", (Str){bad, sizeof bad - 1});
    w = begin();
    CHECK(archive_all()->n == 2);
    archive_back(w, app.closed.p[0].id, -1, true, true);
    archive_back(w, last()->id, -1, true, true);
    settle(w);
    CHECK(tab_at(w, "https://good.example/") && sound(w) && !has("archive", "x.example"));
    buf_free(&b);
    return w;
}

/**
 * Check that a file which cannot be read is left alone; root can read every file.
 * @param w (Win**)
 * @return (void)
 */
static void unreadable(Win** w) {
    app_save_session();
    app_free();
    chmod(at("archive"), 0);
    *w = begin();
    CHECK(archive_all()->n == 0);
    win_close_tab(*w, tabs_find(*w, win_open(*w, S("https://after.example/"), true, -1)));
    look(*w);
    CHECK(app.closed.n == 1 && has("archive", "after"));
    chmod(at("archive.unreadable-1"), 0600);
    CHECK(has("archive.unreadable-1", "before"));
}

/**
 * Check that a full disk loses nothing, and that a file which cannot be read is left alone.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* no_room(Win* w) {
    clean(w);
    for (int i = 0; i < 20; i++)
        win_close_tab(w, tabs_find(w, win_open(w, S("https://before.example/"), true, -1)));
    Buf old = {0}, now = {0};
    slurp("archive", &old);
    struct rlimit was, full;
    getrlimit(RLIMIT_FSIZE, &was);
    void (*handler)(int) = signal(SIGXFSZ, SIG_IGN);
    full                 = (struct rlimit){.rlim_cur = 60, .rlim_max = was.rlim_max};
    setrlimit(RLIMIT_FSIZE, &full);
    win_close_tab(w, tabs_find(w, win_open(w, S("https://during.example/"), true, -1)));
    CHECK(app.shelf.unsaved && app.closed.n == 21);
    slurp("archive", &now);
    CHECK(str_starts(buf_str(&now), buf_str(&old)));
    win_close_tab(w, tabs_find(w, win_open(w, S("https://during.example/2"), true, -1)));
    setrlimit(RLIMIT_FSIZE, &was);
    signal(SIGXFSZ, handler);
    look(w);
    CHECK(!app.shelf.unsaved && has("archive", "during.example/2") && has("archive", "before"));
    if (geteuid())
        unreadable(&w);
    archive_clear();
    CHECK(!anywhere("before.example", false) && !anywhere("after.example", false));
    buf_free(&old);
    buf_free(&now);
    return w;
}

/**
 * Check that a private window leaves nothing: no entry, no copy, no task.
 * @param w (Win*)
 * @return (void)
 */
static void private_ones(Win* w) {
    clean(w);
    size_t n = app.closed.n;
    private_window(S("https://quokka.example/"));
    app_enter(app_private());
    CHECK(app.prof.incognito && app.wins.n == 1);
    Win* p = app.wins.p[0];
    CHECK(!until_can(p, CMD_KEEP_3) && !until_can(p, CMD_DONE));
    Tab* t = win_open(p, S("https://quokka.example/2"), true, -1);
    win_close_tab(p, tabs_find(p, t));
    app_save_session();
    backup_offer(S("w\t0\nt\thttps://quokka.example/\tq\n"), 0);
    CHECK(!app.closed.n && shelf_run(now_ms()) == INFINITY);
    while (app_private() && app.wins.n)
        win_command(app.wins.p[0], CMD_CLOSE_WINDOW);
    for (int i = 0; i < 100 && app_private(); i++)
        apps_pump(1);
    app_enter(app_home());
    CHECK(app.closed.n == n && !anywhere("quokka", true));
    app_save_session();
    CHECK(!anywhere("quokka", true));
}

/**
 * Return a moment in local time.
 * @param y (int)
 * @param m (int) from 1
 * @param d (int)
 * @param h (int)
 * @return (f64) wall_ms
 */
static f64 local(int y, int m, int d, int h) {
    struct tm tm = {
        .tm_year = y - 1900, .tm_mon = m - 1, .tm_mday = d, .tm_hour = h, .tm_isdst = -1};
    return (f64)mktime(&tm) * 1000;
}

/**
 * Check that a text means a day, or nothing.
 * @param s (const char*)
 * @param want (f64) the midnight at its end; 0: nothing
 * @return (void)
 */
static void means(const char* s, f64 want) {
    f64 got = 0, now = local(2026, 12, 25, 15);
    bool ok = until_parse(str_c(s), now, &got);
    if (ok != (want > 0) || (ok && got != want))
        fprintf(stderr, "  \"%s\" is %.0f, not %.0f\n", s, ok ? got : 0, want);
    CHECK(ok == (want > 0) && (!ok || got == want));
}

/**
 * Check which dates are understood, and how a time is written.
 * @return (void)
 */
static void dates(void) {
    means("tomorrow", local(2026, 12, 27, 0));
    means("today", local(2026, 12, 26, 0));
    means("3", local(2026, 12, 29, 0));
    means("5 days", local(2026, 12, 31, 0));
    means("2 weeks", local(2027, 1, 9, 0));
    means("31 Dec", local(2027, 1, 1, 0));
    means("December 31", local(2027, 1, 1, 0));
    means("until 2 january", local(2027, 1, 3, 0));
    means("31.12.", local(2027, 1, 1, 0));
    means("12/31", local(2027, 1, 1, 0));
    means("2027-01-31", local(2027, 2, 1, 0));
    means("1 Dec", local(2027, 12, 2, 0));
    means("friday", local(2027, 1, 2, 0));
    means("Sat", local(2026, 12, 27, 0));
    means("29 February", local(2028, 3, 1, 0));
    static const char* const bad[] = {"",
                                      " ",
                                      "soon",
                                      "31.2.",
                                      "2020-01-01",
                                      "99999999",
                                      "0x3",
                                      "1 1 1 1",
                                      "-",
                                      "31",
                                      "2199-1-1",
                                      "3 dec 2020",
                                      "Dec",
                                      "5 days days days 7 7 7 7",
                                      "\xF0\x9F\x8D\x8E"};
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        if (strcmp(bad[i], "31"))
            means(bad[i], 0);
    char m[UNTIL_MARK];
    f64 now = local(2026, 12, 25, 15);
    CHECK_STR(str_c(until_mark(day_end(now, 0), now, m)), S("today"));
    CHECK_STR(str_c(until_mark(day_end(now, 3), now, m)), S("3d"));
    CHECK_STR(str_c(until_mark(day_end(now, 700), now, m)), S("100w"));
    CHECK_STR(str_c(until_mark(now - 1, now, m)), S("today"));
    for (int i = 0; i < 400; i++) {
        f64 till = day_end(now, i);
        snprintf(m, sizeof m, i ? i < 100 ? "%dd" : "%dw" : "today", i < 100 ? i : i / 7);
        char got[UNTIL_MARK];
        CHECK_STR(str_c(until_mark(till, now, got)), str_c(m));
    }
    Buf b = {0};
    until_words(day_end(now, 2), now, &b);
    CHECK_STR(buf_str(&b), S("Sunday, 27 December"));
    b.n = 0;
    until_words(day_end(now, 10), now, &b);
    CHECK_STR(buf_str(&b), S("4 January 2027"));
    buf_free(&b);
}

/**
 * Check a tab and a folder that are kept until a day: the menu, a restart, the end, and Undo.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* keeping(Win* w) {
    clean(w);
    Tab* a = win_open(w, S("https://a.example/"), true, -1);
    win_command(w, CMD_KEEP_3);
    settle(w);
    CHECK(a->pinned && a->till == day_end(wall_ms(), 3) && w->toast.text);
    Tab* b = win_open(w, S("https://b.example/"), true, -1);
    item   = "Until a Date";
    typed  = "10 days";
    until_menu(w, (HitId){H_TAB, b->id}, 0, 0);
    CHECK(b->pinned && b->till == day_end(wall_ms(), 10));
    typed = "never ever";
    asked = 0;
    until_menu(w, (HitId){H_TAB, b->id}, 0, 0);
    CHECK(b->till == day_end(wall_ms(), 10) && asked == 2);
    Tab* c = win_open(w, S("https://c.example/"), true, -1);
    tab_pin(c, true);
    Folder* f = folder_add(w, S("Trip"), NULL, w->space, 0, false);
    folder_put(w, f, c);
    item = "Until tomorrow";
    until_menu(w, (HitId){H_FOLDER, f->id}, 0, 0);
    CHECK(f->till == day_end(wall_ms(), 1) && !(c->till > 0));
    win_open(w, S("https://z.example/"), true, -1);
    w = restart();
    a = tab_at(w, "https://a.example/");
    CHECK(a && a->till == day_end(wall_ms(), 3) && w->folders.list.n == 1 &&
          w->folders.list.p[0]->till == day_end(wall_ms(), 1));
    time_shift(2 * DAY_MS, 2 * DAY_MS);
    look(w);
    CHECK(!w->folders.list.n && !tab_at(w, "https://c.example/") && tab_at(w, a->url));
    CHECK(last()->folder && has("archive", "c.example") && w->toast.undo);
    toast_undo(w);
    look(w);
    CHECK(w->folders.list.n == 1 && w->folders.list.p[0]->till == day_end(wall_ms(), 1) &&
          tab_at(w, "https://c.example/"));
    time_shift(4 * DAY_MS, 4 * DAY_MS);
    look(w);
    CHECK(!tab_at(w, "https://a.example/") && tab_at(w, "https://b.example/"));
    Tab* z = tab_at(w, "https://b.example/");
    tab_pin(z, false);
    CHECK(!(z->till > 0));
    win_select(w, tabs_find(w, z));
    size_t n = app.closed.n;
    win_command(w, CMD_DONE);
    CHECK(app.closed.n == n + 1 && !strcmp(last()->url, "https://b.example/"));
    toast_undo(w);
    CHECK(tab_at(w, "https://b.example/") && app.closed.n == n);
    time_shift(0, 0);
    return w;
}

/**
 * Check that what is on show or in use does not go, and that a wrong clock takes nothing.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* waiting(Win* w) {
    clean(w);
    Tab* a = win_open(w, S("https://a.example/"), true, -1);
    tab_keep(w, a, day_end(wall_ms(), 1));
    time_shift(3 * DAY_MS, 3 * DAY_MS);
    look(w);
    CHECK(tab_at(w, "https://a.example/"));
    Tab* b     = win_open(w, S("https://b.example/"), true, -1);
    fake.typed = true;
    look(w);
    CHECK(tab_at(w, "https://a.example/"));
    fake.typed = false;
    fake.holds = true;
    look(w);
    CHECK(tab_at(w, "https://a.example/"));
    fake.holds = false;
    tab_sleep(a);
    CHECK(!a->page);
    fake.typed = true;
    look(w);
    CHECK(tab_at(w, "https://a.example/"));
    fake.typed = false;
    look(w);
    CHECK(!tab_at(w, "https://a.example/") && b);
    tab_keep(w, b, day_end(wall_ms(), 1));
    win_open(w, S("https://c.example/"), true, -1);
    look(w);
    time_shift(400 * DAY_MS, 3 * DAY_MS);
    look(w);
    CHECK(tab_at(w, "https://b.example/"));
    time_shift(3 * DAY_MS + 60, 3 * DAY_MS + 60);
    look(w);
    CHECK(tab_at(w, "https://b.example/"));
    time_shift(4.5 * DAY_MS, 4.5 * DAY_MS);
    look(w);
    time_shift(6 * DAY_MS, 6 * DAY_MS);
    look(w);
    CHECK(!tab_at(w, "https://b.example/"));
    b = win_open(w, S("https://d.example/"), true, -1);
    tab_keep(w, b, day_end(wall_ms(), 1));
    win_open(w, S("https://e.example/"), true, -1);
    app_save_session();
    app_free();
    time_shift(300 * DAY_MS, 6 * DAY_MS);
    w = begin();
    look(w);
    CHECK(tab_at(w, "https://d.example/"));
    time_shift(302 * DAY_MS, 8 * DAY_MS);
    look(w);
    CHECK(!tab_at(w, "https://d.example/"));
    time_shift(0, 0);
    return w;
}

/**
 * Check that a time zone far away changes nothing about when something ends.
 * @param w (Win*)
 * @return (void)
 */
static void zones(Win* w) {
    static const char* const tz[] = {"Pacific/Kiritimati", "America/Los_Angeles", "UTC"};
    const char* was               = getenv("TZ");
    char* keep                    = was ? str_dupz(str_c(was)) : NULL;
    clean(w);
    Tab* a = win_open(w, S("https://a.example/"), true, -1);
    tab_keep(w, a, day_end(wall_ms(), 3));
    win_open(w, S("https://b.example/"), true, -1);
    look(w);
    f64 till = a->till, sure = app.shelf.sure;
    for (size_t i = 0; i < ARRAY_LEN(tz); i++) {
        setenv("TZ", tz[i], 1);
        tzset();
        look(w);
        dates();
        CHECK(tab_at(w, "https://a.example/") && a->till == till && app.shelf.sure == sure);
    }
    if (keep)
        setenv("TZ", keep, 1);
    else
        unsetenv("TZ");
    tzset();
    free(keep);
}

/**
 * Check unused tabs: nothing goes unasked, then those that nobody has looked at for long enough.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* unused(Win* w) {
    clean(w);
    CHECK(!app.prof.set.tidy_after);
    win_open(w, S("https://a.example/"), true, -1);
    Tab* pin = win_open(w, S("https://p.example/"), true, -1);
    tab_pin(pin, true);
    win_open(w, S("https://b.example/"), true, -1);
    win_open(w, S("https://c.example/"), true, -1);
    size_t n = w->tabs.n;
    time_shift(20 * DAY_MS, 20 * DAY_MS);
    look(w);
    CHECK(w->tabs.n == n && app.closed.n == 0);
    app.prof.set.tidy_after = 3;
    profile_save_settings(&app.prof);
    time_shift(5 * DAY_MS, 25 * DAY_MS);
    app.shelf.sure = 0;
    app.shelf.wall = 0;
    look(w);
    CHECK(tab_at(w, "https://a.example/"));
    time_shift(8 * DAY_MS, 28 * DAY_MS);
    look(w);
    CHECK(!tab_at(w, "https://a.example/") && !tab_at(w, "https://b.example/") &&
          tab_at(w, "https://c.example/") && tab_at(w, "https://p.example/") && app.closed.n == 2);
    CHECK(w->toast.undo == 2);
    toast_undo(w);
    look(w);
    CHECK(tab_at(w, "https://a.example/") && tab_at(w, "https://b.example/") && !app.closed.n);
    time_shift(0, 0);
    w = restart();
    CHECK(app.prof.set.tidy_after == 3);
    app.prof.set.tidy_after = 0;
    return w;
}

/**
 * Check that copies are made, thinned out with age, and gone when they are to be forgotten.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* copies(Win* w) {
    BackupTimes v = {0};
    clean(w);
    backup_erase();
    win_open(w, S("https://a.example/"), true, -1);
    for (int h = 0; h < 24 * 50; h += 3) {
        char url[60];
        snprintf(url, sizeof url, "https://h%d.example/", h);
        time_shift(h * HOUR_MS, h * HOUR_MS);
        win_navigate(w, str_c(url));
        app_save_session();
        backup_thin(wall_ms());
    }
    backup_times(&v);
    CHECK(v.n >= 12 && v.n <= BACKUP_MOST);
    f64 now = wall_ms();
    int day = 0, week = 0;
    for (size_t i = 0; i < v.n; i++) {
        CHECK(!i || v.p[i] < v.p[i - 1]);
        CHECK(now - v.p[i] < 36 * DAY_MS);
        day += now - v.p[i] < DAY_MS;
        week += now - v.p[i] < 7.5 * DAY_MS;
    }
    CHECK(day >= 3 && week >= day + 5 && (size_t)week < v.n);
    size_t copies;
    traces_forget(&(Traces){.from = now - DAY_MS, .to = INFINITY, .pages = &(HistList){0}}, false,
                  &copies);
    CHECK(copies == (size_t)day);
    size_t before = v.n;
    v.n           = 0;
    backup_times(&v);
    CHECK(v.n == before - (size_t)day);
    backup_erase();
    v.n = 0;
    backup_times(&v);
    CHECK(!v.n);
    app_save_session();
    time_shift((24 * 50 + 1) * HOUR_MS, (24 * 50 + 1) * HOUR_MS);
    backup_times(&v);
    CHECK(v.n == 1);
    app_save_session();
    time_shift(0, 0);
    vec_free(&v);
    w = restart();
    return w;
}

/**
 * Check bringing back all or parts of a copy next to what is open, with folders in folders.
 * @param w (Win*)
 * @return (void)
 */
static void restoring(Win* w) {
    static const char text[] =
        "backup\t1\nplace\t0\tHome\nplace\t2\tFar\\taway\nw\t0\t0\t900\t700\t1\nspace\t1\n"
        "folder\t0\t0\t0\tOut\nfolder\t0\t0\t1\tIn\nup\t1\nfolder\t1\t0\t0\tOther\n"
        "t\thttps://a.example/\tA\n+\t1\t0\t-1\t0\t\nin\t2\ntill\t5\n"
        "t\thttps://b.example/\tB\n+\t1\t1\t-1\t0\t\nin\t3\n"
        "t\thttps://c.example/\tC\n+\t0\t0\t-1\t5000\t\n"
        "t\tabout:newtab\tN\n+\t0\t0\t-1\t0\t\nz\n";
    Backup b = {0};
    f64 when = floor(wall_ms() / 1000) * 1000;
    char name[60];
    clean(w);
    snprintf(name, sizeof name, "backups/session-%.0f", when / 1000);
    put(name, (Str){text, sizeof text - 1});
    CHECK(backup_read(when, &b) && b.spaces.n == 2 && b.s.n == 1 && b.s.p[0].folders.n == 3);
    size_t n = w->tabs.n;
    CHECK(backup_restore(w, &b, (BackupPart){0, -1, 2, -1}) == 1);
    settle(w);
    CHECK(w->folders.list.n == 1 && !strcmp(w->folders.list.p[0]->name, "In") &&
          w->folders.list.p[0]->shut && w->tabs.n == n + 1 && sound(w));
    Tab* a = tab_at(w, "https://a.example/");
    CHECK(a && a->folder && a->till == day_end(wall_ms(), 1));
    backup_free(&b);
    CHECK(backup_read(when, &b) && backup_restore(w, &b, (BackupPart){0, 1, -1, -1}) == 1);
    settle(w);
    CHECK(space_count() == 2 && w->folders.list.n == 2 && tab_at(w, "https://b.example/") &&
          tab_at(w, "https://b.example/")->space == 1 && sound(w));
    CHECK_STR(space_name(1), S("Far\taway"));
    backup_free(&b);
    CHECK(backup_read(when, &b) && backup_restore(w, &b, (BackupPart){0, -1, -1, 2}) == 1);
    Tab* c = tab_at(w, "https://c.example/");
    CHECK(c && fabs(c->seen - wall_ms()) < 5000);
    backup_free(&b);
    size_t wins = app.wins.n;
    shelf_ask((ShelfTask){.what = TASK_BACKUP, .v = {-1, -1, -1, -1}, .when = when});
    app_pump(1);
    CHECK(app.wins.n == wins + 1 && vec_last(&app.wins)->tabs.n == 3 && space_count() == 2 &&
          vec_last(&app.wins)->folders.list.n == 3 && sound(vec_last(&app.wins)));
    win_command(vec_last(&app.wins), CMD_CLOSE_WINDOW);
    app_pump(1);
    for (size_t cut = 0; cut < sizeof text - 1; cut += 5) {
        put(name, (Str){text, cut});
        CHECK(!backup_read(when, &b));
        backup_free(&b);
    }
    put(name, S("backup\t9\nplace\nw\t0\nup\t4\nin\t3\nt\nfolder\t0\nz\n"));
    if (backup_read(when, &b))
        backup_restore(w, &b, (BackupPart){-1, -1, -1, -1});
    backup_free(&b);
    backup_delete(when);
    CHECK(!backup_read(when, &b));
}

/**
 * Check that a start keeps a copy of the session before it is touched, and that a session without
 * tabs does not push others out.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* at_start(Win* w) {
    BackupTimes v = {0};
    clean(w);
    win_open(w, S("https://precious.example/"), true, -1);
    app_save_session();
    app_free();
    bool busy;
    CHECK(app_init(dir, false, &busy));
    backup_erase();
    app_free();
    w = begin();
    backup_times(&v);
    char name[60];
    CHECK(!v.n);
    app_save_session();
    backup_times(&v);
    CHECK(v.n == 1);
    snprintf(name, sizeof name, "backups/session-%.0f", v.p[0] / 1000);
    CHECK(has(name, "precious"));
    start_over(w);
    time_shift(DAY_MS, DAY_MS);
    app_save_session();
    v.n = 0;
    backup_times(&v);
    CHECK(v.n == 1);
    time_shift(0, 0);
    vec_free(&v);
    return w;
}

/**
 * Measure a full archive: reading it, searching it, and closing a tab.
 * @param w (Win*)
 * @return (Win*)
 */
static Win* large(Win* w) {
    enum { MANY = 10000 };

    Buf b = {0};
    clean(w);
    for (int i = 0; i < MANY; i++)
        buf_printf(&b,
                   "a\t%.0f\t0\t3\t0\t\nw\t0\t0\t0\t0\t0\nspace\t0\n"
                   "t\thttps://site%d.example/a/longer/path/%d\tThe title of page number %d\n"
                   "+\t0\t0\t-1\t0\t\nh\t1\t0\t0\thttps://site%d.example/a/longer/path/%d\nz\n",
                   wall_ms() - (MANY - i) * 6e4, i % 300, i, i, i % 300, i);
    app_save_session();
    app_free();
    put("archive", buf_str(&b));
    buf_free(&b);
    w      = begin();
    f64 t0 = cpu_ms();
    CHECK(archive_all()->n == MANY);
    f64 t1 = cpu_ms();
    Words q;
    words_parse(&q, S("number 777"));
    int found = 0;
    for (size_t i = 0; i < app.closed.n; i++)
        found += closed_score(&app.closed.p[i], &q) > 0;
    f64 t2 = cpu_ms();
    CHECK(found >= 11);
    words_free(&q);
    for (int i = 0; i < 100; i++)
        remember_record(&(SessTab){.url   = str_dupz(S("https://closed.example/")),
                                   .title = str_dupz(S("One more")),
                                   .mate  = -1});
    f64 t3 = cpu_ms();
    printf("archive of %d: read %.1f ms, search %.1f ms, close %.3f ms of processor time\n", MANY,
           t1 - t0, t2 - t1, (t3 - t2) / 100);
    CHECK(app.closed.n == MANY + 100 && !strcmp(last()->url, "https://closed.example/"));
    archive_clear();
    return w;
}

/**
 * Run the tests on a profile of their own.
 * @return (int) 0 when all have passed
 */
int main(void) {
    if (!mkdtemp(dir))
        return 1;
    dates();
    Win* w = begin();
    w      = outliving(w);
    w      = trees(w);
    forgetting(w);
    w = lengths(w);
    w = damage(w);
    w = no_room(w);
    private_ones(w);
    w = keeping(w);
    w = waiting(w);
    zones(w);
    w = unused(w);
    w = copies(w);
    restoring(w);
    w = at_start(w);
    w = large(w);
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
