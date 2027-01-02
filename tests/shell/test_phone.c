#define FAKE_ENGINE_NO_MAIN
#include "../scratch.h"
#include "fake_engine.c"
#include "../../src/shell/kit.h"
#include "../../src/shell/layers.h"
#include "../../src/shell/window_priv.h"
#include "../test.h"

/**
 * Return what is hit in the middle of a rectangle.
 * @param w (Win*)
 * @param r (Rect)
 * @return (HitId)
 */
static HitId middle(Win* w, Rect r) { return chrome_hit(w, r.x + r.w / 2, r.y + r.h / 2); }

/**
 * Tap a point as linux_android.c does.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void tap(Win* w, f32 x, f32 y) {
    win_mouse_move(w, x, y, (Mods){0}, x, y);
    win_mouse_down(w, x, y, 0, 1, (Mods){0}, x, y);
    win_mouse_up(w, x, y, 0, 1, (Mods){0}, x, y);
    win_mouse_leave(w);
}

/**
 * Check that every part of the bar is large enough for a finger, is hit, and is beside the page.
 * @param w (Win*)
 * @return (void)
 */
static void bar(Win* w) {
    const Geom* g = &w->g;
    chrome_layout(w);
    CHECK(win_phone(w) && !side_docked(w));
    CHECK(g->area.x == 0 && g->area.w == w->w && g->area.y == 0);
    CHECK(fabsf(g->area.h + g->phone.h - w->h) < .01f);
    CHECK(rect_empty(rect_intersect(g->page, g->phone)));
    for (int i = PH_BACK; i < PH__N; i++) {
        const HitId h = middle(w, g->on[i]);
        Buf b         = {0};
        CHECK(h.kind == H_PHONE && h.i == i);
        CHECK(g->on[i].w >= 38 && g->on[i].h >= 38);
        CHECK(g->on[i].x >= 0 && g->on[i].x + g->on[i].w <= w->w);
        for (int k = PH_BACK; k < i; k++)
            CHECK(rect_empty(rect_intersect(g->on[i], g->on[k])));
        chrome_name(w, h, &b);
        CHECK(b.n > 0);
        buf_free(&b);
    }
    CHECK(SIDE_ROW >= 40);
}

/**
 * Count the parts of one kind that a screen reader finds in the window.
 * @param w (Win*)
 * @param kind (int)
 * @return (size_t)
 */
static size_t told(Win* w, int kind) {
    HitIds v = {0};
    size_t n = 0;
    ax_kids(w, (HitId){0, 0}, &v);
    for (size_t i = 0; i < v.n; i++)
        n += v.p[i].kind == kind && !rect_empty(ax_rect(w, v.p[i]));
    vec_free(&v);
    return n;
}

/**
 * Check that the sidebar comes over the page, takes the taps, and goes again.
 * @param w (Win*)
 * @return (void)
 */
static void drawer(Win* w) {
    const Rect tabs = w->g.on[PH_TABS];
    const f32 y     = w->h / 2;
    tap(w, 2, y);
    win_frame(w, now_ms() + 1000);
    CHECK(!w->side_open);
    tap(w, tabs.x + 20, tabs.y + 20);
    CHECK(w->side_open);
    win_frame(w, now_ms() + 5000);
    CHECK(w->side_open);
    w->side_a = 1;
    chrome_layout(w);
    CHECK(w->g.side.x == 0 && w->g.side.w < w->w - 40 && w->g.area.x == 0);
    const HitId beside = chrome_hit(w, w->w - 5, y);
    CHECK(beside.kind == H_PHONE && beside.i == PH_BESIDE);
    tap(w, w->w - 5, y);
    CHECK(!w->side_open);

    const size_t n = w->tabs.n;
    win_open(w, S("https://b.example/"), true, -1);
    CHECK(w->tabs.n == n + 1);
    phone_drawer(w, true);
    win_select(w, 0);
    CHECK(!w->side_open);
    phone_drawer(w, true);
    win_command(w, CMD_LOCATION);
    CHECK(!w->side_open && w->focus == FOCUS_ADDR);
    chrome_layout(w);
    CHECK(w->g.card.x >= 0 && w->g.card.x + w->g.card.w <= w->w);
    win_focus(w, FOCUS_PAGE);
    win_command(w, CMD_SIDEBAR);
    CHECK(w->side_open && !app.prof.set.side_hidden);
    phone_drawer(w, false);
}

/**
 * Check the pictures: something is drawn in the bar, in both schemes.
 * @param w (Win*)
 * @return (void)
 */
static void painted(Win* w) {
    for (int dark = 0; dark < 2; dark++) {
        const Rect r = w->g.phone;
        Surface* s   = surface_new((int)r.w, (int)r.h);
        Canvas* c    = canvas_new(s);
        w->dark      = dark;
        canvas_set_transform(c, (Mat){1, 0, 0, 1, -r.x, -r.y});
        chrome_paint(w, L_PHONE, c);
        canvas_free(c);
        size_t other = 0;
        for (int i = 0; i < s->w * s->h; i++)
            other += s->px[i] != s->px[s->w * (s->h - 1)];
        CHECK(other > 200);
        surface_free(s);
    }
}

/**
 * Check that the handles of a selection come and go, also when the page itself looks as before.
 * @param w (Win*)
 * @return (void)
 */
static void handles(Win* w) {
    static CanvasSum same;
    Layers k = {0};
    Rect damage;
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    layers_draw(w, &k, &damage);
    const Surface* s = k.s[L_PAGE];
    CHECK(s);
    if (!s)
        return;
    same     = (CanvasSum){.w = s->w, .h = s->h};
    fake_sum = &same;
    fake_end = (Rect){100, 100, 1, 18};
    win_dirty(w, DIRTY(L_PAGE));
    layers_draw(w, &k, &damage);
    const f32 d      = layer_dpr(w, L_PAGE);
    const size_t at  = (size_t)(128 * d) * (size_t)s->stride + (size_t)(100 * d);
    const u32 before = k.s[L_PAGE]->px[at];
    win_grips_show(w, true);
    layers_draw(w, &k, &damage);
    CHECK(k.s[L_PAGE]->px[at] != before);
    win_grips_show(w, false);
    layers_draw(w, &k, &damage);
    CHECK(k.s[L_PAGE]->px[at] == before);
    const Rect page = w->g.page;
    CHECK(phone_selected_at(w, page.x + 100, page.y + 105));
    CHECK(!phone_selected_at(w, page.x + 200, page.y + 105));
    CHECK(!phone_selected_at(w, page.x + 100, page.y + 140));
    fake_sum = NULL;
    fake_end = (Rect){0};
    layers_free(&k);
}

/**
 * Tell whether a text that another program sends leads to an address.
 * @param text (const char*)
 * @param want (const char*) with which the address begins; "": to none
 * @return (bool)
 */
static bool sent(const char* text, const char* want) {
    Buf b = {0};
    phone_sent(str_c(text), &b);
    const bool ok = *want ? str_starts(buf_str(&b), str_c(want)) : !b.n;
    buf_free(&b);
    return ok;
}

/**
 * Check that other programs can send addresses and words, but no files and scripts.
 * @return (void)
 */
static void other_programs(void) {
    static const char* const bad[] = {
        "file:///data/data/x/cookies", "/etc/hosts",           "about:settings",
        "javascript:alert(1)",         "data:text/html,x",     "blob:1",
        " \tfile:///etc/hosts",        "intent://x#Intent;end"};
    Buf b = {0};
    CHECK(sent("https://a.example/b?c=1#d", "https://a.example/b?c=1#d"));
    CHECK(sent("Look: HTTPS://a.example/b \"x\"", "HTTPS://a.example/b"));
    phone_sent(S("see http://a.example/b\nand more"), &b);
    CHECK_STR(buf_str(&b), S("http://a.example/b"));
    buf_free(&b);
    CHECK(sent("", "") && sent("  \n", ""));
    CHECK(sent("red shoes", "https://") && sent("note: buy milk", "https://"));
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        CHECK(sent(bad[i], ""));
}

/**
 * Check that the welcome asks only what means something on a telephone.
 * @return (void)
 */
static void welcome(void) {
    static const char* const pages[] = {"about:welcome", "about:welcome?step=1",
                                        "about:welcome?step=5", "about:welcome?step=99"};
    for (size_t i = 0; i < ARRAY_LEN(pages); i++) {
        Buf b       = {0};
        Document* d = doc_new(true);
        CHECK(pages_build(&app.prof, NULL, d, str_c(pages[i])));
        html_serialize(&d->n, false, &b);
        doc_free(d);
        CHECK(str_find(buf_str(&b), S("In a Sidebar")) < 0);
        CHECK(str_find(buf_str(&b), S("Two keys")) < 0);
        CHECK(str_find(buf_str(&b), i < 2 ? S("Match System") : S("Start Browsing")) >= 0);
        buf_free(&b);
    }
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    bool busy;
    if (!scratch_new(dir, "cbphone"))
        return 1;
    CHECK(app_init(dir, false, &busy));
    app.touch     = true;
    app.own_frame = true;
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    win_resize(w, 411, 780, 2.625f);
    win_navigate(w, S("https://a.example/"));
    win_focus(w, FOCUS_PAGE);
    bar(w);
    CHECK(told(w, H_PHONE) == PH__N - PH_BACK && !told(w, H_SIDE_EDGE));
    drawer(w);
    painted(w);
    handles(w);
    welcome();
    other_programs();
    w->fullscreen = true;
    chrome_layout(w);
    CHECK(rect_empty(w->g.phone) && w->g.area.h == w->h);
    w->fullscreen = false;
    win_resize(w, 890, 380, 2.625f);
    chrome_layout(w);
    CHECK(!win_phone(w) && side_docked(w) && rect_empty(w->g.phone));
    app.touch = false;
    win_resize(w, 420, 700, 1);
    chrome_layout(w);
    CHECK(!win_phone(w) && rect_empty(w->g.phone) && SIDE_ROW < 40);
    app.own_frame = false;
    app_free();
    scratch_free(dir);
    TEST_DONE();
}
