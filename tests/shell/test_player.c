#define FAKE_ENGINE_NO_MAIN
#include "fake_engine.c"
#include "../../src/shell/window_priv.h"
#include "../test.h"
#include "../scratch.h"

#define NEAR(a, b, by) CHECK(fabs((f64)(a) - (f64)(b)) <= (by))

/**
 * Open an address in a tab at the end and have it play a film.
 * @param w (Win*)
 * @param url (const char*)
 * @return (Tab*)
 */
static Tab* film(Win* w, const char* url) {
    Tab* t               = win_open(w, str_c(url), true, -1);
    *fake_media(t->page) = (AvInfo){.video    = true,
                                    .audio    = true,
                                    .volume   = 1,
                                    .may_pip  = true,
                                    .started  = true,
                                    .time     = 5,
                                    .duration = 60,
                                    .w        = 640,
                                    .h        = 360};
    player_changed(t);
    return t;
}

/**
 * Click the middle of a part of the player in the sidebar.
 * @param w (Win*)
 * @param part (int) PL_
 * @return (void)
 */
static void press(Win* w, int part) {
    chrome_layout(w);
    chrome_settle(w);
    const Rect r = w->g.player[part];
    const f32 x = r.x + r.w / 2, y = r.y + r.h / 2;
    CHECK(r.w > 0);
    win_mouse_move(w, x, y, (Mods){0}, x, y);
    win_mouse_down(w, x, y, 0, 1, (Mods){0}, x, y);
    win_mouse_up(w, x, y, 0, 1, (Mods){0}, x, y);
}

/**
 * Click the middle of a part of the small window.
 * @param x (f32) as a share of its width
 * @param y (f32) as a share of its height
 * @return (void)
 */
static void press_pip(f32 x, f32 y) {
    const Rect r = pip_size();
    pip_mouse(PIP_MOVE, x * r.w, y * r.h);
    pip_mouse(PIP_DOWN, x * r.w, y * r.h);
    pip_mouse(PIP_UP, x * r.w, y * r.h);
}

/**
 * Check the player in the sidebar: there for what is out of sight, gone with its tab.
 * @param w (Win*)
 * @return (void)
 */
static void in_the_sidebar(Win* w) {
    CHECK(player_tab(w) == NULL);
    Tab* a = film(w, "http://a.test/");
    CHECK(player_tab(w) == NULL);
    Tab* b = win_open(w, S("http://b.test/"), true, -1);
    CHECK(player_tab(w) == a);
    AvInfo* av = fake_media(a->page);
    press(w, PL_PLAY);
    CHECK(av->paused && a->playing == 1);
    press(w, PL_PLAY);
    CHECK(!av->paused && a->playing == 2);
    CHECK(player_live(a) && !tab_may_sleep(a) && !tab_may_go(a) && !player_live(b));
    press(w, PL_ROW);
    CHECK(win_tab(w) == a && player_tab(w) == NULL);
    win_select(w, tabs_find(w, b));
    win_close_tab(w, tabs_find(w, a));
    CHECK(player_tab(w) == NULL);
    chrome_layout(w);
    CHECK(rect_empty(w->g.player[PL_ROW]));
}

/**
 * Check what the system is told of what plays, and that its keys are about that: never a private
 * window, nothing short, what was paused last can go on.
 * @param w (Win*)
 * @return (void)
 */
static void for_the_system(Win* w) {
    NowPlaying n;
    CHECK(!playing_now(&n));
    Tab* a     = film(w, "http://a.test/");
    AvInfo* av = fake_media(a->page);
    av->audio  = true;
    av->title  = S("Song");
    av->artist = S("Band");
    player_changed(a);
    CHECK(playing_now(&n) && n.playing && n.time == 5 && n.duration == 60);
    CHECK_STR(n.title, S("Song"));
    CHECK_STR(n.artist, S("Band"));
    playing_command(AV_TOGGLE, 0);
    CHECK(av->paused);
    player_changed(a);
    CHECK(playing_now(&n) && !n.playing);
    playing_command(AV_PLAY, 0);
    CHECK(!av->paused);
    player_changed(a);
    av->title = (Str){0};
    CHECK(playing_now(&n));
    CHECK_STR(n.artist, S("a.test"));
    av->duration = 2;
    CHECK(!playing_now(&n));
    av->duration             = 60;
    w->owner->prof.incognito = true;
    CHECK(!playing_now(&n));
    playing_command(AV_PAUSE, 0);
    CHECK(!av->paused);
    w->owner->prof.incognito = false;
    CHECK(playing_now(&n));
    av->duration = INFINITY;
    CHECK(playing_now(&n) && !n.live);
    av->live = true;
    CHECK(playing_now(&n) && n.live);
    av->live       = false;
    av->duration   = 60;
    Tab* b         = film(w, "http://b.test/");
    AvInfo* second = fake_media(b->page);
    playing_command(AV_PAUSE, 0);
    CHECK(second->paused && !av->paused);
    win_close_tab(w, tabs_find(w, b));
    playing_key(KEY_OF_PLAY, 0);
    CHECK(!av->paused);
    playing_key(KEY_OF_STOP, 0);
    CHECK(av->paused);
    playing_key(KEY_OF_TOGGLE, 0);
    CHECK(!av->paused);
    av->time = 30;
    playing_key(KEY_OF_FORWARD, 0);
    CHECK(av->time == 40);
    playing_key(KEY_OF_BACKWARD, 15);
    CHECK(av->time == 25);
    playing_key(KEY_OF_SEEK, 12);
    CHECK(av->time == 12);
    CHECK(playing_now(&n) && !n.next && playing_key_on(KEY_OF_STOP, &n));
    CHECK(playing_key_on(KEY_OF_FORWARD, &n) && playing_key_on(KEY_OF_BACKWARD, &n));
    CHECK(!playing_key_on(KEY_OF_NEXT, &n) && playing_key_on(KEY_OF_SEEK, &n));
    n.next = true;
    CHECK(playing_key_on(KEY_OF_NEXT, &n) && !playing_key_on(KEY_OF_FORWARD, &n));
    n.duration = INFINITY;
    CHECK(!playing_key_on(KEY_OF_BACKWARD, &n) && !playing_key_on(KEY_OF_SEEK, &n));
    win_close_tab(w, tabs_find(w, a));
    CHECK(!playing_now(&n));
}

/**
 * Check the small window: one at a time, its buttons, the end with its tab.
 * @param w (Win*)
 * @return (void)
 */
static void small_window(Win* w) {
    Tab *a = film(w, "http://a.test/"), *b = film(w, "http://b.test/");
    AvInfo *in_a = fake_media(a->page), *in_b = fake_media(b->page);
    win_command(w, CMD_PIP);
    CHECK(in_b->pip && !in_a->pip);
    NEAR(pip_size().w / pip_size().h, 640. / 360, .01);
    win_select(w, tabs_find(w, a));
    win_command(w, CMD_PIP);
    CHECK(in_a->pip && !in_b->pip);
    press_pip(.5f, .5f);
    CHECK(in_a->paused);
    press_pip(.5f, .5f);
    CHECK(!in_a->paused);
    const Rect cancel = pip_size();
    pip_mouse(PIP_DOWN, cancel.w / 2, cancel.h / 2);
    pip_mouse(PIP_CANCEL, cancel.w / 2, cancel.h / 2);
    pip_mouse(PIP_UP, cancel.w / 2, cancel.h / 2);
    CHECK(!in_a->paused);
    pip_mouse(PIP_DOWN, cancel.w / 2, cancel.h - 14);
    const f64 sought = in_a->time;
    pip_mouse(PIP_CANCEL, 0, 0);
    pip_mouse(PIP_DRAG, cancel.w - 14, cancel.h - 14);
    NEAR(in_a->time, sought, 1e-9);
    in_a->time = 5;
    pip_press(PIP_MORE);
    NEAR(in_a->time, 15, 1e-9);
    pip_press(PIP_LESS);
    pip_press(PIP_LESS);
    NEAR(in_a->time, 0, 1e-9);
    const Rect r = pip_size();
    pip_mouse(PIP_DOWN, 12 + (r.w - 24) / 2, r.h - 14);
    NEAR(in_a->time, 30, .5);
    pip_mouse(PIP_DRAG, -500, r.h - 14);
    pip_mouse(PIP_UP, -500, r.h - 14);
    NEAR(in_a->time, 0, 1e-9);
    win_select(w, tabs_find(w, b));
    pip_press(PIP_BACK);
    CHECK(!in_a->pip && !in_a->paused && win_tab(w) == a && pip_size().w == 0);
    win_command(w, CMD_PIP);
    pip_press(PIP_CLOSE);
    CHECK(!in_a->pip && in_a->paused && pip_size().w == 0);
    win_command(w, CMD_PIP);
    CHECK(pip_size().w > 0);
    pip_mouse(PIP_DOWN, 20, r.h - 14);
    win_close_tab(w, tabs_find(w, a));
    apps_pump(0);
    CHECK(pip_size().w == 0);
    win_select(w, tabs_find(w, b));
    win_command(w, CMD_PIP);
    const f64 was = in_b->time;
    CHECK(pip_size().w > 0);
    pip_mouse(PIP_DRAG, r.w - 14, r.h - 14);
    NEAR(in_b->time, was, 1e-9);
    pip_failed();
    player_pump(now_ms());
    CHECK(!in_b->pip && !in_b->paused && pip_size().w == 0);
    win_command(w, CMD_PIP);
    CHECK(in_b->pip);
    pip_placed((Rect){21, 22, 323, 182});
    player_pump(now_ms() + 1e6);
    NEAR(w->owner->prof.set.pip.w, 323, 0);
    win_command(w, CMD_PIP);
    pip_press(PIP_PLAY);
    CHECK(pip_mouse(PIP_MOVE, 5, 5));
}

/**
 * Check that a film of a private window is not offered in ordinary ones and ends with its window.
 * @param w (Win*)
 * @return (void)
 */
static void in_private(Win* w) {
    Tab* t = private_window(S("http://hidden.test/"));
    CHECK(t != NULL);
    if (!t)
        return;
    Win* hidden     = t->win;
    App* own        = hidden->owner;
    App* was        = app_enter(own);
    const Rect kept = w->owner->prof.set.pip;
    Tab* film_t     = film(hidden, "http://hidden.test/film");
    CHECK(film_t->playing == 2);
    win_command(hidden, CMD_PIP);
    CHECK(pip_size().w > 0);
    pip_placed((Rect){11, 12, 313, 176});
    player_pump(now_ms() + 1e6);
    CHECK(!memcmp(&kept, &w->owner->prof.set.pip, sizeof kept));
    app_enter(was);
    for (size_t i = 0; i < w->tabs.n; i++)
        win_select(w, (int)i);
    CHECK(player_tab(w) == NULL || player_tab(w)->win->owner == w->owner);
    app_enter(own);
    win_free(hidden);
    app_enter(was);
    apps_pump(0);
    CHECK(pip_size().w == 0);
}

/**
 * What plays in a space that gets locked is not named in the sidebar and leaves the small window.
 * @param w (Win*)
 * @return (void)
 */
static void behind_a_lock(Win* w) {
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Work"))});
    space_select(w, 1);
    Tab* t = film(w, "http://work.test/film");
    win_command(w, CMD_PIP);
    space_select(w, 0);
    CHECK(player_tab(w) == t && fake_media(t->page)->pip);
    fake_media(t->page)->audio = true;
    player_changed(t);
    CHECK(playing_told() == t);
    app.prof.set.spaces.p[1].lock = 5;
    CHECK(player_tab(w) != t);
    player_pump(now_ms());
    CHECK(!fake_media(t->page)->pip);
    CHECK(playing_told() != t);
    app.prof.set.spaces.p[1].lock = 0;
}

/**
 * The size of the small window for pictures of odd shapes.
 * @return (void)
 */
static void shapes(void) {
    const Rect room = {0, 0, 1400, 800};
    Rect r          = pip_fit(400, 16.f / 9, room);
    NEAR(r.w, 400, .01);
    NEAR(r.h, 225, .01);
    r = pip_fit(1600, 9.f / 16, room);
    NEAR(r.h, 800, .01);
    NEAR(r.w, 450, .01);
    r = pip_fit(400, .06f, room);
    CHECK(r.h <= 800.01f && r.w > 10);
    r = pip_fit(1600, 16, room);
    NEAR(r.w, 1400, .01);
    CHECK(rect_empty(pip_fit(0, 1, room)));
    CHECK(rect_empty(pip_fit(400, 0, room)));
    CHECK(rect_empty(pip_fit(400, NAN, room)));
    CHECK(rect_empty(pip_fit(400, 1, (Rect){0, 0, -20, 800})));
}

/**
 * Draw what the player in the sidebar says below the title.
 * @param w (Win*)
 * @return (u64) hash of the picture
 */
static u64 line_of_host(Win* w) {
    const Theme t = ui_theme(w->dark, w->key, app.accent);
    const Rect r  = w->g.player[PL_ROW];
    Surface* s    = surface_new((int)(r.x + r.w), (int)(r.y + r.h));
    Canvas* c     = canvas_new(s);
    player_paint(w, c, &t);
    canvas_free(c);
    Buf b         = {0};
    const int end = (int)w->g.player[PL_PLAY].x;
    for (int y = (int)r.y + 21; y < (int)(r.y + r.h); y++)
        buf_put(&b, s->px + y * s->stride + (int)r.x + 34,
                (size_t)MAX(end - (int)r.x - 34, 0) * sizeof *s->px);
    const u64 h = str_hash(buf_str(&b));
    buf_free(&b);
    surface_free(s);
    return h;
}

/**
 * Two long hosts that only differ at the end, which says whose they are, look different in the
 * sidebar.
 * @param w (Win*)
 * @return (void)
 */
static void long_host(Win* w) {
    static const char* const urls[] = {"http://bank.example.account.secure.sign-in.now.one.test/",
                                       "http://bank.example.account.secure.sign-in.now.two.test/"};
    u64 seen[2];
    for (int i = 0; i < 2; i++) {
        Tab* a = film(w, urls[i]);
        win_open(w, S("http://b.test/"), true, -1);
        chrome_layout(w);
        chrome_settle(w);
        CHECK(player_tab(w) == a && !rect_empty(w->g.player[PL_ROW]));
        seen[i] = line_of_host(w);
        CHECK(seen[i] == line_of_host(w));
        win_close_tab(w, tabs_find(w, a));
    }
    CHECK(seen[0] != seen[1]);
}

/**
 * A silent video is no player of the sidebar, but the command puts it into the small window.
 * @param w (Win*)
 * @return (void)
 */
static void silent(Win* w) {
    Tab* t                     = film(w, "http://silent.test/");
    fake_media(t->page)->muted = true;
    player_changed(t);
    CHECK(t->playing == 0 && player_can_pip(w));
    win_command(w, CMD_PIP);
    CHECK(pip_size().w > 0 && fake_media(t->page)->pip && t->playing == 2);
    win_command(w, CMD_PIP);
    CHECK(pip_size().w == 0 && t->playing == 0);
    win_close_tab(w, tabs_find(w, t));
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    if (!scratch_new(dir, "cbplayer"))
        return 1;
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    in_the_sidebar(w);
    long_host(w);
    for_the_system(w);
    small_window(w);
    in_private(w);
    behind_a_lock(w);
    silent(w);
    shapes();
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
