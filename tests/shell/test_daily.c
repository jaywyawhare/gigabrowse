#define FAKE_ENGINE_NO_MAIN
#include "rows.h"

/**
 * Let the mouse rest where it is until a title would show.
 * @param w (Win*)
 * @return (void)
 */
static void rest(Win* w) {
    if (w->hover_t < INFINITY)
        w->hover_t = now_ms() - 5000;
    app_pump(1);
    chrome_layout(w);
}

/**
 * Check the title of what the mouse is on in a page: when it comes, where, and when it goes.
 * @param w (Win*)
 * @return (void)
 */
static void titles(Win* w) {
    start_over(w);
    Tab* t           = win_open(w, S("https://a.example/"), true, -1);
    const PageHost h = tab_host(t);
    w->key           = true;
    settle(w);
    const Rect p = w->g.page;
    mouse(w, 'm', p.x + 100, p.y + 100, 0);
    rest(w);
    CHECK(!w->tip_on && rect_empty(w->g.tip));
    h.tip(h.ud, S("What this is\nand a second line"));
    app_pump(1);
    CHECK(!w->tip_on);
    rest(w);
    CHECK(w->tip_on && w->g.tip.y > p.y + 100 && w->g.tip.h > 40);
    const Rect was = w->g.tip;
    mouse(w, 'm', p.x + 104, p.y + 100, 0);
    chrome_layout(w);
    CHECK(w->tip_on && w->g.tip.x == was.x);
    h.tip(h.ud, S(""));
    chrome_layout(w);
    CHECK(!w->tip_on && rect_empty(w->g.tip));
    rest(w);
    CHECK(!w->tip_on);

    Buf lines = {0};
    for (int i = 0; i < 100; i++)
        buf_puts(&lines, S("a title that never comes to its end\n"));
    mouse(w, 'm', p.x + p.w - 4, p.y + p.h - 4, 0);
    h.tip(h.ud, buf_str(&lines));
    rest(w);
    CHECK(w->tip_on && w->g.tip.x >= p.x && w->g.tip.y >= p.y &&
          w->g.tip.x + w->g.tip.w <= p.x + p.w && w->g.tip.y + w->g.tip.h <= p.y + p.h);
    win_insert_text(w, S("x"));
    chrome_layout(w);
    CHECK(rect_empty(w->g.tip));
    rest(w);
    CHECK(!w->tip_on);
    buf_free(&lines);
    h.tip(h.ud, S(" "));
    rest(w);
    CHECK(rect_empty(w->g.tip) || w->g.tip.h > 0);
}

/**
 * Check naming a tab in its row: typing, Return, Escape, an empty name, and a tab that goes.
 * @param w (Win*)
 * @return (void)
 */
static void naming(Win* w) {
    Tab* t[3];
    start_over(w);
    open_pins(w, 3, t);
    set_z(&t[1]->title, S("Page of B"));
    settle(w);
    tab_rename(w, t[1]);
    CHECK(w->focus == FOCUS_FOLDER && tab_naming(w) == t[1] && !folder_renaming(w));
    CHECK(win_field(w) == &w->folders.name);
    const Rect caret = win_caret_rect(w);
    CHECK(caret.y > t[1]->ty && caret.y + caret.h < t[1]->ty + 32);
    win_insert_text(w, S("  Letters "));
    CHECK_STR(tab_label(t[1]), S("Letters"));
    win_edit(w, "insertNewline");
    CHECK(w->focus == FOCUS_PAGE && !tab_naming(w));
    CHECK_STR(tab_label(t[1]), S("Letters"));
    tab_rename(w, t[1]);
    win_insert_text(w, S("Other"));
    win_edit(w, "cancelOperation");
    CHECK_STR(tab_label(t[1]), S("Letters"));
    tab_rename(w, t[1]);
    win_edit(w, "deleteBackward");
    win_edit(w, "insertNewline");
    CHECK(!t[1]->name);
    CHECK_STR(tab_label(t[1]), S("Page of B"));
    tab_rename(w, t[1]);
    win_insert_text(w, S("Page of B"));
    win_edit(w, "insertNewline");
    CHECK(!t[1]->name);

    tab_rename(w, t[2]);
    CHECK(tab_naming(w) == t[2]);
    click_at(w, 100, mid(t[0]), 1);
    CHECK(!tab_naming(w) && win_tab(w) == t[0]);
    Tab* gone = win_open(w, S("https://gone.example/"), true, -1);
    settle(w);
    tab_rename(w, gone);
    CHECK(tab_naming(w) == gone);
    win_close_tab(w, tabs_find(w, gone));
    app_pump(1);
    CHECK(w->focus != FOCUS_FOLDER && !tab_naming(w));

    tab_rename(w, t[1]);
    CHECK(tab_naming(w) == t[1]);
    t[1]->fav = true;
    app_pump(1);
    CHECK(w->focus != FOCUS_FOLDER);
    t[1]->fav = false;
    settle(w);

    Folder* f = NULL;
    CHECK(choose(w, t[0], "New Folder with This Tab"));
    f = folder_renaming(w);
    CHECK(f && !tab_naming(w));
    tab_rename(w, t[1]);
    CHECK(tab_naming(w) == t[1] && !folder_renaming(w));
    win_insert_text(w, S("B"));
    CHECK(f && strcmp(f->name, "B"));
    win_edit(w, "insertNewline");
    CHECK(sound(w));
}

/**
 * Check that a film stops when its space is locked, also one that starts later, and one that is in
 * another space does not.
 * @param w (Win*)
 * @return (void)
 */
static void hushed(Win* w) {
    start_over(w);
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Work"))});
    spaces_changed();
    Tab* t[2];
    for (int i = 0; i < 2; i++) {
        space_select(w, i);
        t[i] = win_open(w, S("https://film.example/"), true, -1);
        *fake_media(t[i]->page) =
            (AvInfo){.video = true, .audio = true, .started = true, .duration = 60, .volume = 1};
        player_changed(t[i]);
        CHECK(t[i]->space == i && t[i]->playing == 2);
    }
    locks_set(w, 1, 5);
    locks_shut(1);
    settle(w);
    CHECK(fake_media(t[1]->page)->paused && t[1]->playing == 1);
    CHECK(!fake_media(t[0]->page)->paused && t[0]->playing == 2);
    fake_media(t[1]->page)->paused = false;
    player_changed(t[1]);
    app_pump(1);
    CHECK(fake_media(t[1]->page)->paused && t[1]->playing == 1);
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    if (!scratch_new(dir, "cbdaily"))
        return 1;
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    titles(w);
    naming(w);
    hushed(w);
    app_free();
    scratch_free(dir);
    TEST_DONE();
}
