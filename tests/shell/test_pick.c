#define FAKE_ENGINE_NO_MAIN
#include "fake_engine.c"
int answer_menu(Win* w, f32 x, f32 y, const MenuItem* it, int n);
#define plat_menu answer_menu
#include "../../src/shell/pick_do.c"
#undef plat_menu
#include "../../src/shell/dragout_mac.c"
#include "../../src/shell/access.h"
#include "../../src/shell/kit.h"
#include "../test.h"
#include "../../src/shell/window_priv.h"
#include <unistd.h>

#define CMD_KEY ((Mods){.meta = true})
#define SHIFT_KEY ((Mods){.shift = true})
#define NO_KEY ((Mods){0})

static const char* answer;
static Buf offered;

/**
 * Stand in for plat_menu: note the titles and choose the one that is wanted.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param it (const MenuItem*)
 * @param n (int)
 * @return (int)
 */
int answer_menu(Win* w, f32 x, f32 y, const MenuItem* it, int n) {
    int id    = 0;
    offered.n = 0;
    for (int i = 0; i < n; i++) {
        buf_printf(&offered, "%s|", it[i].title ? it[i].title : "-");
        if (answer && it[i].title && !it[i].disabled && !strcmp(it[i].title, answer))
            id = it[i].id;
    }
    answer = NULL;
    return id;
}

/**
 * Lay the window out and end its animations.
 * @param w (Win*)
 * @return (void)
 */
static void settle(Win* w) {
    chrome_layout(w);
    chrome_settle(w);
}

/**
 * Write down the tabs of a window by the first letter of their hosts: "*" pinned, a digit for the
 * folder, "@" and the space unless it is the first, "+" chosen, "=" in a view, with the next one.
 * @param w (Win*)
 * @return (const char*) until the next call
 */
static const char* look(Win* w) {
    static Buf b;
    b.n = 0;
    for (size_t i = 0; i < w->tabs.n; i++) {
        const Tab* t = w->tabs.p[i];
        Str host     = url_host_of(str_c(t->url));
        buf_printf(&b, "%s%c", i ? " " : "", host.n ? host.p[0] : '-');
        if (t->pinned)
            buf_putc(&b, '*');
        const Folder* f = split_head(t)->folder;
        if (f)
            buf_printf(&b, "%d", folder_index(w, f) + 1);
        if (t->space)
            buf_printf(&b, "@%d", t->space);
        if (t->split)
            buf_putc(&b, '=');
        if (pick_has(w, split_head(t)))
            buf_putc(&b, '+');
    }
    buf_putc(&b, 0);
    b.n--;
    return b.p;
}

/**
 * Check the tabs of a window, and print them when they are not as they should be.
 * @param w (Win*)
 * @param want (const char*) as from look
 * @param line (int)
 * @return (void)
 */
static void is(Win* w, const char* want, int line) {
    const char* got = look(w);
    bool ok         = !strcmp(got, want);
    if (!ok)
        fprintf(stderr, "line %d: \"%s\", not \"%s\"\n", line, got, want);
    CHECK(ok);
}

#undef IS
#define IS(w, want) is(w, want, __LINE__)

/**
 * Check what lies in the stand-in for the clipboard.
 * @param want (const char*)
 * @param line (int)
 * @return (void)
 */
static void clip_is(const char* want, int line) {
    Buf b = {0};
    plat_clip_read(&b);
    bool ok = str_eq(buf_str(&b), str_c(want));
    if (!ok)
        fprintf(stderr, "line %d: clipboard \"" STR_FMT "\"\n", line, STR_ARG(buf_str(&b)));
    CHECK(ok);
    buf_free(&b);
}

#define CLIP(want) clip_is(want, __LINE__)

/**
 * Press, move or release the left button.
 * @param w (Win*)
 * @param what (char) 'd' down, 'm' move, 'u' up
 * @param x (f32)
 * @param y (f32)
 * @param m (Mods)
 * @return (void)
 */
static void mouse(Win* w, char what, f32 x, f32 y, Mods m) {
    if (what == 'd')
        win_mouse_down(w, x, y, 0, 1, m, x, y);
    else if (what == 'u')
        win_mouse_up(w, x, y, 0, 1, m, x, y);
    else
        win_mouse_move(w, x, y, m, x, y);
}

/**
 * Return a point of the row of a tab.
 * @param w (Win*)
 * @param name (char) see look
 * @return (Point)
 */
static Point at(Win* w, char name) {
    settle(w);
    for (int i = 0; i < (int)w->tabs.n; i++)
        if (url_host_of(str_c(w->tabs.p[i]->url)).n &&
            url_host_of(str_c(w->tabs.p[i]->url)).p[0] == name) {
            Rect r = chrome_rect(w, (HitId){H_TAB, i});
            return (Point){r.x + MIN(r.w / 2, 40), r.y + r.h / 2};
        }
    CHECK(!"there is such a tab");
    return (Point){0};
}

/**
 * Click the row of a tab.
 * @param w (Win*)
 * @param name (char)
 * @param m (Mods)
 * @return (void)
 */
static void click_on(Win* w, char name, Mods m) {
    Point p = at(w, name);
    mouse(w, 'm', p.x, p.y, m);
    mouse(w, 'd', p.x, p.y, m);
    mouse(w, 'u', p.x, p.y, m);
}

/**
 * Drag the row of a tab to a point.
 * @param w (Win*)
 * @param name (char)
 * @param to (Point)
 * @return (void)
 */
static void drag_to(Win* w, char name, Point to) {
    Point p = at(w, name);
    mouse(w, 'm', p.x, p.y, NO_KEY);
    mouse(w, 'd', p.x, p.y, NO_KEY);
    for (int i = 1; i <= 8; i++) {
        mouse(w, 'm', p.x + (to.x - p.x) * (f32)i / 8, p.y + (to.y - p.y) * (f32)i / 8, NO_KEY);
        win_frame(w, now_ms());
    }
    mouse(w, 'u', to.x, to.y, NO_KEY);
    settle(w);
}

/**
 * Right-click a tab and choose from the menu.
 * @param w (Win*)
 * @param name (char)
 * @param item (const char*)
 * @return (void)
 */
static void choose(Win* w, char name, const char* item) {
    Point p = at(w, name);
    answer  = item;
    win_mouse_down(w, p.x, p.y, 2, 1, NO_KEY, p.x, p.y);
    CHECK(!answer);
    answer = NULL;
    app_pump(1);
}

/**
 * Take back what the message is about.
 * @param w (Win*)
 * @return (void)
 */
static void undo(Win* w) {
    CHECK(w->toast.undo == UNDO_PICK);
    toast_undo(w);
    app_pump(1);
}

/**
 * Open a new window with tabs that are all loaded; the last one is active.
 * @param names (const char*) a letter for each; those before a "|" are pinned
 * @return (Win*)
 */
static Win* window(const char* names) {
    Win* w    = win_new(NULL, false);
    bool pins = strchr(names, '|') != NULL;
    win_resize(w, 1200, 800, 2);
    for (const char* s = names; *s; s++) {
        if (*s == '|') {
            pins = false;
            continue;
        }
        char url[40];
        snprintf(url, sizeof url, "https://%c.test/", *s);
        Tab* t = win_open(w, str_c(url), true, -1);
        if (pins)
            tab_pin(t, true);
    }
    usleep(50000);
    app_pump(1);
    settle(w);
    return w;
}

/**
 * Close a window.
 * @param w (Win*)
 * @return (void)
 */
static void done(Win* w) {
    win_free(w);
    app_pump(1);
}

/**
 * Tell whether the last announcement holds a text.
 * @param s (const char*)
 * @return (bool)
 */
static bool said(const char* s) { return app.said && strstr(app.said, s); }

/**
 * Add a folder of the first space after its pinned tabs.
 * @param w (Win*)
 * @param name (const char*)
 * @return (Folder*)
 */
static Folder* folder_named(Win* w, const char* name) {
    return folder_add(w, str_c(name), NULL, 0, INT_MAX, false);
}

/**
 * Choose by pointer: with Command one by one, with Shift from one to the other.
 * @return (void)
 */
static void by_pointer(void) {
    Win* w = window("abcdef");
    CHECK(!pick_live(w) && w->focus == FOCUS_PAGE);
    click_on(w, 'b', CMD_KEY);
    IS(w, "a b+ c d e f+");
    CHECK(w->focus == FOCUS_CHROME && said("added. 2 tabs selected"));
    click_on(w, 'd', CMD_KEY);
    click_on(w, 'b', CMD_KEY);
    IS(w, "a b c d+ e f+");
    click_on(w, 'b', SHIFT_KEY);
    IS(w, "a b+ c d e f");
    click_on(w, 'd', SHIFT_KEY);
    IS(w, "a b+ c+ d+ e f");
    click_on(w, 'f', (Mods){.shift = true, .meta = true});
    IS(w, "a b+ c+ d+ e+ f+");
    CHECK(strcmp(w->tabs.p[w->active]->url, "https://f.test/") == 0);
    Buf b = {0};
    ax_name(w, (HitId){H_TAB, 1}, &b);
    CHECK(str_find(buf_str(&b), S("one of 5 selected")) > 0);
    buf_free(&b);
    click_on(w, 'c', NO_KEY);
    IS(w, "a b c d e f");
    CHECK(w->active == 2 && w->focus == FOCUS_PAGE);
    click_on(w, 'a', SHIFT_KEY);
    IS(w, "a+ b+ c+ d e f");
    click_on(w, 'e', NO_KEY);
    IS(w, "a b c d e f");
    CHECK(w->active == 4);
    click_on(w, 'e', CMD_KEY);
    IS(w, "a b c d e+ f");
    click_on(w, 'e', CMD_KEY);
    CHECK(!w->pick.on);
    click_on(w, 'a', CMD_KEY);
    CHECK(win_edit(w, "cancelOperation") && !w->pick.on && w->focus == FOCUS_CHROME);
    CHECK(said("Selection ended"));
    click_on(w, 'a', CMD_KEY);
    win_command(w, CMD_LOCATION);
    IS(w, "a b c d e f");
    done(w);
}

/**
 * Choose by keyboard.
 * @return (void)
 */
static void by_keyboard(void) {
    Win* w = window("ab|cdef");
    access_enter(w, (HitId){H_TAB, 3});
    win_edit(w, "moveDownAndModifySelection");
    IS(w, "a* b* c d+ e+ f");
    CHECK(said("2 tabs selected"));
    win_edit(w, "moveUpAndModifySelection");
    win_edit(w, "moveUpAndModifySelection");
    IS(w, "a* b* c+ d+ e f");
    win_edit(w, "moveToBeginningOfDocumentAndModifySelection");
    IS(w, "a*+ b*+ c+ d+ e f");
    win_edit(w, "moveUpAndModifySelection");
    IS(w, "a*+ b*+ c+ d+ e f");
    win_edit(w, "moveToEndOfDocumentAndModifySelection");
    IS(w, "a* b* c d+ e+ f+");
    win_edit(w, "moveUp");
    IS(w, "a* b* c d e f");
    CHECK(access_at(w).kind == H_TAB && access_at(w).i == 4);
    win_edit(w, "selectAll");
    IS(w, "a*+ b*+ c+ d+ e+ f+");
    CHECK(said("6 tabs selected"));
    win_edit(w, "cancelOperation");
    CHECK(!pick_live(w));
    win_edit(w, "cancelOperation");
    CHECK(w->focus == FOCUS_PAGE);
    win_command(w, CMD_PICK_ALL);
    IS(w, "a*+ b*+ c+ d+ e+ f+");
    done(w);
}

/**
 * Choose folders: their tabs are.
 * @return (void)
 */
static void with_folders(void) {
    Win* w    = window("abc|def");
    Folder* f = folder_named(w, "Box");
    Tab *b = w->tabs.p[1], *c = w->tabs.p[2];
    folder_put(w, f, b);
    folder_put(w, f, c);
    f->shut = false;
    f->a    = 1;
    settle(w);
    IS(w, "a* b*1 c*1 d e f");
    Rect r = folder_rect(w, 0);
    mouse(w, 'd', r.x + 40, r.y + 10, CMD_KEY);
    mouse(w, 'u', r.x + 40, r.y + 10, CMD_KEY);
    IS(w, "a* b*1+ c*1+ d e f+");
    CHECK(!f->shut);
    mouse(w, 'd', r.x + 40, r.y + 10, CMD_KEY);
    mouse(w, 'u', r.x + 40, r.y + 10, CMD_KEY);
    IS(w, "a* b*1 c*1 d e f+");
    f->shut = true;
    f->a    = 0;
    settle(w);
    click_on(w, 'a', CMD_KEY);
    click_on(w, 'e', SHIFT_KEY);
    IS(w, "a*+ b*1+ c*1+ d+ e+ f");
    win_edit(w, "cancelOperation");
    win_select(w, 5);
    access_enter(w, (HitId){H_TAB, 0});
    win_edit(w, "moveDownAndModifySelection");
    IS(w, "a*+ b*1+ c*1+ d e f");
    CHECK(access_at(w).kind == H_FOLDER);
    done(w);
}

/**
 * Close, and bring all back in one step.
 * @return (void)
 */
static void closing(void) {
    Win* w     = window("ab|cdefg");
    int id     = w->tabs.p[4]->id;
    size_t was = app.closed.n;
    click_on(w, 'c', CMD_KEY);
    click_on(w, 'e', CMD_KEY);
    click_on(w, 'b', CMD_KEY);
    IS(w, "a* b*+ c+ d e+ f g+");
    win_command(w, CMD_CLOSE_TAB);
    app_pump(1);
    IS(w, "a* b* d f");
    CHECK(app.closed.n == was + 3 && tab_off(w->tabs.p[1]) && w->active == 3);
    CHECK(!strcmp(w->toast.text, "Closed 4 tabs; the pinned stay in the list"));
    undo(w);
    IS(w, "a* b* c d e f g");
    CHECK(app.closed.n == was && w->tabs.p[4]->id == id && w->active == 6);
    CHECK(!tab_off(w->tabs.p[1]) && w->tabs.p[4]->memo && w->toast.undo == 0);
    CHECK(w->toast.until <= now_ms());
    win_select(w, 4);
    CHECK(w->tabs.p[4]->page);
    click_on(w, 'c', CMD_KEY);
    click_on(w, 'd', CMD_KEY);
    IS(w, "a* b* c+ d+ e+ f g");
    win_command(w, CMD_CLOSE_TAB);
    app_pump(1);
    IS(w, "a* b* f g");
    win_command(w, CMD_REOPEN);
    app_pump(1);
    CHECK(w->tabs.n == 5 && w->pick.step);
    undo(w);
    CHECK(w->tabs.n == 7 && app.closed.n == was);
    for (size_t i = 0; i < w->tabs.n; i++)
        for (size_t k = 0; k < i; k++)
            CHECK(strcmp(w->tabs.p[i]->url, w->tabs.p[k]->url));
    done(w);
    w = window("ab|cdefg");
    win_select(w, 4);
    id = w->tabs.p[4]->id;
    win_command(w, CMD_PICK_ALL);
    win_edit(w, "deleteBackward");
    app_pump(1);
    IS(w, "a* b* -");
    undo(w);
    IS(w, "a* b* c d e f g");
    CHECK(w->active == 4);
    click_on(w, 'g', CMD_KEY);
    fake.holds = true;
    win_command(w, CMD_CLOSE_TAB);
    fake.holds = false;
    app_pump(1);
    CHECK(tabs_find(w, w->tabs.p[4]) == 4 && w->tabs.p[4]->id == id);
    done(w);
}

/**
 * Undo goes back one step after the other, also across windows.
 * @return (void)
 */
static void one_after_another(void) {
    Win* w = window("abcd");
    click_on(w, 'c', CMD_KEY);
    click_on(w, 'd', NO_KEY);
    click_on(w, 'c', CMD_KEY);
    win_command(w, CMD_CLOSE_TAB);
    app_pump(1);
    IS(w, "a b");
    click_on(w, 'a', CMD_KEY);
    win_command(w, CMD_PIN);
    IS(w, "a* b*");
    undo(w);
    IS(w, "a b");
    CHECK(w->toast.undo == UNDO_PICK && strstr(w->toast.text, "Closed 2 tabs"));
    CHECK(win_edit(w, "undo"));
    app_pump(1);
    IS(w, "a b c d");
    CHECK(!w->pick.step && !w->toast.undo);
    click_on(w, 'a', NO_KEY);
    click_on(w, 'b', CMD_KEY);
    win_command(w, CMD_PIN);
    click_on(w, 'c', NO_KEY);
    click_on(w, 'd', CMD_KEY);
    size_t windows = app.wins.n;
    win_command(w, CMD_MOVE_TAB_WINDOW);
    app_pump(1);
    CHECK(app.wins.n == windows + 1);
    Win* other = vec_last(&app.wins);
    undo(other);
    CHECK(app.wins.n == windows);
    undo(w);
    IS(w, "a b c d");
    done(w);
}

/**
 * Pin, unpin, folders and spaces.
 * @return (void)
 */
static void placing(void) {
    Win* w = window("ab|cdefg");
    click_on(w, 'd', CMD_KEY);
    click_on(w, 'a', CMD_KEY);
    win_command(w, CMD_PIN);
    IS(w, "a* b* d* g* c e f");
    CHECK(!strcmp(w->tabs.p[2]->home, "https://d.test/"));
    undo(w);
    IS(w, "a* b* c d e f g");
    CHECK(!w->tabs.p[3]->home);
    click_on(w, 'g', NO_KEY);
    click_on(w, 'a', CMD_KEY);
    click_on(w, 'g', CMD_KEY);
    click_on(w, 'b', CMD_KEY);
    win_command(w, CMD_PIN);
    IS(w, "a b c d e f g");
    undo(w);
    IS(w, "a* b* c d e f g");
    CHECK(w->tabs.p[0]->home && !strcmp(w->tabs.p[0]->home, "https://a.test/"));
    click_on(w, 'e', NO_KEY);
    click_on(w, 'a', CMD_KEY);
    choose(w, 'a', "New Folder with 2 Tabs");
    IS(w, "a*1 e*1 b* c d f g");
    CHECK(w->focus == FOCUS_FOLDER && folder_renaming(w) == w->folders.list.p[0]);
    win_insert_text(w, S("Trip"));
    win_edit(w, "insertNewline");
    CHECK(!strcmp(w->folders.list.p[0]->name, "Trip"));
    click_on(w, 'b', NO_KEY);
    click_on(w, 'g', CMD_KEY);
    click_on(w, 'a', CMD_KEY);
    choose(w, 'g', "Move to \xE2\x80\x9CTrip\xE2\x80\x9D");
    IS(w, "a*1 e*1 b*1 g*1 c d f");
    undo(w);
    IS(w, "a*1 e*1 b* c d f g");
    click_on(w, 'a', NO_KEY);
    click_on(w, 'e', CMD_KEY);
    choose(w, 'e', "Take Out of Folder");
    IS(w, "a* e* b* c d f g");
    CHECK(w->folders.list.n == 1);
    undo(w);
    IS(w, "a*1 e*1 b* c d f g");
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Work")), .color = 1});
    click_on(w, 'b', NO_KEY);
    click_on(w, 'd', CMD_KEY);
    click_on(w, 'a', CMD_KEY);
    choose(w, 'b', "Move to Work");
    IS(w, "e*1 a*@1 b*@1 c f g d@1");
    CHECK(w->space == 0);
    undo(w);
    IS(w, "a*1 e*1 b* c d f g");
    CHECK(!strcmp(tab_url(win_base(w)).p, "https://b.test/"));
    click_on(w, 'd', CMD_KEY);
    choose(w, 'd', "Move to Work");
    win_select(w, (int)w->tabs.n - 1);
    CHECK(w->space == 1);
    undo(w);
    IS(w, "a*1 e*1 b* c d f g");
    CHECK(w->space == 0 && !strcmp(tab_url(win_base(w)).p, "https://d.test/"));
    done(w);
    while (app.prof.set.spaces.n)
        free(vec_pop(&app.prof.set.spaces).name);
}

/**
 * Move to a new window, to another one, and all of a window; and take each back.
 * @return (void)
 */
static void windows(void) {
    Win* w    = window("ab|cde");
    Folder* f = folder_named(w, "Box");
    Tab *a = w->tabs.p[0], *b = w->tabs.p[1];
    folder_put(w, f, a);
    folder_put(w, f, b);
    f->shut    = false;
    f->a       = 1;
    Page* page = w->tabs.p[1]->page;
    size_t n   = app.wins.n;
    click_on(w, 'b', CMD_KEY);
    IS(w, "a*1 b*1+ c d e+");
    click_on(w, 'a', CMD_KEY);
    IS(w, "a*1+ b*1+ c d e+");
    win_command(w, CMD_MOVE_TAB_WINDOW);
    CHECK(app.wins.n == n + 1);
    Win* o = vec_last(&app.wins);
    win_resize(o, 1200, 800, 2);
    IS(w, "c d");
    IS(o, "a*1 b*1 e");
    CHECK(o->tabs.p[1]->page == page && o->active == 2 && !w->folders.list.n);
    CHECK(!strcmp(o->folders.list.p[0]->name, "Box"));
    CHECK(w->toast.undo != UNDO_PICK && w->focus != FOCUS_CHROME);
    undo(o);
    IS(w, "a*1 b*1 c d e");
    CHECK(app.wins.n == n && w->tabs.p[1]->page == page && w->active == 4);
    Win* gone = window("pqr");
    click_on(gone, 'q', NO_KEY);
    click_on(gone, 'p', CMD_KEY);
    win_command(gone, CMD_MOVE_TAB_WINDOW);
    o = vec_last(&app.wins);
    IS(gone, "r");
    win_free(gone);
    app_pump(1);
    size_t left = app.wins.n;
    undo(o);
    CHECK(app.wins.n == left);
    o = vec_last(&app.wins);
    IS(o, "p q");
    done(o);
    Win* z     = window("x|yz");
    Folder* zf = folder_named(z, "Box");
    folder_put(z, zf, z->tabs.p[0]);
    click_on(w, 'c', NO_KEY);
    click_on(w, 'a', CMD_KEY);
    char item[80];
    snprintf(item, sizeof item, "Move to Window \xE2\x80\x9C%s\xE2\x80\x9D",
             *win_base(z)->title ? win_base(z)->title : win_base(z)->url);
    choose(w, 'a', item);
    IS(w, "b*1 d e");
    IS(z, "x*1 a*1 y z c");
    undo(w);
    IS(w, "a*1 b*1 c d e");
    IS(z, "x*1 y z");
    Buf title = {0};
    buf_putc(&title, 'a');
    for (int i = 0; i < 60; i++)
        buf_puts(&title, S("\xD9\x85"));
    set_z(&win_base(z)->title, buf_str(&title));
    click_on(w, 'c', NO_KEY);
    click_on(w, 'a', CMD_KEY);
    choose(w, 'a', "Copy 2 Addresses");
    CHECK(str_find(buf_str(&offered), S("\xD9\x85\xE2\x80\x9D|")) > 0);
    buf_free(&title);
    set_z(&win_base(z)->title, S(""));
    pick_clear(w);
    snprintf(item, sizeof item, "Move to Window \xE2\x80\x9C%s\xE2\x80\x9D", win_base(z)->url);
    win_command(w, CMD_PICK_ALL);
    choose(w, 'a', item);
    CHECK(app.wins.n == n && app.wins.p[n - 1] == z);
    IS(z, "x*1 a*1 b*1 y z c d e");
    undo(z);
    CHECK(app.wins.n == n + 1);
    w = vec_last(&app.wins);
    win_resize(w, 1200, 800, 2);
    IS(w, "a*1 b*1 c d e");
    IS(z, "x*1 y z");
    CHECK(w->tabs.p[1]->page == page);
    done(w);
    done(z);
}

/**
 * Copy addresses, as lines and as a Markdown list.
 * @return (void)
 */
static void copying(void) {
    Win* w = window("abcd");
    set_z(&w->tabs.p[1]->url, S("https://b.test/x_(y)?utm_source=mail&q=1"));
    set_z(&w->tabs.p[1]->title, S("The [big] *one*"));
    set_z(&w->tabs.p[2]->title, S("Sea"));
    set_z(&w->tabs.p[3]->title, S(""));
    win_open(w, S(""), true, -1);
    win_command(w, CMD_PICK_ALL);
    win_command(w, CMD_COPY_URL);
    CLIP("https://a.test/\nhttps://b.test/x_(y)?q=1\nhttps://c.test/\nhttps://d.test/");
    CHECK(!strcmp(w->toast.text, "4 addresses copied"));
    IS(w, "a+ b+ c+ d+ -+");
    win_select(w, 1);
    click_on(w, 'd', CMD_KEY);
    click_on(w, 'c', CMD_KEY);
    choose(w, 'c', "Copy as Markdown List");
    CLIP("- [The \\[big\\] \\*one\\*](https://b.test/x_%28y%29?q=1)\n- [Sea](https://c.test/)\n"
         "- [https://d.test/](https://d.test/)");
    win_edit(w, "copy");
    CLIP("https://b.test/x_(y)?q=1\nhttps://c.test/\nhttps://d.test/");
    win_select(w, 2);
    win_command(w, CMD_COPY_MARKDOWN);
    CLIP("[Sea](https://c.test/)");
    done(w);
}

/**
 * Bookmark, reload, sleep, and split view.
 * @return (void)
 */
static void the_rest(void) {
    Win* w = window("abcd");
    profile_mark_add(&app.prof, S("https://b.test/"), S("Old"), -1);
    size_t n = app.prof.marks.n;
    win_command(w, CMD_PICK_ALL);
    win_command(w, CMD_BOOKMARK);
    CHECK(app.prof.marks.n == n + 3 && !strcmp(w->toast.text, "Bookmarked 3 pages"));
    tabs_place(w, w->tabs.p[0], false, 1);
    undo(w);
    CHECK(app.prof.marks.n == n && profile_mark_find(&app.prof, S("https://b.test/")) >= 0);
    IS(w, "b a c d");
    tabs_place(w, w->tabs.p[0], false, 1);
    win_command(w, CMD_PICK_ALL);
    choose(w, 'a', "Put 4 Tabs to Sleep");
    CHECK(!strcmp(w->toast.text, "Put 3 tabs to sleep; 1 in use"));
    for (int i = 0; i < 8; i++)
        app_pump(1);
    CHECK(!w->tabs.p[0]->page && w->tabs.p[0]->memo && !w->tabs.p[2]->page && w->tabs.p[3]->page);
    IS(w, "a+ b+ c+ d+");
    fake.b.n = 0;
    win_command(w, CMD_RELOAD);
    CHECK(str_eq(buf_str(&fake.b), S("reload")));
    CHECK(!strcmp(w->toast.text, "Reloading 1 tab; 3 will load when shown"));
    click_on(w, 'b', NO_KEY);
    click_on(w, 'd', CMD_KEY);
    choose(w, 'b', "Open in One View");
    IS(w, "a b= d= c");
    CHECK(w->active == 1 && w->tabs.p[1]->split && w->tabs.p[1]->split == w->tabs.p[2]->split);
    undo(w);
    IS(w, "a b c d");
    done(w);
}

/**
 * Drag chosen tabs: they stay in order, go into folders and out of the window together.
 * @return (void)
 */
static void dragging(void) {
    Win* w = window("ab|cdefg");
    click_on(w, 'c', NO_KEY);
    click_on(w, 'e', CMD_KEY);
    click_on(w, 'g', CMD_KEY);
    Point f = at(w, 'f');
    drag_to(w, 'e', (Point){f.x, f.y + 4});
    IS(w, "a* b* d f c e g");
    undo(w);
    IS(w, "a* b* c d e f g");
    click_on(w, 'c', NO_KEY);
    click_on(w, 'g', CMD_KEY);
    f = at(w, 'a');
    drag_to(w, 'g', (Point){f.x, f.y - 14});
    IS(w, "c* g* a* b* d e f");
    undo(w);
    IS(w, "a* b* c d e f g");
    Folder* box = folder_named(w, "Box");
    folder_put(w, box, w->tabs.p[1]);
    box->shut = false;
    box->a    = 1;
    click_on(w, 'b', NO_KEY);
    click_on(w, 'f', CMD_KEY);
    settle(w);
    Rect r = folder_rect(w, 0);
    drag_to(w, 'f', (Point){r.x + 50, r.y + r.h / 2});
    IS(w, "a* b*1 f*1 c d e g");
    undo(w);
    IS(w, "a* b*1 c d e f g");
    click_on(w, 'b', NO_KEY);
    click_on(w, 'f', CMD_KEY);
    r = folder_rect(w, 0);
    drag_to(w, 'b', (Point){r.x + 50, r.y + r.h / 2});
    IS(w, "a* b*1 f*1 c d e g");
    undo(w);
    const KeyInfo esc = {.key = S("Escape")};
    for (int many = 0; many < 2; many++) {
        if (many) {
            click_on(w, 'c', NO_KEY);
            click_on(w, 'e', CMD_KEY);
        }
        Point c = at(w, 'c'), g = at(w, 'g');
        mouse(w, 'd', c.x, c.y, NO_KEY);
        CHECK(!win_key(w, &esc, true));
        mouse(w, 'm', c.x, c.y + 30, NO_KEY);
        mouse(w, 'm', g.x, g.y, NO_KEY);
        CHECK(win_key(w, &esc, true) && !w->drag.on);
        mouse(w, 'm', g.x, g.y + 5, NO_KEY);
        mouse(w, 'u', g.x, g.y, NO_KEY);
        IS(w, many ? "a* b*1 c+ d e+ f g" : "a* b*1 c d e f g");
    }
    size_t n = app.wins.n;
    click_on(w, 'd', NO_KEY);
    click_on(w, 'g', CMD_KEY);
    click_on(w, 'a', CMD_KEY);
    drag_to(w, 'g', (Point){700, 400});
    CHECK(app.wins.n == n + 1);
    IS(w, "b*1 c e f");
    IS(vec_last(&app.wins), "a* d g");
    undo(vec_last(&app.wins));
    IS(w, "a* b*1 c d e f g");
    CHECK(app.wins.n == n);
    done(w);
}

/**
 * Tabs that close, load or open while others are chosen, and what comes between a step and Undo.
 * @return (void)
 */
static void meanwhile(void) {
    Win* w = window("abcdef");
    click_on(w, 'b', CMD_KEY);
    click_on(w, 'd', CMD_KEY);
    win_close_tab(w, 1);
    IS(w, "a c d+ e f+");
    win_close_tab(w, w->active);
    app_pump(1);
    IS(w, "a c d+ e");
    CHECK(pick_live(w) && w->focus == FOCUS_CHROME);
    win_open(w, S("https://n.test/"), false, 1);
    IS(w, "a n c d+ e");
    click_on(w, 'a', CMD_KEY);
    page_navigate(w->tabs.p[3]->page, S("https://q.test/"));
    app_pump(1);
    usleep(50000);
    app_pump(1);
    IS(w, "a+ n c q+ e");
    win_command(w, CMD_PIN);
    IS(w, "a* q* n c e");
    win_close_tab(w, 1);
    win_open(w, S("https://z.test/"), false, -1);
    win_open(w, S("https://y.test/"), false, 2);
    undo(w);
    IS(w, "a n c e y z");
    click_on(w, 'a', CMD_KEY);
    win_command(w, CMD_CLOSE_TAB);
    CHECK(w->pick.step);
    win_toast(w, "Something else", 0);
    app_pump(1);
    CHECK(!w->pick.step);
    done(w);
    w = window("abc");
    click_on(w, 'a', CMD_KEY);
    win_command(w, CMD_CLOSE_TAB);
    win_command(w, CMD_PICK_ALL);
    done(w);
}

/**
 * Pages that close themselves when they are chosen, shown, left or asked.
 * @return (void)
 */
static void self_closing(void) {
    Win* w = window("abc");
    click_on(w, 'b', CMD_KEY);
    click_on(w, 'c', CMD_KEY);
    IS(w, "a b+ c");
    win_close_tab(w, 1);
    CHECK(!pick_count(w));
    win_command(w, CMD_FOLDER_TAB);
    CHECK(w->folders.list.n == 1 && w->tabs.n == 2 && w->tabs.p[0]->folder);
    done(w);
    w = window("abcd");
    win_select(w, 1);
    win_focus(w, FOCUS_PAGE);
    page_focus(win_tab(w)->page, true);
    fake.closes_blurred = true;
    win_select(w, 3);
    fake.closes_blurred = false;
    IS(w, "a c d");
    CHECK(w->active == 2);
    w->key      = true;
    fake.holds  = true;
    fake.closer = w->tabs.p[0]->page;
    CHECK(tab_may_leave(w->tabs.p[0]));
    fake.holds  = false;
    fake.closer = NULL;
    IS(w, "c d");
    done(w);
    w      = window("abc");
    w->key = true;
    click_on(w, 'b', CMD_KEY);
    IS(w, "a b+ c+");
    fake.closes_blurred = true;
    win_command(w, CMD_CLOSE_TAB);
    fake.closes_blurred = false;
    IS(w, "-");
    CHECK(win_tab(w)->page);
    undo(w);
    IS(w, "b c");
    done(w);
}

/**
 * The tab strip along the top.
 * @return (void)
 */
static void along_the_top(void) {
    app.prof.set.sidebar = false;
    Win* w               = window("ab|cdef");
    click_on(w, 'c', CMD_KEY);
    click_on(w, 'a', CMD_KEY);
    IS(w, "a*+ b* c+ d e f+");
    win_edit(w, "moveUpAndModifySelection");
    IS(w, "a*+ b* c+ d e f+");
    access_enter(w, (HitId){H_TAB, 3});
    win_edit(w, "cancelOperation");
    access_enter(w, (HitId){H_TAB, 3});
    win_edit(w, "moveRightAndModifySelection");
    IS(w, "a* b* c d+ e+ f");
    win_edit(w, "moveRight");
    IS(w, "a* b* c d e f");
    access_enter(w, (HitId){H_TAB, 3});
    win_edit(w, "moveRightAndModifySelection");
    Rect x = chrome_rect(w, (HitId){H_TAB, 5});
    x.x += x.w - 25;
    CHECK(chrome_hit(w, x.x + 10, x.y + 15).kind == H_TAB_CLOSE);
    mouse(w, 'd', x.x + 10, x.y + 15, CMD_KEY);
    mouse(w, 'u', x.x + 10, x.y + 15, CMD_KEY);
    IS(w, "a* b* c d+ e+ f+");
    click_on(w, 'f', CMD_KEY);
    Point p = at(w, 'c');
    drag_to(w, 'e', (Point){p.x - 30, p.y});
    IS(w, "a* b* d e c f");
    undo(w);
    IS(w, "a* b* c d e f");
    CHECK(pick_fits(w, CMD_FOLDER_TAB) == -1);
    click_on(w, 'a', CMD_KEY);
    CHECK(pick_fits(w, CMD_FOLDER_TAB) == 0);
    done(w);
    app.prof.set.sidebar = true;
}

/**
 * Write down the pinned rows of the first space: a folder is its name and what is in it in
 * brackets, a view its tabs joined by "=".
 * @param w (Win*)
 * @return (const char*) until the next call
 */
static const char* tree(Win* w) {
    static Buf b;
    Order l = {0};
    b.n     = 0;
    order_take(w, &l);
    int level = 0;
    for (size_t i = 0; i < l.items.n && l.items.p[i].pinned; i++) {
        const Item* x = &l.items.p[i];
        for (; level > x->level; level--)
            buf_putc(&b, ')');
        if (x->folder)
            buf_printf(&b, "%s(", x->name);
        level += x->folder != 0;
        for (int k = 0; k < x->n; k++)
            buf_printf(&b, "%s%c", k ? "=" : "", url_host_of(str_c(x->page[k].t->url)).p[0]);
    }
    for (; level > 0; level--)
        buf_putc(&b, ')');
    buf_putc(&b, 0);
    order_free(&l);
    return b.p;
}

/**
 * Check the pinned rows of a window.
 * @param w (Win*)
 * @param want (const char*) as from tree
 * @param line (int)
 * @return (void)
 */
static void tree_is(Win* w, const char* want, int line) {
    const char* got = tree(w);
    bool ok         = !strcmp(got, want);
    if (!ok)
        fprintf(stderr, "line %d: \"%s\", not \"%s\"\n", line, got, want);
    CHECK(ok);
}

#define TREE(w, want) tree_is(w, want, __LINE__)

/**
 * Click the head of a folder with Command.
 * @param w (Win*)
 * @param f (const Folder*)
 * @return (void)
 */
static void choose_folder(Win* w, const Folder* f) {
    settle(w);
    Rect r = folder_rect(w, folder_index(w, f));
    mouse(w, 'd', r.x + 40, r.y + 10, CMD_KEY);
    mouse(w, 'u', r.x + 40, r.y + 10, CMD_KEY);
}

/**
 * Folders in folders and a view of four pages stay what they are wherever they go.
 * @return (void)
 */
static void deep(void) {
    Win* w    = window("abcdefg|hi");
    Folder* a = folder_named(w, "A");
    Folder* b = folder_add(w, S("B"), a, 0, INT_MAX, false);
    Folder* z = folder_named(w, "Z");
    a->a = b->a = z->a = 1;
    Tab* t[9];
    for (int i = 0; i < 9; i++)
        t[i] = w->tabs.p[i];
    split_add(w, t[2], t[3], EDGE_RIGHT, false);
    split_add(w, t[2], t[4], EDGE_BOTTOM, false);
    split_add(w, t[2], t[5], EDGE_LEFT, true);
    folder_put(w, a, t[0]);
    folder_put(w, b, t[1]);
    folder_put(w, b, t[2]);
    const char* all = "gA(B(bf=c=e=d)a)Z()";
    Buf plan = {0}, now = {0};
    split_write(&t[2]->split->plan, &plan);
    TREE(w, all);
    win_select(w, tabs_find(w, t[7]));
    choose_folder(w, a);
    pick_frame(w);
    CHECK(pick_count(w) == 7 && a->chosen);
    choose(w, 'a', "Move to \xE2\x80\x9CZ\xE2\x80\x9D");
    TREE(w, "gZ(A(B(bf=c=e=d)a)h)");
    split_write(&t[2]->split->plan, &now);
    CHECK(str_eq(buf_str(&plan), buf_str(&now)));
    undo(w);
    TREE(w, all);
    IS(w, "g* b*2 f*2= c*2= e*2= d*2= a*1 h i");
    win_select(w, tabs_find(w, t[7]));
    choose_folder(w, a);
    choose(w, 'a', "Copy 7 Addresses");
    CHECK(str_find(buf_str(&offered), S("\xE2\x80\x9CZ\xE2\x80\x9D")) > 0);
    CHECK(str_find(buf_str(&offered), S("\xE2\x80\x9C"
                                        "B\xE2\x80\x9D")) < 0);
    win_command(w, CMD_MOVE_TAB_WINDOW);
    Win* o = vec_last(&app.wins);
    win_resize(o, 1200, 800, 2);
    TREE(w, "gZ()");
    TREE(o, "A(B(bf=c=e=d)a)");
    now.n = 0;
    split_write(&t[2]->split->plan, &now);
    CHECK(o != w && o->tabs.n == 7 && str_eq(buf_str(&plan), buf_str(&now)));
    undo(o);
    TREE(w, all);
    win_select(w, tabs_find(w, t[0]));
    click_on(w, 'b', CMD_KEY);
    click_on(w, 'a', CMD_KEY);
    win_command(w, CMD_MOVE_TAB_WINDOW);
    o = vec_last(&app.wins);
    TREE(w, "gA(B(f=c=e=d)a)Z()");
    TREE(o, "A(B(b))");
    undo(o);
    TREE(w, all);
    split_apart(t[7]);
    tab_pin(t[2], false);
    TREE(w, "gA(B(b)a)Z()");
    win_select(w, tabs_find(w, t[8]));
    click_on(w, split_head(t[2])->url[8], CMD_KEY);
    CHECK(pick_count(w) == 5);
    win_command(w, CMD_CLOSE_TAB);
    app_pump(1);
    CHECK(w->tabs.n == 4);
    undo(w);
    Tab* c = w->tabs.p[tabs_find(w, win_behind(w))];
    CHECK(w->tabs.n == 9 && !strcmp(c->url, "https://i.test/"));
    for (size_t i = 0; i < w->tabs.n; i++)
        c = w->tabs.p[i]->split ? w->tabs.p[i] : c;
    now.n = 0;
    if (c->split)
        split_write(&c->split->plan, &now);
    CHECK(str_eq(buf_str(&plan), buf_str(&now)));
    buf_free(&plan);
    buf_free(&now);
    done(w);
}

/**
 * Favorites are never chosen, a lock ends the choice, and a private window has no Undo for what is
 * closed, nor does it take tabs from others.
 * @return (void)
 */
static void apart(void) {
    Win* w = window("ab|cd");
    fav_add(w->tabs.p[0], 0);
    win_select(w, 3);
    win_command(w, CMD_PICK_ALL);
    CHECK(pick_count(w) == 3 && w->tabs.p[0]->fav && !w->tabs.p[0]->picked);
    click_on(w, 'a', CMD_KEY);
    CHECK(!w->tabs.p[0]->picked);
    win_command(w, CMD_PICK_ALL);
    CHECK(pick_fits(w, CMD_MOVE_TAB_WINDOW) == 0);
    win_command(w, CMD_CLOSE_TAB);
    app_pump(1);
    IS(w, "a*@-1 b*");
    CHECK(win_behind(w)->fav);
    undo(w);
    IS(w, "a*@-1 b* c d");
    fav_remove(w->tabs.p[0]);
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Bank")), .lock = 5, .open = true});
    win_command(w, CMD_PICK_ALL);
    win_command(w, CMD_CLOSE_TAB);
    win_command(w, CMD_PICK_ALL);
    locks_shut(0);
    app_pump(1);
    CHECK(w->cover && !pick_live(w) && !pick_count(w));
    app_pump(1);
    CHECK(!w->pick.step && w->toast.undo != UNDO_PICK);
    win_command(w, CMD_PICK_ALL);
    CHECK(!pick_live(w));
    done(w);
    free(vec_pop(&app.prof.set.spaces).name);
    KEEP_APP;
    size_t closed = app.closed.n;
    CHECK(private_window(S("https://p.test/")) != NULL);
    app_enter(app_private());
    w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    win_open(w, S("https://q.test/"), true, -1);
    win_open(w, S("https://r.test/"), true, -1);
    click_on(w, 'q', CMD_KEY);
    choose(w, 'q', "Copy 2 Addresses");
    CHECK(str_find(buf_str(&offered), S("Move to Window")) < 0);
    win_command(w, CMD_CLOSE_TAB);
    CHECK(w->tabs.n == 1 && !w->pick.step && !w->toast.undo && !app.closed.n);
    CHECK(app_home()->closed.n == closed);
    private_end();
}

/**
 * Do everything to 5,000 tabs and see that none of it takes long.
 * @return (void)
 */
static void very_many(void) {
    enum { MANY = 5000 };

    Win* w = window("ab");
    for (int i = 0; i < MANY - 2; i++) {
        char url[60];
        snprintf(url, sizeof url, "https://h%d.test/a/page", i);
        Tab* t   = tab_make(w, str_c(url), S("A page"));
        t->fresh = false;
        vec_push(&w->tabs, t);
    }
    settle(w);

    static const struct {
        const char* name;
        int cmd;
        f64 most;
    } ops[] = {{"choose", CMD_PICK_ALL, 50},  {"copy", CMD_COPY_URL, 200},
               {"pin", CMD_PIN, 100},         {"folder", CMD_FOLDER_TAB, 200},
               {"close", CMD_CLOSE_TAB, 400}, {"bookmark", CMD_BOOKMARK, 400}};

    for (size_t i = 0; i < ARRAY_LEN(ops); i++) {
        win_command(w, CMD_PICK_ALL);
        CHECK(pick_count(w) == MANY);
        f64 t0 = cpu_ms();
        win_command(w, ops[i].cmd);
        f64 t1 = cpu_ms();
        win_frame(w, now_ms());
        if (w->toast.undo == UNDO_PICK)
            toast_undo(w);
        f64 t2 = cpu_ms();
        printf("5,000 tabs: %s %.1f ms, undo %.1f ms\n", ops[i].name, t1 - t0, t2 - t1);
        CHECK(t1 - t0 < 5 * ops[i].most && w->tabs.n == MANY);
        app_pump(1);
    }
    CHECK(!strcmp(w->tabs.p[MANY - 1]->url, "https://h4997.test/a/page"));
    win_command(w, CMD_PICK_ALL);
    f64 t0 = cpu_ms();
    for (int i = 0; i < 60; i++) {
        w->dirty |= DIRTY(L_CHROME);
        win_frame(w, now_ms());
        for (size_t k = 0; k < w->tabs.n; k++)
            pick_has(w, w->tabs.p[k]);
    }
    printf("5,000 tabs: %.2f ms a frame\n", (cpu_ms() - t0) / 60);
    pick_clear(w);
    w->tab_scroll = 0;
    win_select(w, 0);
    access_enter(w, (HitId){H_TAB, 0});
    win_edit(w, "moveToEndOfDocumentAndModifySelection");
    Rect r = chrome_rect(w, (HitId){H_TAB, 0}), q = chrome_rect(w, (HitId){H_TAB, 3});
    w->tabs.p[2]->picked = false;
    CHECK(pick_count(w) == MANY - 1);
    mouse(w, 'd', r.x + 40, r.y + 10, NO_KEY);
    mouse(w, 'm', r.x + 40, r.y + 30, NO_KEY);
    mouse(w, 'm', r.x + 40, q.y + 10, NO_KEY);
    t0 = cpu_ms();
    mouse(w, 'u', r.x + 40, q.y + 10, NO_KEY);
    f64 t1 = cpu_ms();
    printf("5,000 tabs: dropped after %.1f ms\n", t1 - t0);
    CHECK(t1 - t0 < 500 && !strcmp(w->toast.text, "Moved 4999 tabs"));
    done(w);
}

/**
 * Press a tab and move the pointer out of the window with it.
 * @param w (Win*)
 * @param name (char)
 * @return (void)
 */
static void drag_away(Win* w, char name) {
    Point p = at(w, name);
    mouse(w, 'd', p.x, p.y, NO_KEY);
    for (int i = 1; i <= 8; i++)
        mouse(w, 'm', p.x + (w->w + 60 - p.x) * (f32)i / 8, p.y + 70 * (f32)i / 8, NO_KEY);
}

/**
 * Return one text of an item that other programs are given.
 * @param items (id)
 * @param i (unsigned long)
 * @param type (CFStringRef)
 * @param want (const char*)
 * @return (bool) whether it is as wanted
 */
static bool given(id items, unsigned long i, CFStringRef type, const char* want) {
    char got[200] = "";
    id s          = MSG(id, MSG(id, items, "objectAtIndex:", i), "stringForType:", (id)type);
    return s && CFStringGetCString((CFStringRef)s, got, sizeof got, kCFStringEncodingUTF8) &&
           !strcmp(got, want);
}

/**
 * Drag tabs out of the window: to other programs, to another window and back.
 * @return (void)
 */
static void dragging_out(void) {
    void* pool = objc_autoreleasePoolPush();
    Win* w     = window("ab|cdef");
    Tabs v     = {0};
    drag_away(w, 'c');
    CHECK(!dragout_tabs(w, 300, 300, &v) && dragout_tabs(w, w->w + 60, 300, &v) && v.v.n == 1);
    win_drag_cancel(w);
    IS(w, "a* b* c d e f");
    CHECK(!w->drag.on && !w->pick.held);

    click_on(w, 'b', NO_KEY);
    click_on(w, 'd', CMD_KEY);
    click_on(w, 'f', CMD_KEY);
    drag_away(w, 'd');
    v.v.n = 0;
    CHECK(dragout_tabs(w, w->w + 60, 300, &v) && v.v.n == 3);
    id items = dragout_items(&v, true);
    CHECK(MSG(unsigned long, items, "count") == 3);
    CHECK(given(items, 0, CFSTR("public.url"), "https://b.test/"));
    CHECK(given(items, 1, CFSTR("public.utf8-plain-text"), "https://d.test/"));
    CHECK(given(items, 2, CFSTR("public.url"), "https://f.test/"));
    win_drag_cancel(w);
    IS(w, "a* b*+ c d+ e f+");

    drag_away(w, 'd');
    lender  = w;
    Point c = at(w, 'c');
    CHECK(dragout_over(w, c.x, c.y) == OP_MOVE && w->drag.on);
    CHECK(dragout_land(w, c.x, c.y) && !w->drag.on && w->tabs.n == 6);
    undo(w);
    IS(w, "a* b* c d e f");
    click_on(w, 'b', NO_KEY);
    click_on(w, 'd', CMD_KEY);
    click_on(w, 'f', CMD_KEY);

    Tabs many = {0};
    for (int i = 0; i < 600; i++)
        vec_push(&many.v, v.v.p[i % 3]);
    items = dragout_items(&many, true);
    CHECK(MSG(unsigned long, items, "count") == 1);
    vec_free(&many.v);

    Win* z  = window("z");
    Page* p = w->tabs.p[3]->page;
    drag_away(w, 'd');
    lender = w;
    CHECK(dragout_lender() == w && dragout_over(z, 9, 9) == OP_MOVE);
    CHECK(dragout_land(z, 9, 9));
    CHECK(!dragout_lender());
    IS(w, "a* c e");
    IS(z, "b* z d f");
    CHECK(z->tabs.p[2]->page == p);
    undo(w);
    IS(w, "a* b* c d e f");
    drag_away(w, 'c');
    dragout_to(w, z);
    IS(z, "z c");
    CHECK(!w->drag.on && w->tabs.n == 5);
    vec_free(&v.v);
    KEEP_APP;
    CHECK(private_window(S("https://p.test/")) != NULL);
    drag_away(w, 'a');
    lender = w;
    CHECK(!dragout_over(app_private()->wins.p[0], 9, 9));
    CHECK(!dragout_land(app_private()->wins.p[0], 9, 9) && w->drag.on);
    win_drag_cancel(w);
    app_enter(app_private());
    private_end();
    app_enter(app_home());
    done(w);
    done(z);

    w = window("a");
    win_open(w, S(""), true, -1);
    for (int i = 0; i < 2; i++) {
        items = dragout_items(&(Tabs){{&w->tabs.p[i], 1, 1}}, i == 1);
        CHECK(MSG(unsigned long, items, "count") == 1 &&
              given(items, 0, CFSTR(DRAGOUT_TYPE), "tab"));
        CHECK(!given(items, 0, CFSTR("public.utf8-plain-text"), "https://a.test/"));
        CHECK(!given(items, 0, CFSTR("public.url"), "https://a.test/"));
    }
    done(w);
    objc_autoreleasePoolPop(pool);
}

/**
 * Undo by the keyboard while the page has it: for the tabs as long as the message is there, unless
 * a text in the page is edited.
 * @return (void)
 */
static void from_the_page(void) {
    Win* w = window("abc");
    pick_only(w, w->tabs.p[1]);
    pick_mark(w->tabs.p[2], true);
    win_command(w, CMD_PIN);
    win_focus(w, FOCUS_PAGE);
    CHECK(w->tabs.p[0]->pinned && w->pick.step);
    fake.caret = true;
    CHECK(win_edit(w, "undo") && w->tabs.p[0]->pinned && w->pick.step);
    fake.caret = false;
    CHECK(win_edit(w, "undo") && !w->tabs.p[0]->pinned && !w->pick.step);
    fake.b.n = 0;
    CHECK(win_edit(w, "undo") && str_eq(buf_str(&fake.b), S("cmd:undo")));
    pick_all(w);
    win_command(w, CMD_CLOSE_TAB);
    app_pump(1);
    win_focus(w, FOCUS_ADDR);
    CHECK(w->tabs.n == 1 && w->pick.step);
    win_insert_text(w, S("x"));
    CHECK(win_edit(w, "undo") && w->tabs.n == 1 && w->pick.step && !win_field(w)->text.n);
    CHECK(win_edit(w, "undo") && !w->pick.step);
    IS(w, "a b c -");
    done(w);
}

/**
 * Choose tabs in windows of their own.
 * @return (int)
 */
int main(void) {
    char dir[] = "/tmp/cbpickXXXXXX";
    if (!mkdtemp(dir))
        return 1;
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    by_pointer();
    by_keyboard();
    with_folders();
    closing();
    one_after_another();
    placing();
    windows();
    copying();
    the_rest();
    dragging();
    meanwhile();
    self_closing();
    along_the_top();
    deep();
    apart();
    dragging_out();
    from_the_page();
    very_many();
    app_free();
    buf_free(&offered);
    char rm[80];
    snprintf(rm, sizeof rm, "rm -rf %s", dir);
    if (system(rm)) {
    }
    TEST_DONE();
}
