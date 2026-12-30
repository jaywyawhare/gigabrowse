#define FAKE_ENGINE_NO_MAIN
#include "rows.h"
#include "../../src/shell/mirror.h"
#include "../scratch.h"
#include <unistd.h>

#define W 1200.f
#define H 800.f

/**
 * Choose a language and lay the window out in it.
 * @param w (Win*)
 * @param tag (const char*)
 * @return (void)
 */
static void in_language(Win* w, const char* tag) {
    language_choose(tag);
    win_mouse_leave(w);
    settle(w);
}

/**
 * Tell what the pointer is on at a place of the window.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId)
 */
static HitId under(Win* w, f32 x, f32 y) {
    mouse(w, 'm', x, y, 0);
    return w->hover;
}

/**
 * See that a row of the window answers from right to left as it does from left to right.
 * @param w (Win*)
 * @param y (f32)
 * @return (void)
 */
static void row_mirrors(Win* w, f32 y) {
    static HitId was[(int)W];
    int wrong = 0;
    in_language(w, "en");
    for (int i = 0; i < (int)W; i++)
        was[i] = under(w, (f32)i + .25f, y);
    in_language(w, "ar");
    for (int i = 0; i < (int)W; i++) {
        const HitId h = under(w, W - ((f32)i + .25f), y);
        wrong += h.kind != was[i].kind || h.i != was[i].i;
    }
    if (wrong)
        printf("row %.0f: %d places differ\n", y, wrong);
    CHECK(!wrong);
}

/**
 * Click the middle of a control where it is seen from right to left.
 * @param w (Win*)
 * @param r (Rect) of the layout
 * @return (void)
 */
static void click_mirrored(Win* w, Rect r) { click_at(w, W - (r.x + r.w / 2), r.y + r.h / 2, 1); }

/**
 * The tab strip and the bar along the top: places, clicks and drags.
 * @param w (Win*)
 * @return (void)
 */
static void top_bar(Win* w) {
    row_mirrors(w, 20);
    row_mirrors(w, STRIP_H + 19);
    in_language(w, "ar");
    CHECK(chrome_layer_rect(w, L_PAGE).w > 0);
    const size_t n = w->tabs.n;
    click_mirrored(w, w->g.new_tab);
    CHECK(w->tabs.n == n + 1);
    win_close_tab(w, (int)w->tabs.n - 1);
    settle(w);
    click_mirrored(w, chrome_rect(w, (HitId){H_TAB, 0}));
    CHECK(w->active == 0);
    Tab* first     = w->tabs.p[0];
    const Rect one = chrome_rect(w, (HitId){H_TAB, 0}), two = chrome_rect(w, (HitId){H_TAB, 1});
    const f32 y = one.y + one.h / 2, from = W - (one.x + one.w / 2);
    const f32 to = W - (two.x + two.w * .75f);
    CHECK(to < from);
    mouse(w, 'd', from, y, 1);
    for (f32 x = from; x > to; x -= 8)
        mouse(w, 'm', x, y, 0);
    mouse(w, 'm', to, y, 0);
    mouse(w, 'u', to, y, 1);
    settle(w);
    CHECK(w->tabs.p[1] == first);
}

/**
 * A click on the page reaches it where it was made: pages are not turned around.
 * @param w (Win*)
 * @return (void)
 */
static void page_clicks(Win* w) {
    in_language(w, "ar");
    const Rect p = chrome_layer_rect(w, L_PAGE);
    click_at(w, p.x + 40, p.y + 30, 1);
    CHECK(fabsf(fake.mx - 40) < .01f && fabsf(fake.my - 30) < .01f);
}

/**
 * The text of the address field starts at its right end, and clicks find the letters there.
 * @param w (Win*)
 * @return (void)
 */
static void address(Win* w) {
    in_language(w, "ar");
    win_command(w, CMD_LOCATION);
    settle(w);
    TextField* f = win_field(w);
    CHECK(f != NULL);
    if (!f)
        return;
    field_set(f, S("abcdef"), false);
    settle(w);
    const Rect b   = w->g.addr_text;
    const Rect box = {W - b.x - b.w, b.y, b.w, b.h};
    const f32 end  = box.x + box.w;
    CHECK(win_caret_rect(w).x > box.x + box.w / 2);
    click_at(w, end - 1, box.y + box.h / 2, 1);
    CHECK(f->caret == 6);
    usleep(600 * 1000);
    click_at(w, box.x + 2, box.y + box.h / 2, 1);
    CHECK(f->caret == 0);
    win_focus(w, FOCUS_PAGE);
    settle(w);
}

/**
 * The sidebar is on the right, and its edge is dragged to the left to widen it.
 * @param w (Win*)
 * @return (void)
 */
static void sidebar(Win* w) {
    in_language(w, "en");
    app.prof.set.sidebar = true;
    settle(w);
    const Rect page = chrome_layer_rect(w, L_PAGE), side = chrome_layer_rect(w, L_CHROME);
    CHECK(side.x < 1);
    for (f32 y = 20; y < H; y += 26)
        row_mirrors(w, y);
    in_language(w, "ar");
    const Rect turned = chrome_layer_rect(w, L_PAGE), right = chrome_layer_rect(w, L_CHROME);
    CHECK(fabsf(turned.x - (W - page.x - page.w)) < .01f && turned.w == page.w);
    CHECK(fabsf(right.x + right.w - W) < .01f);
    const f32 wide = w->g.side.w, edge = W - wide;
    mouse(w, 'm', edge, H / 2, 0);
    CHECK(w->hover.kind == H_SIDE_EDGE);
    mouse(w, 'd', edge, H / 2, 1);
    mouse(w, 'm', edge - 30, H / 2, 0);
    mouse(w, 'u', edge - 30, H / 2, 1);
    settle(w);
    CHECK(w->g.side.w > wide);
}

/**
 * Draw a line of text, or an icon, on a small canvas, mirrored or not.
 * @param s (Surface*) 200 by 40
 * @param turned (bool)
 * @param icon (Icon) IC__N: the line of text
 * @return (void)
 */
static void draw(Surface* s, bool turned, Icon icon) {
    memset(s->px, 0, (size_t)s->stride * (size_t)s->h * 4);
    Canvas* c = canvas_new(s);
    if (turned)
        canvas_concat(c, (Mat){-1, 0, 0, 1, 200, 0});
    if (icon == IC__N)
        ui_text(c, (Rect){turned ? 40 : 60, 5, 100, 30}, S("abc 123"), (TextStyle){13, 400, false},
                (Color){0, 0, 0, 1}, turned ? 0 : TX_RIGHT);
    else
        ui_icon(c, icon, turned ? 150 : 50, 20, 16, (Color){0, 0, 0, 1});
    canvas_free(c);
}

/**
 * Text and most icons read as they are in a mirrored window; the way back points to the right.
 * @return (void)
 */
static void pictures(void) {
    Surface *a = surface_new(200, 40), *b = surface_new(200, 40);
    const size_t all = (size_t)a->stride * (size_t)a->h * 4;
    draw(a, false, IC__N);
    draw(b, true, IC__N);
    CHECK(!memcmp(a->px, b->px, all));
    draw(a, false, IC_SEARCH);
    draw(b, true, IC_SEARCH);
    CHECK(!memcmp(a->px, b->px, all));
    draw(a, false, IC_BACK);
    draw(b, true, IC_BACK);
    CHECK(memcmp(a->px, b->px, all) != 0);
    surface_free(a);
    surface_free(b);
}

/**
 * Popup menus open towards the end of the line and close with the arrow that points back.
 * @return (void)
 */
static void popups(void) {
    language_choose("en");
    CHECK(mirror_key(123) == 123 && mirror_key(124) == 124);
    CHECK(mirror_menu_x(100, 200, W) == 100);
    CHECK(mirror_menu_x(W - 50, 200, W) == W - 250);
    CHECK(mirror_menu_x(1, 200, W) == 4);
    language_choose("ar");
    CHECK(mirror_key(123) == 124 && mirror_key(124) == 123 && mirror_key(125) == 125);
    CHECK(mirror_menu_x(W - 100, 200, W) == W - 300);
    CHECK(mirror_menu_x(50, 200, W) == 50);
    CHECK(mirror_menu_x(W - 1, 200, W) == W - 204);
}

/**
 * The text of a field starts at its right end from right to left, unless it fills the field.
 * @return (void)
 */
static void leads(void) {
    const Rect box = {10, 0, 100, 20};
    language_choose("en");
    CHECK(mirror_lead(box, 40) == 0);
    language_choose("ar");
    CHECK(mirror_lead(box, 40) == 58);
    CHECK(mirror_lead(box, 0) == 98);
    CHECK(mirror_lead(box, 200) == 0);
}

/**
 * Drive a window in Arabic.
 * @return (int)
 */
int main(void) {
    char dir[] = "/tmp/cbmirrorXXXXXX";
    bool busy;
    CHECK(mkdtemp(dir) && app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    win_resize(w, W, H, 2);
    app.reduce_motion = true;
    for (int i = 0; i < 3; i++)
        win_open(w, S("https://a.example/"), true, -1);
    settle(w);
    pictures();
    popups();
    leads();
    CHECK(app.prof.set.sidebar);
    app.prof.set.sidebar = false;
    settle(w);
    top_bar(w);
    page_clicks(w);
    address(w);
    sidebar(w);
    language_choose("en");
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
