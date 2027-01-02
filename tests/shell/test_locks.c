#define FAKE_ENGINE_NO_MAIN
#define TEST_HAS_SHEETS
#include "fake_engine.c"
#include "../../src/shell/palette.h"
#include "../../src/shell/kit.h"
#include "../../src/shell/vault.h"
#include "../../src/shell/window_priv.h"
#include <stdio.h>

static const char* wanted_item;
static int items;

/**
 * Stand in for plat_menu.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param it (const MenuItem*)
 * @param n (int)
 * @return (int) 0 when the wanted item is not there or cannot be chosen
 */
static int answer_menu(Win* w, f32 x, f32 y, const MenuItem* it, int n) {
    items = n;
    for (int i = 0; i < n; i++)
        if (it[i].title && wanted_item && !it[i].disabled && !strcmp(it[i].title, wanted_item))
            return it[i].id;
    return 0;
}

#define plat_menu answer_menu
#include "../../src/shell/spacepage.c"
#undef plat_menu
#include "../test.h"
#include "../scratch.h"
#include <sys/stat.h>
#include <unistd.h>

#define SECRET "hidden-things"

/**
 * Let the App run a few times and lay the window out.
 * @param w (Win*)
 * @return (void)
 */
static void settle(Win* w) {
    for (int i = 0; i < 3; i++)
        app_pump(1);
    win_frame(w, now_ms());
    chrome_layout(w);
    chrome_settle(w);
}

/**
 * Open a site in a tab of the space on show, with a title that names it.
 * @param w (Win*)
 * @param host (const char*)
 * @return (Tab*)
 */
static Tab* site(Win* w, const char* host) {
    char u[80];
    snprintf(u, sizeof u, "https://%s.example/", host);
    Tab* t = win_open(w, str_c(u), true, -1);
    settle(w);
    const PageHost* h = t->page ? fake_host(t->page) : NULL;
    if (h) {
        snprintf(u, sizeof u, "About %s", host);
        h->title(h->ud, str_c(u));
    }
    return t;
}

/**
 * Tell whether a control of the window, or one below it, says something.
 * @param w (Win*)
 * @param h (HitId) kind H_NONE: the window
 * @param what (const char*)
 * @param depth (int)
 * @return (bool)
 */
static bool named(Win* w, HitId h, const char* what, int depth) {
    HitIds kids = {0};
    Buf b       = {0};
    if (h.kind) {
        ax_name(w, h, &b);
        ax_text(w, h, &b);
    }
    bool found = str_find(buf_str(&b), str_c(what)) >= 0;
    buf_free(&b);
    if (depth < 8)
        ax_kids(w, h, &kids);
    for (size_t i = 0; i < kids.n && !found; i++)
        found = named(w, kids.p[i], what, depth + 1);
    vec_free(&kids);
    return found;
}

/**
 * Tell whether the command bar offers a tab of the second space when something is searched for.
 * @param w (Win*)
 * @param what (const char*)
 * @return (bool)
 */
static bool offered(Win* w, const char* what) {
    omni_clear(&w->omni);
    bar_offer(w, str_c(what));
    bool found = false;
    for (int i = 0; i < w->omni.n; i++)
        for (size_t k = 0; w->omni.s[i].kind == SUG_TAB && k < w->tabs.n; k++)
            found |= w->tabs.p[k]->id == w->omni.s[i].tab && w->tabs.p[k]->space == 1;
    omni_clear(&w->omni);
    return found;
}

/**
 * Tell whether something in the window tells what is behind the lock.
 * @param w (Win*)
 * @return (bool)
 */
static bool leaks(Win* w) {
    settle(w);
    HitIds rows = {0};
    folders_rows(w, &rows);
    bool any = rows.n || tabs_count(w, true) || tabs_count(w, false) || favs_count(w, true) ||
               named(w, (HitId){0, 0}, SECRET, 0) || offered(w, SECRET) ||
               str_find(str_c(win_tab(w)->title), S(SECRET)) >= 0 ||
               str_find(str_c(win_tab(w)->url), S(SECRET)) >= 0;
    for (size_t i = 0; i < w->tabs.n; i++)
        any |= win_layer(w->tabs.p[i]) != L__N || (tab_shut(w->tabs.p[i]) && w->tabs.p[i]->thumb);
    if (any)
        fprintf(stderr, "  shows: rows %d, tabs %d, favorites %d, name %d, bar %d\n", (int)rows.n,
                tabs_count(w, true) + tabs_count(w, false), favs_count(w, true),
                named(w, (HitId){0, 0}, SECRET, 0), offered(w, SECRET));
    vec_free(&rows);
    return any;
}

/**
 * Tell whether a file of the profile holds something.
 * @param dir (const char*)
 * @param name (const char*)
 * @param what (const char*)
 * @return (bool)
 */
static bool written(const char* dir, const char* name, const char* what) {
    char path[200], line[8192];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE* f    = fopen(path, "r");
    bool found = false;
    while (f && fgets(line, sizeof line, f))
        found |= strstr(line, what) != NULL;
    if (f)
        fclose(f);
    return found;
}

/**
 * Make a second space with a lock and something in it, and shut it.
 * @param w (Win*)
 * @return (void)
 */
static void make(Win* w) {
    site(w, "ordinary");
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Work"))});
    spaces_changed();
    space_select(w, 1);
    locks_set(w, 1, 5);
    Tab* a = site(w, SECRET "-a");
    tab_pin(a, true);
    tab_pin(site(w, SECRET "-b"), true);
    folder_new(w, win_tab(w));
    win_insert_text(w, S(SECRET " folder"));
    win_edit(w, "insertNewline");
    site(w, SECRET "-c");
    settle(w);
    a->thumb = surface_new(4, 4);
    CHECK(named(w, (HitId){0, 0}, SECRET, 0) && !w->cover);
    space_select(w, 0);
    CHECK(offered(w, SECRET));
    space_select(w, 1);
}

/**
 * Test that a space shuts, what shows then, and that only the owner opens it.
 * @param w (Win*)
 * @return (void)
 */
static void shuts(Win* w) {
    Tab* was = win_base(w);
    win_command(w, CMD_LOCK_SPACE);
    CHECK(space_shut(1) && w->cover && win_tab(w) == w->cover && was->page);
    CHECK(!leaks(w));
    CHECK_STR(str_c(win_tab(w)->url), S("about:locked"));
    CHECK(!panes_aim(w, 1100, 400, .35f) && !w->panes.at);
    space_select(w, 0);
    CHECK(!w->cover && !offered(w, SECRET) && !named(w, (HitId){0, 0}, SECRET, 0));
    CHECK(tabs_count(w, false) > 0);
    space_select(w, 1);
    CHECK(w->cover && !leaks(w));
    secret_stand_in.owner = false;
    secret_stand_in.asked = 0;
    win_command(w, CMD_LOCK_SPACE);
    settle(w);
    CHECK(secret_stand_in.asked == 1 && w->cover && !leaks(w));
    CHECK(strstr(secret_stand_in.why, "Work") && !strstr(secret_stand_in.why, SECRET));
    settle(w);
    CHECK(secret_stand_in.asked == 1);
    secret_stand_in.owner = true;
    win_command(w, CMD_LOCK_SPACE);
    settle(w);
    CHECK(!w->cover && win_tab(w) == was && tabs_count(w, true) == 2);
    CHECK(named(w, (HitId){0, 0}, SECRET, 0));
}

/**
 * Test that a space that shuts also stops what only sounds, and what records.
 * @param w (Win*)
 * @return (void)
 */
static void hushes(Win* w) {
    Tab* heard = site(w, SECRET "-radio");
    Tab* call  = site(w, SECRET "-call");
    AvInfo* av = fake_media(heard->page);
    *av        = (AvInfo){.audio = true, .volume = 1};
    const PageHost* h = fake_host(heard->page);
    h->media(h->ud);
    h = fake_host(call->page);
    h->capture(h->ud, PERM_BIT(PERM_CAMERA) | PERM_BIT(PERM_MICROPHONE));
    const int stops = fake_permits.stops;
    settle(w);
    CHECK(!av->paused && fake_permits.stops == stops);
    win_command(w, CMD_LOCK_SPACE);
    settle(w);
    CHECK(space_shut(1) && av->paused);
    CHECK(fake_permits.stops > stops &&
          fake_permits.stopped == (PERM_BIT(PERM_CAMERA) | PERM_BIT(PERM_MICROPHONE)));
    const CaptureWish film = {.what = PERM_CAMERA};
    CHECK(!h->record(call, &film));
    h->capture(h->ud, 0);
    win_command(w, CMD_LOCK_SPACE);
    settle(w);
    CHECK(!space_shut(1));
    win_close_tab(w, tabs_find(w, call));
    win_close_tab(w, tabs_find(w, heard));
    settle(w);
}

/**
 * Test that a space shuts when it was not used for long enough, and stays open while it is.
 * @param w (Win*)
 * @return (void)
 */
static void waits(Win* w) {
    Space* s = &app.prof.set.spaces.p[1];
    s->used  = wall_ms() - 4.9 * 60000;
    settle(w);
    CHECK(!w->cover && app_pump(1) < now_ms() + 7000);
    win_wheel(w, 400, 400, 0, -10, (Mods){0});
    CHECK(s->used > wall_ms() - 1000);
    s->used = wall_ms() - 4.9 * 60000;
    win_mouse_move(w, 400, 400, (Mods){0}, 400, 400);
    CHECK(s->used > wall_ms() - 1000);
    s->used = wall_ms() - 5.1 * 60000;
    settle(w);
    CHECK(w->cover && !leaks(w));
    locks_ask(1);
    settle(w);
    CHECK(!w->cover);
    s->used = wall_ms() + 1e9;
    settle(w);
    CHECK(s->used <= wall_ms());
    app.in_page++;
    locks_all();
    CHECK(!w->cover);
    app.in_page--;
    settle(w);
    CHECK(w->cover && !leaks(w));
}

/**
 * Test what can be done in a window whose space is shut.
 * @param w (Win*)
 * @return (void)
 */
static void refuses(Win* w) {
    static const int cmds[] = {CMD_CLOSE_TAB, CMD_PIN,        CMD_FAV,         CMD_NEW_TAB,
                               CMD_SOURCE,    CMD_TIDY,       CMD_FOLDER_TAB,  CMD_MOVE_TAB_WINDOW,
                               CMD_NEXT_TAB,  CMD_FOLDER_NEW, CMD_CLEAR_SPACE, CMD_FIND,
                               CMD_REOPEN,    CMD_SPLIT,      CMD_DUP_TAB,     CMD_BOOKMARK,
                               CMD_TAB_1,     CMD_RELOAD};
    size_t n                = w->tabs.n;
    bool ck;
    for (size_t i = 0; i < ARRAY_LEN(cmds); i++) {
        CHECK(!win_command_enabled(w, cmds[i], &ck));
        win_command(w, cmds[i]);
        CHECK(w->cover && w->tabs.n == n && !leaks(w));
    }
    CHECK(app.wins.n == 1 && strstr(w->toast.text, "locked"));
    for (f32 y = 5; y < 800; y += 9) {
        win_mouse_move(w, 100, y, (Mods){0}, 100, y);
        win_mouse_down(w, 100, y, 0, 1, (Mods){0}, 100, y);
        win_mouse_up(w, 100, y, 0, 1, (Mods){0}, 100, y);
        settle(w);
        if (!w->cover)
            space_select(w, 1);
        CHECK(w->cover && w->tabs.n == n && !leaks(w));
    }
    win_focus(w, FOCUS_PAGE);
    wanted_item = "Remove Space, Keep Its Tabs";
    space_menu(w, 1, 0, 0);
    CHECK(space_count() == 2 && items == 1);
    locks_set(w, 1, 0);
    CHECK(space_shut(1));
    wanted_item = "Unlock\xE2\x80\xA6";
    space_menu(w, 1, 0, 0);
    settle(w);
    CHECK(!space_shut(1));
    wanted_item = "Lock Now";
    space_menu(w, 1, 0, 0);
    CHECK(space_shut(1) && !leaks(w));
}

/**
 * Test the command bar over a shut space: it opens and closes, tells nothing, and an address goes
 * to a space that can be seen, or nowhere.
 * @param w (Win*) with the shut space on show
 * @return (void)
 */
static void bar_over(Win* w) {
    size_t n = w->tabs.n;
    bool ck;
    CHECK(win_command_enabled(w, CMD_BAR, &ck));
    win_command(w, CMD_BAR);
    CHECK(w->cover && w->focus == FOCUS_ADDR && palette_on(w) && !leaks(w));
    win_insert_text(w, S(SECRET));
    for (size_t i = 0; i < w->palette->list.rows.n; i++) {
        const int kind = w->palette->list.rows.p[i].kind;
        CHECK(kind != SEEK_TAB && kind != SEEK_FOLDER && kind != SEEK_PAGE);
    }
    win_command(w, CMD_BAR);
    CHECK(w->cover && palette_on(w) && !leaks(w));
    win_focus(w, FOCUS_PAGE);
    CHECK(w->cover && w->focus == FOCUS_PAGE && w->tabs.n == n && !leaks(w));

    app.prof.set.spaces.p[0].lock = 5;
    CHECK(space_shut(0));
    win_command(w, CMD_BAR);
    win_insert_text(w, S("somewhere.example"));
    win_edit(w, "insertNewline");
    CHECK(w->cover && w->tabs.n == n && strstr(w->toast.text, "locked"));
    app.prof.set.spaces.p[0].lock = 0;
    win_command(w, CMD_BAR);
    win_insert_text(w, S("somewhere.example"));
    win_edit(w, "insertNewline");
    settle(w);
    CHECK(!w->cover && w->space == 0 && w->tabs.n == n + 1);
    win_command(w, CMD_CLOSE_TAB);
    space_select(w, 1);
    settle(w);
    CHECK(w->cover);
}

/**
 * Test what comes from outside, and pages that go on behind the lock.
 * @param w (Win*) with the shut space on show
 * @return (void)
 */
static void behind(Win* w) {
    Tab* t = win_open(w, S("https://from-mail.example/"), true, -1);
    settle(w);
    CHECK(!w->cover && w->space == 0 && t->space == 0 && win_tab(w) == t);
    space_select(w, 1);
    win_navigate(w, S("https://typed.example/"));
    settle(w);
    CHECK(!w->cover && w->space == 0);
    CHECK_STR(str_c(win_tab(w)->url), S("https://typed.example/"));
    Tab* b = NULL;
    for (size_t i = 0; i < w->tabs.n; i++)
        if (strstr(w->tabs.p[i]->url, SECRET "-c"))
            b = w->tabs.p[i];
    CHECK(b && b->page);
    const PageHost* h = fake_host(b->page);
    h->title(h->ud, S("New in " SECRET));
    CHECK(h->open(h->ud, S("https://" SECRET ".example/more"), S(""), true) != NULL);
    settle(w);
    CHECK(w->space == 0 && !named(w, (HitId){0, 0}, SECRET, 0) && !offered(w, SECRET));
    CHECK(h->dialog(h->ud, 1, S(SECRET), S(""), NULL) == 0 && w->space == 0);
    space_select(w, 1);
    CHECK(w->cover && !leaks(w));
    h = fake_host(b->page);
    h->close(h->ud);
    settle(w);
    CHECK(w->cover && !leaks(w) && w->space == 1);
    Win* second = win_new(NULL, true);
    CHECK(second->space == 0 && !second->cover);
    space_select(second, 1);
    CHECK(second->cover && !leaks(second));
    CHECK_STR(str_c(second->tabs.p[second->active]->url), S("about:newtab"));
    locks_ask(1);
    settle(w);
    CHECK(!second->cover && !w->cover);
    locks_all();
    CHECK(second->cover && w->cover && !leaks(w) && !leaks(second));
    win_free(second);
    app.front = w;
}

/**
 * Test that the files of the profile do not say what is there, and that it is there all the same
 * after a restart, shut.
 * @param w (Win*)
 * @param dir (const char*)
 * @return (Win*)
 */
static Win* restart(Win* w, const char* dir) {
    static const char* const files[] = {"session", "history", "settings"};
    size_t n                         = w->tabs.n;
    app_save_session();
    app_free();
    for (size_t i = 0; i < ARRAY_LEN(files); i++)
        CHECK(!written(dir, files[i], SECRET));
    CHECK(written(dir, "session", "ordinary") && written(dir, "history", "ordinary"));
    CHECK(written(dir, "session", "sealed") && written(dir, "settings", "space-lock"));
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    CHECK(w->space == 1 && w->cover && w->tabs.n == n && !leaks(w));
    for (size_t i = 0; i < w->tabs.n; i++)
        CHECK(!w->tabs.p[i]->page);
    locks_ask(1);
    settle(w);
    CHECK(!w->cover && w->folders.list.n == 1 && tabs_count(w, true) == 2 && win_tab(w)->page);
    CHECK(named(w, (HitId){0, 0}, SECRET, 0));
    return w;
}

/**
 * Put text into a file of the profile.
 * @param dir (const char*)
 * @param name (const char*)
 * @param text (const char*)
 * @return (void)
 */
static void put_file(const char* dir, const char* name, const char* text) {
    char path[200];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE* f = fopen(path, "w");
    CHECK(f && fputs(text, f) >= 0);
    if (f)
        fclose(f);
}

/**
 * Test that a key which cannot be opened for now is not replaced: the session would be lost.
 * @param dir (const char*)
 * @return (void)
 */
static void key_that_cannot_be_read(const char* dir) {
    char path[80];
    Buf box = {0}, none = {0}, out = {0};
    snprintf(path, sizeof path, "%s/session.key", dir);
    session_key_forget();
    secret_stand_in.state = SECRET_NO_STORE;
    CHECK(session_seal(dir, S("words"), &box));
    session_key_forget();
    if (scratch_lock(path, true))
        CHECK(!session_seal(dir, S("more"), &none) && !none.n);
    scratch_lock(path, false);
    session_key_forget();
    CHECK(session_unseal(dir, buf_str(&box), &out));
    CHECK_STR(buf_str(&out), S("words"));
    secret_stand_in.state = SECRET_OK;
    session_key_forget();
    buf_free(&box);
    buf_free(&none);
    buf_free(&out);
}

/**
 * Test sealing, with other keys and with what was changed or cut.
 * @return (void)
 */
static void seals(void) {
    char dir[] = "/tmp/cbsealXXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    Buf box = {0}, again = {0}, out = {0};
    CHECK(!session_unseal(dir, S("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), &out));
    for (size_t n = 1; n < 70; n++) {
        char text[80];
        memset(text, 'x', sizeof text);
        box.n = out.n = again.n = 0;
        CHECK(session_seal(dir, str_n(text, n), &box) && session_seal(dir, str_n(text, n), &again));
        CHECK(!str_eq(buf_str(&box), buf_str(&again)));
        CHECK(session_unseal(dir, buf_str(&box), &out) && str_eq(buf_str(&out), str_n(text, n)));
    }
    Str whole = buf_str(&out);
    char text[80];
    memcpy(text, whole.p, whole.n);
    whole.p = text;
    for (size_t i = 0; i < box.n; i++) {
        char c = box.p[i];
        for (int k = 0; k < 4; k++) {
            out.n    = 0;
            box.p[i] = "A=\n\x80"[k];
            CHECK(!session_unseal(dir, buf_str(&box), &out) || str_eq(buf_str(&out), whole));
        }
        box.p[i] = c;
        out.n    = 0;
        CHECK(!session_unseal(dir, str_n(box.p, i), &out) && !out.n);
    }
    session_key_forget();
    put_file(dir, "session.key", "short");
    secret_stand_in.locks.n = 0;
    CHECK(!session_unseal(dir, buf_str(&box), &out));
    box.n = 0;
    CHECK(session_seal(dir, S("t"), &box) && session_unseal(dir, buf_str(&box), &out));
    CHECK(!session_seal(NULL, S("t"), &box));
    key_that_cannot_be_read(dir);
    buf_free(&box);
    buf_free(&again);
    buf_free(&out);
    CHECK(scratch_free(dir));
}

/**
 * Test files that are damaged: what can be read is there, and nothing breaks.
 * @param dir (const char*)
 * @return (void)
 */
static void damaged(const char* dir) {
    app_save_session();
    app_free();
    if (secret_stand_in.locks.n)
        secret_stand_in.locks.p[0] ^= 1;
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    CHECK(app.wins.n == 1 && app.wins.p[0]->tabs.n > 0);
    settle(app.wins.p[0]);
    app_free();
    put_file(dir, "settings",
             "space\tA\t0\nspace\tB\t1\nspace-lock\t0\t99999999\nspace-lock\t1\t-4\n"
             "space-lock\t7\t5\nspace-lock\t1\t\nfav\t-1 https://f.example/\tF\n");
    put_file(dir, "session",
             "sealed\tAAAA\nw\t0\t0\t900\t700\t0\nsealed\t\nsealed\nsealed\t====\n"
             "t\thttps://o.example/\tO\n+\t0\t0\t-1\t5\t\n");
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    settle(w);
    CHECK(app.prof.set.spaces.p[0].lock == LOCK_MAX && !app.prof.set.spaces.p[1].lock);
    CHECK(w->cover && w->space == 0 && !leaks(w));
    locks_set(w, 1, 5);
    locks_shut(1);
    Tab* t = win_open(w, S("https://nowhere.example/"), true, -1);
    settle(w);
    CHECK(t && w->cover && !leaks(w));
    locks_ask(0);
    settle(w);
    CHECK(!w->cover && win_tab(w) == t);
}

/**
 * Swipe a little towards the next space and add up the picture of its lists.
 * @param w (Win*)
 * @return (u64)
 */
static u64 swiped(Win* w) {
    if (chrome_hit(w, 100, 300).kind == H_PAGE) {
        win_command(w, CMD_SIDEBAR);
        settle(w);
    }
    win_fingers(w, 100, 300, 0, 0, (Mods){0}, WHEEL_BEGIN);
    win_fingers(w, 100, 300, 60, 0, (Mods){0}, WHEEL_MOVE);
    const Surface* p = w->swipe.pic[2];
    CHECK(p != NULL);
    u64 sum = 14695981039346656037u;
    for (int i = 0; p && i < p->stride * p->h; i++)
        sum = (sum ^ p->px[i]) * 1099511628211u;
    swipe_drop(w);
    settle(w);
    return sum;
}

/**
 * Test a named folder in a folder and a pinned view of two pages behind the lock: neither a swipe
 * nor the session file tells of them, and they are the same after a restart.
 * @param w (Win*) with the second space open and on show
 * @param dir (const char*)
 * @return (Win*)
 */
static Win* nested(Win* w, const char* dir) {
    Tab *a = site(w, SECRET "-v"), *b = site(w, SECRET "-w");
    tab_pin(a, true);
    CHECK(split_add(w, a, b, EDGE_BOTTOM, false));
    win_select(w, tabs_find(w, a));
    folder_new(w, a);
    win_insert_text(w, S(SECRET " inner"));
    win_edit(w, "insertNewline");
    Folder *in = a->folder, *out = w->folders.list.p[0];
    CHECK(in && in != out && folder_nest(w, in, out));
    tab_name_set(a, S(SECRET " name"));
    settle(w);
    space_select(w, 0);
    u64 open = swiped(w);
    locks_shut(1);
    u64 shut = swiped(w);
    CHECK(open != shut && !w->cover && w->space == 0);
    size_t n = w->tabs.n, folders = w->folders.list.n;
    app_save_session();
    app_free();
    CHECK(!written(dir, "session", SECRET) && !written(dir, "session", "split\t") &&
          !written(dir, "session", "up\t") && !written(dir, "session", "name\t"));
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    settle(w);
    CHECK(w->tabs.n == n && w->folders.list.n == folders && swiped(w) == shut);
    space_select(w, 1);
    CHECK(w->cover && !leaks(w));
    locks_ask(1);
    settle(w);
    a = win_tab(w);
    CHECK(!w->cover && split_count(a) == 2 && split_head(a)->folder && split_head(a)->folder->up);
    CHECK(named(w, (HitId){0, 0}, SECRET " name", 0) || a->name || split_tab(a, 1)->name);
    split_apart(a);
    return w;
}

/**
 * Do one random thing.
 * @param w (Win*)
 * @param r (int) below 15
 * @return (void)
 */
static void shake(Win* w, int r) {
    static const int cmds[] = {CMD_PIN,        CMD_CLOSE_TAB,  CMD_NEXT_TAB,    CMD_SPLIT,
                               CMD_SPACE_NEXT, CMD_REOPEN,     CMD_LOCK_SPACE,  CMD_FAV,
                               CMD_TAB_1,      CMD_FOLDER_TAB, CMD_SIDEBAR_MODE};
    Tab* t                  = w->tabs.p[(size_t)rand() % w->tabs.n];
    if (r < 4)
        win_command(w, cmds[(size_t)rand() % ARRAY_LEN(cmds)]);
    else if (r == 4 && w->tabs.n < 30 && !w->cover)
        site(w, w->space ? SECRET "-r" : "plain");
    else if (r == 5)
        space_select(w, rand() % space_count());
    else if (r == 6)
        locks_shut(1);
    else if (r == 7 && w->tabs.n > 1)
        win_close_tab(w, rand() % (int)w->tabs.n);
    else if (r == 12 && !w->cover && tab_shown(w, t))
        split_add(w, win_base(w), t, (PaneEdge)(rand() % 4), rand() % 2);
    else if (r == 13)
        win_fingers(w, 100, 300, (f32)(rand() % 200 - 100), (f32)(rand() % 40 - 20), (Mods){0},
                    (WheelPhase)(rand() % (WHEEL_COAST + 1)));
    else if (r == 14 && !w->cover && w->folders.list.n > 1 && w->folders.list.n < 30)
        folder_nest(w, w->folders.list.p[(size_t)rand() % w->folders.list.n],
                    rand() % 3 ? w->folders.list.p[(size_t)rand() % w->folders.list.n] : NULL);
    else {
        f32 x = (f32)(rand() % 260), y = (f32)(rand() % 700);
        if (rand() % 4)
            win_mouse_move(w, x, y, (Mods){0}, x, y);
        else if (rand() % 2)
            win_mouse_down(w, x, y, 0, 1, (Mods){0}, x, y);
        else
            win_mouse_up(w, x, y, 0, 1, (Mods){0}, x, y);
    }
}

/**
 * Do random things; whenever a space is shut nothing may tell what is in it.
 * @param w (Win*)
 * @return (void)
 */
static void anything(Win* w) {
    char* seed = getenv("SEED");
    srand(seed ? (unsigned)atoi(seed) : 3);
    locks_set(w, 0, 0);
    for (int i = 0; i < 3000; i++) {
        int r = rand() % 15;
        shake(w, r);
        while (app.wins.n > 1)
            win_command(app.wins.p[app.wins.p[0] == w], CMD_CLOSE_WINDOW);
        app_pump(1);
        if (!app.wins.n) {
            w = win_new(NULL, true);
            win_resize(w, 1200, 800, 2);
        }
        app_pump(1);
        if ((w->cover != NULL) != space_shut(w->space) || (w->cover && leaks(w)) ||
            w->active >= (int)w->tabs.n || w->active < 0) {
            fprintf(stderr, "  broken at step %d by %d: %d %d %d of %d\n", i, r, w->cover != NULL,
                    space_shut(w->space), w->active, (int)w->tabs.n);
            leaks(w);
            CHECK(false);
            break;
        }
    }
}

/**
 * Test that a shut space without a tab gives the keyboard to the button that opens it.
 * @param w (Win*)
 * @return (void)
 */
static void empty_and_shut(Win* w) {
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Bare")), .lock = 5});
    space_select(w, space_count() - 1);
    CHECK(w->cover && w->focus == FOCUS_PAGE && !w->bar);
}

/**
 * Run every test on one profile.
 * @return (int)
 */
int main(void) {
    char dir[] = "/tmp/cblocksXXXXXX";
    if (!mkdtemp(dir))
        return 1;
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    make(w);
    shuts(w);
    hushes(w);
    waits(w);
    refuses(w);
    bar_over(w);
    behind(w);
    w = restart(w, dir);
    w = nested(w, dir);
    seals();
    damaged(dir);
    anything(app.wins.p[0]);
    empty_and_shut(app.wins.p[0]);
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
