#include "page.h"

#define Q "<!DOCTYPE html><style>body{margin:0;font:20px/20px Ahem}</style>"

typedef struct Rects {
    Rect r[16];
    int n;
} Rects;

/**
 * Collect up to 16 rectangles in the Rects at ud.
 * @param ud (void*)
 * @param r (Rect)
 * @return (void)
 */
static void add(void* ud, Rect r) {
    Rects* o = ud;
    if (o->n < 16)
        o->r[o->n++] = r;
}

/**
 * Compare a rectangle with the expected one to 0.02 px, printing it when it differs.
 * @param r (Rect)
 * @param x (f32)
 * @param y (f32)
 * @param w (f32)
 * @param h (f32)
 * @return (bool)
 */
static bool is(Rect r, f32 x, f32 y, f32 w, f32 h) {
    bool ok = fabsf(r.x - x) < .02f && fabsf(r.y - y) < .02f && fabsf(r.w - w) < .02f &&
              fabsf(r.h - h) < .02f;
    if (!ok)
        fprintf(stderr, "got %g,%g %gx%g want %g,%g %gx%g\n", r.x, r.y, r.w, r.h, x, y, w, h);
    return ok;
}

/**
 * Return the box of the element with an id, or NULL.
 * @param p (Page*)
 * @param id (const char*)
 * @return (Box*)
 */
static Box* box(Page* p, const char* id) {
    Element* e = page_id(p, id);
    return e ? box_of(&e->n) : NULL;
}

/**
 * Return an element's border box after scrolling and transforms, all -1 without a box.
 * @param p (Page*)
 * @param id (const char*)
 * @return (Rect)
 */
static Rect seen(Page* p, const char* id) {
    Box* b = box(p, id);
    return b ? box_page_rect(b, true) : (Rect){-1, -1, -1, -1};
}

/**
 * Compare the scroll range of a box, printing it when it differs.
 * @param b (Box*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static bool range_is(Box* b, f32 x, f32 y) {
    f32 mx, my;
    box_scroll_range(b, &mx, &my);
    if (fabsf(mx - x) < .02f && fabsf(my - y) < .02f)
        return true;
    fprintf(stderr, "range %g %g\n", mx, my);
    return false;
}

/**
 * Check that the label of a closed select does not give the box around it more to scroll.
 * @return (void)
 */
static void menu_overflow(void) {
    Page* p = page_html(Q "<div id=s style='width:100px;height:60px;overflow:auto'><select "
                          "style='width:100%'><option>a long long long long long long long long "
                          "label</option></select></div>");
    CHECK(range_is(box(p, "s"), 0, 0));
    page_free(p);
}

/**
 * Check scroll ranges, clamping, right-to-left scrollers and classic scrollbars.
 * @return (void)
 */
static void scrolling(void) {
    Page* p = page_html(
        Q "<div id=s style='width:100px;height:60px;overflow:auto;padding:5px;border:1px "
          "solid'><div id=a style='height:200px;width:150px'></div></div>"
          "<div id=r style='width:100px;height:60px;overflow:auto;direction:rtl'><div id=b "
          "style='height:10px;width:150px'></div></div>"
          "<div id=n style='width:10px;height:10px'><div style='height:20px'></div></div>");
    Box *s = box(p, "s"), *r = box(p, "r");
    CHECK(box_is_scroller(s) && !box_is_scroller(box(p, "n")));
    CHECK(range_is(s, 50, 140));
    box_set_scroll(s, 1e9f, 30);
    CHECK(s->scroll_y == 30 && s->scroll_x > 40);
    CHECK(is(seen(p, "a"), 6 - s->scroll_x, 6 - 30, 150, 200));
    CHECK(is(box_page_rect(box(p, "a"), false), 6, 6, 150, 200));
    box_set_scroll(s, NAN, -5);
    CHECK(s->scroll_x == 0 && s->scroll_y == 0);
    CHECK(range_is(r, 50, 0));
    CHECK(is(seen(p, "b"), -50, 72, 150, 10));
    box_set_scroll(r, -30, 0);
    CHECK(is(seen(p, "b"), -20, 72, 150, 10));
    box_set_scroll(s, 0, 140);
    el_set(page_id(p, "a"), atom(S("style")), S("height:100px;width:150px"));
    page_update(p);
    CHECK(box(p, "s")->scroll_y == 40);
    page_free(p);
    p = page_open(S(Q "<div id=s style='width:100px;height:60px;overflow:auto'><div id=a "
                      "style='height:200px'></div></div><div id=t "
                      "style='width:100px;height:60px;overflow:scroll'></div><div id=h "
                      "style='width:100px;height:60px;overflow:auto'><div id=b "
                      "style='width:101px;height:5px'></div></div>"),
                  ".", false, 800, 600, true);
    s = box(p, "s");
    CHECK(s->sb_w > 0 && s->sb_h == 0 && fabsf(box(p, "a")->w - (100 - s->sb_w)) < .02f);
    CHECK(box(p, "t")->sb_w > 0 && box(p, "t")->sb_h > 0);
    CHECK(box(p, "h")->sb_w == 0 && box(p, "h")->sb_h > 0);
    page_free(p);
}

/**
 * Check sticky boxes at several scroll offsets.
 * @return (void)
 */
static void sticky(void) {
    Page* p = page_html(
        Q "<div id=s style='width:200px;height:100px;overflow:auto'><div style='height:30px'></div>"
          "<div id=w style='height:150px'><div id=a "
          "style='position:sticky;top:10px;height:20px;margin-bottom:5px'></div></div>"
          "<div id=b style='position:sticky;bottom:0;height:20px'></div><div "
          "style='height:300px'></div></div>");
    Box* s = box(p, "s");
    CHECK(is(seen(p, "a"), 0, 30, 200, 20));
    CHECK(is(seen(p, "b"), 0, 80, 200, 20));
    box_set_scroll(s, 0, 50);
    CHECK(is(seen(p, "a"), 0, 10, 200, 20));
    box_set_scroll(s, 0, 170);
    CHECK(is(seen(p, "a"), 0, -15, 200, 20));
    CHECK(is(seen(p, "b"), 0, 10, 200, 20));
    page_free(p);
}

/**
 * Check a sticky head in a sticky side bar that scrolls: the head stays at the top of the bar when
 * the document scrolls and the bar sticks.
 * @return (void)
 */
static void sticky_twice(void) {
    Page* p = page_html(
        Q "<div style='height:50px'></div><div style='height:3000px'><div id=s "
          "style='position:sticky;top:10px;width:200px;height:100px;overflow:auto'><div "
          "style='height:900px'><div id=a style='position:sticky;top:5px;height:20px'></div>"
          "</div></div></div>");
    Box *s = box(p, "s"), *root = layout_root(p->l);
    box_set_scroll(s, 0, 300);
    CHECK(is(seen(p, "a"), 0, 55, 200, 20));
    box_set_scroll(root, 0, 700);
    CHECK(is(seen(p, "s"), 0, 710, 200, 100));
    CHECK(is(seen(p, "a"), 0, 715, 200, 20));
    box_set_scroll(s, 0, 400);
    CHECK(is(seen(p, "a"), 0, 715, 200, 20));
    box_set_scroll(root, 0, 0);
    CHECK(is(seen(p, "a"), 0, 55, 200, 20));
    page_free(p);
}

/**
 * Check that a fixed box in a sticky one stays where it is when the document scrolls, with a sticky
 * box in it, and that one held by a transformed box inside goes along.
 * @return (void)
 */
static void sticky_fixed(void) {
    Page* p = page_html(
        Q "<div style='height:50px'></div><div id=s style='position:sticky;top:0;height:20px'>"
          "<div id=f style='position:fixed;top:100px;left:0;width:30px;height:40px;overflow:auto'>"
          "<div style='height:90px'><div id=a style='position:sticky;top:4px;height:5px'></div>"
          "</div></div><div style='transform:translate(0)'><div id=t style='position:fixed;top:7px;"
          "left:0;width:9px;height:9px'></div></div></div><div style='height:3000px'></div>");
    Box* root = layout_root(p->l);
    box_set_scroll(root, 0, 700);
    CHECK(is(seen(p, "s"), 0, 700, 800, 20));
    CHECK(is(seen(p, "f"), 0, 800, 30, 40));
    CHECK(is(seen(p, "a"), 0, 804, 30, 5));
    CHECK(is(seen(p, "t"), 0, 707, 9, 9));
    el_set(page_id(p, "f"), atom(S("style")),
           S("position:fixed;top:110px;left:0;width:30px;height:40px;overflow:auto"));
    page_update(p);
    CHECK(is(seen(p, "f"), 0, 810, 30, 40));
    box_set_scroll(root, 0, 0);
    CHECK(is(seen(p, "f"), 0, 110, 30, 40));
    CHECK(is(seen(p, "a"), 0, 114, 30, 5));
    page_free(p);
}

/**
 * Check transformed boxes and hit tests through a singular transform.
 * @return (void)
 */
static void transforms(void) {
    Page* p = page_html(Q "<div id=a style='width:100px;height:50px;transform:translate(10px,50%) "
                          "scale(2);transform-origin:0 0'><div id=b "
                          "style='width:10px;height:10px;margin-left:5px'></div></div>"
                          "<div id=c style='width:100px;height:50px;rotate:90deg'></div><div "
                          "style='width:10px;height:10px;transform:scale(0)' id=z>X</div>");
    CHECK(is(seen(p, "a"), 10, 25, 200, 100));
    CHECK(is(seen(p, "b"), 20, 25, 20, 20));
    CHECK(is(seen(p, "c"), 25, 25, 50, 100));
    UsedValues u;
    Arena ar = {0};
    layout_used_values(p->l, page_id(p, "a"), &u, &ar);
    CHECK(u.has_box && u.transform.a == 2 && u.transform.e == 10 && u.transform.f == 25);
    Text* t;
    u32 off;
    layout_caret_from_point(p->l, 3, 103, &t, &off);
    arena_free(&ar);
    page_free(p);
}

/**
 * Check client rectangles of split inlines and of text ranges.
 * @return (void)
 */
static void rects(void) {
    Page* p = page_html(
        Q "<div style='width:100px'>X <span id=a style='padding:1px'>XX XX</span></div><div "
          "id=t>XX &nbsp; XX</div><p id=n style='display:none'>X</p><div "
          "style='writing-mode:vertical-rl;height:100px;width:40px' id=v>XXX</div>"
          "<span id=k>X<div>X</div>X</span>");
    Rects r = {0};
    node_client_rects(p->l, &page_id(p, "a")->n, add, &r);
    CHECK(r.n == 2 && is(r.r[0], 40, -1, 41, 22) && is(r.r[1], 0, 19, 41, 22));
    r.n = 0;
    text_range_rects(p->l, as_text(page_id(p, "a")->n.first), 1, 4, add, &r);
    CHECK(r.n == 2 && is(r.r[0], 61, 0, 20, 20) && is(r.r[1], 0, 20, 20, 20));
    r.n = 0;
    node_client_rects(p->l, &page_id(p, "n")->n, add, &r);
    CHECK(r.n == 0);
    text_range_rects(p->l, as_text(page_id(p, "v")->n.first), 1, 2, add, &r);
    CHECK(r.n == 1 && is(r.r[0], 20, 80, 20, 20));
    r.n = 0;
    node_client_rects(p->l, &page_id(p, "k")->n, add, &r);
    CHECK(r.n == 3 && is(r.r[1], 0, 180, 800, 20));
    page_free(p);
}

/**
 * Check caret positions from points and back, in both directions and in controls.
 * @return (void)
 */
static void carets(void) {
    Page* p = page_html(
        Q "<div id=a>XX  XX</div><div dir=rtl id=b style='width:100px'><bdo dir=rtl "
          "id=c>XXX</bdo></div><pre id=d "
          "style='margin:0;font:inherit'>X\n\xC3\x89\xC3\x89X</pre><input id=i value='XXXX' "
          "style='display:block;margin:0;padding:0;border:0;font:inherit;width:200px'>");
    Text* t;
    u32 off;
    CHECK(layout_caret_from_point(p->l, 45, 5, &t, &off) &&
          t == as_text(page_id(p, "a")->n.first) && off == 2);
    CHECK(layout_caret_from_point(p->l, 75, 5, &t, &off) && off == 5);
    CHECK(is(layout_caret_rect(p->l, page_id(p, "a")->n.first, 5), 80, 0, 1, 20));
    CHECK(layout_caret_from_point(p->l, 95, 25, &t, &off) &&
          t == as_text(page_id(p, "c")->n.first) && off == 0);
    CHECK(is(layout_caret_rect(p->l, page_id(p, "c")->n.first, 3), 40, 20, 1, 20));
    CHECK(layout_caret_from_point(p->l, 39, 65, &t, &off) &&
          t == as_text(page_id(p, "d")->n.first) && off == 4);
    CHECK(is(layout_caret_rect(p->l, page_id(p, "d")->n.first, 3), 20, 60, 1, 20));
    CHECK(layout_control_caret_from_point(p->l, page_id(p, "i"), 41, 85, &off) && off == 2);
    CHECK(is(layout_caret_rect(p->l, &page_id(p, "i")->n, 4), 80, 80, 1, 20));
    CHECK(!layout_control_caret_from_point(p->l, page_id(p, "a"), 41, 85, &off));
    page_free(p);
}

/**
 * Check the used values that computed style reports.
 * @return (void)
 */
static void used(void) {
    Page* p = page_html(
        Q "<div style='width:400px'><div id=a style='width:50%;margin:10% "
          "auto;padding:1%;height:30px;box-sizing:border-box'></div><span id=s>X</span></div><div "
          "style='position:relative;width:100px;height:100px'><div id=b "
          "style='position:absolute;left:10%;bottom:20px;width:30px;height:30px'></div></div>");
    UsedValues u;
    Arena ar = {0};
    layout_used_values(p->l, page_id(p, "a"), &u, &ar);
    CHECK(u.has_box && u.width == 200 && u.height == 30 && u.margin[0] == 40 &&
          u.margin[1] == 100 && u.margin[3] == 100 && u.padding[2] == 4);
    layout_used_values(p->l, page_id(p, "s"), &u, &ar);
    CHECK(!u.has_box);
    layout_used_values(p->l, page_id(p, "b"), &u, &ar);
    CHECK(u.inset[0] == 50 && u.inset[1] == 60 && u.inset[2] == 20 && u.inset[3] == 10);
    arena_free(&ar);
    page_free(p);
}

/**
 * Check the height of list boxes by rows, and that size containment ignores the options.
 * @return (void)
 */
static void selects(void) {
    Page* p = page_html(Q "<style>select{font:10px Ahem;padding:0;border:0}</style><select id=a "
                          "multiple></select><select id=b multiple size=2 "
                          "style='contain:size;contain-intrinsic-size:55px "
                          "66px'><option>XXXX</select><select id=c "
                          "style='contain:size;contain-intrinsic-width:0'><option>XXXX</select>");
    CHECK(fabsf(seen(p, "a").h - 48) < .02f);
    const Rect b = seen(p, "b");
    CHECK(fabsf(b.w - 55) < .02f && fabsf(b.h - 66) < .02f);
    CHECK(seen(p, "c").w == 0);
    page_free(p);
}

/**
 * Check that emphasis marks go beyond an annotation on their side, and only there.
 * @return (void)
 */
static void marks_over_ruby(void) {
    Page* p = page_html(Q "<div id=x style='text-emphasis:dot'>X<ruby>X<rt>X</ruby></div>");
    int n = 0, lifted = 0;
    const Box* b = box(p, "x");
    for (int i = 0; b && i < b->nfrags; i++)
        if (b->frags[i].kind == FRAG_TEXT) {
            n++;
            lifted += b->frags[i].marks > 0;
        }
    CHECK(n == 2 && lifted == 1);
    page_free(p);
}

/**
 * The boxes a table is made of, whatever lays them out.
 * @return (void)
 */
static void table_fixup(void) {
    static const struct {
        const char* html;
        u8 kinds[8];
    } c[] = {
        {Q "<i id=x style='display:table-cell'>X</i>",
         {BOX_TABLE_WRAPPER, BOX_TABLE, BOX_TABLE_SECTION, BOX_TABLE_ROW, BOX_TABLE_CELL,
          BOX_TEXT}},
        {Q "<i style='display:table-row' id=x>X</i>",
         {BOX_TABLE_WRAPPER, BOX_TABLE, BOX_TABLE_SECTION, BOX_TABLE_ROW, BOX_TABLE_CELL,
          BOX_TEXT}},
        {Q "<table><tr> <td id=x>X</table>",
         {BOX_TABLE_WRAPPER, BOX_TABLE, BOX_TABLE_SECTION, BOX_TABLE_ROW, BOX_TABLE_CELL,
          BOX_TEXT}},
        {Q "<table><caption>X</caption></table>", {BOX_TABLE_WRAPPER, BOX_TABLE_CAPTION, BOX_TEXT}},
        {Q "<div style='display:table'>X</div>",
         {BOX_TABLE_WRAPPER, BOX_TABLE, BOX_TABLE_SECTION, BOX_TABLE_ROW, BOX_TABLE_CELL,
          BOX_TEXT}},
    };

    for (size_t i = 0; i < ARRAY_LEN(c); i++) {
        Page* p = page_html(c[i].html);
        Box* b  = box_of(&doc_body(p->doc)->n)->first;
        for (int k = 0; k < 8 && (k == 0 || c[i].kinds[k]); k++, b = b ? b->first : NULL) {
            if (!b || b->kind != c[i].kinds[k])
                fprintf(stderr, "table %zu level %d: %d\n", i, k, b ? b->kind : -1);
            CHECK(b && b->kind == c[i].kinds[k]);
        }
        page_free(p);
    }
}

/**
 * Check that a picture as the marker of a list item makes room above the first line.
 * @return (void)
 */
static void tall_marker(void) {
    Page* p = page_html(Q "<style>li::marker{content:linear-gradient(red,red);font-size:50px}"
                          "</style><li id=a>X<br>X</li><li id=b style='list-style-position:inside'>"
                          "X</li><div id=c>X</div>");
    CHECK(is(seen(p, "a"), 0, 0, 800, 74));
    CHECK(is(seen(p, "c"), 0, 128, 800, 20));
    page_free(p);
}

/**
 * Test geometry queries on finished layouts.
 * @return (int)
 */
int main(void) {
    menu_overflow();
    scrolling();
    sticky();
    sticky_twice();
    sticky_fixed();
    transforms();
    rects();
    carets();
    used();
    selects();
    marks_over_ruby();
    table_fixup();
    tall_marker();
    TEST_DONE();
}
