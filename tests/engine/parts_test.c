#include "input_page.h"
#include "paced.h"
#include "image.h"
#include "media.h"
#include "os.h"

enum { VIEW_W = 420, VIEW_H = 320, RING = 3, REST_MS = 260 };

static int g_live, g_made;
static bool g_full;
static u32 g_seed;

/**
 * Return a random number below n.
 * @param n (int)
 * @return (int)
 */
static int rnd(int n) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (int)((g_seed >> 8) % (u32)n);
}

/**
 * MediaFrame.release.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void release(MediaFrame* f) {
    g_live--;
    surface_free(f->s);
    free(f);
}

/**
 * PartHost.make.
 * @param w (int)
 * @param h (int)
 * @return (MediaFrame*)
 */
static MediaFrame* make(int w, int h) {
    if (g_full)
        return NULL;
    MediaFrame* f = xcalloc(1, sizeof *f);
    *f = (MediaFrame){.refs = 1, .s = surface_new(w, h), .w = w, .h = h, .release = release};
    g_live++;
    g_made++;
    return f;
}

/**
 * PartHost.done: a picture that is painted does not change.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void done(MediaFrame* f) { CHECK(f->s->frozen); }

static const PartHost HOST = {.make = make, .done = done};

typedef struct Window {
    Surface *s[RING], *whole, *joined;
    CanvasSum shown[RING];
    int cur, w, h;
    int parts, moving, painted;
    bool again;
} Window;

/**
 * Make a window for the page as it is now.
 * @param scale (f32) device px
 * @return (Window)
 */
static Window window_new(f32 scale) {
    Window n = {.w = (int)(VIEW_W * scale), .h = (int)(VIEW_H * scale)};
    page_resize(P, VIEW_W, VIEW_H, scale);
    for (int i = 0; i < RING; i++)
        n.s[i] = surface_new(n.w, n.h);
    n.whole  = surface_new(n.w, n.h);
    n.joined = surface_new(n.w, n.h);
    return n;
}

/**
 * Free a window.
 * @param n (Window*)
 * @return (void)
 */
static void window_free(Window* n) {
    for (int i = 0; i < RING; i++) {
        surface_free(n->s[i]);
        canvas_sum_free(&n->shown[i]);
    }
    surface_free(n->whole);
    surface_free(n->joined);
}

/**
 * Paint a frame as a host does, put it together, and paint the whole page to compare with.
 * @param n (Window*)
 * @return (void)
 */
static void frame(Window* n) {
    paint_later(B, 16);
    const CanvasSum* now = page_sum(P, n->w, n->h);
    n->painted           = !now || !canvas_sum_eq(&n->shown[n->cur], now);
    if (n->painted) {
        n->cur = (n->cur + 1) % RING;
        page_paint_over(P, n->s[n->cur], &n->shown[n->cur]);
    }
    const PagePart* v = page_parts(P, &n->parts);
    const Rect all    = {0, 0, (f32)n->w, (f32)n->h};
    Canvas* c         = canvas_new(n->joined);
    n->moving         = 0;
    canvas_draw_image(c, n->s[n->cur], all, all, false);
    for (int i = 0; i < n->parts; i++) {
        const Rect r = {0, 0, (f32)v[i].f->w, (f32)v[i].f->h};
        n->moving += v[i].m.e != floorf(v[i].m.e) || r.w != v[i].clip.w || r.h != v[i].clip.h;
        canvas_save(c);
        canvas_clip_rect(c, v[i].clip);
        canvas_concat(c, v[i].m);
        canvas_set_alpha(c, v[i].alpha);
        canvas_draw_image(c, v[i].f->s, r, r, true);
        canvas_restore(c);
    }
    canvas_free(c);
    n->again = page_needs_paint(P);
    page_paint(P, n->whole);
}

/**
 * Return the greatest difference of a channel of two pixels.
 * @param a (u32)
 * @param b (u32)
 * @return (int)
 */
static int apart(u32 a, u32 b) {
    int d = 0;
    for (int k = 0; k < 32; k += 8)
        d = MAX(d, abs((int)(a >> k & 255) - (int)(b >> k & 255)));
    return d;
}

/**
 * Count the pixels of a that differ by more than most from all pixels of b within reach.
 * @param a (const Surface*)
 * @param b (const Surface*)
 * @param most (int)
 * @param reach (int) px
 * @return (int)
 */
static int unlike(const Surface* a, const Surface* b, int most, int reach) {
    int n = 0;
    for (int y = 0; y < a->h; y++)
        for (int x = 0; x < a->w; x++) {
            const u32 px = a->px[y * a->stride + x];
            int least    = apart(px, b->px[y * b->stride + x]);
            for (int j = MAX(y - reach, 0); least > most && j <= MIN(y + reach, a->h - 1); j++)
                for (int i = MAX(x - reach, 0); least > most && i <= MIN(x + reach, a->w - 1); i++)
                    least = MIN(least, apart(px, b->px[j * b->stride + i]));
            if (least > most && !n++ && getenv("SHOTS"))
                fprintf(stderr, "%d,%d: %08x, not %08x\n", x, y, px, b->px[y * b->stride + x]);
        }
    return n;
}

/**
 * Save the picture put together and the whole one when SHOTS names a directory.
 * @param n (const Window*)
 * @param name (const char*)
 * @return (void)
 */
static void save(const Window* n, const char* name) {
    const char* dir = getenv("SHOTS");
    for (int i = 0; dir && i < 2; i++) {
        Buf b = {0}, path = {0};
        png_encode(i ? n->whole : n->joined, &b);
        buf_printf(&path, "%s/%s-%s.png", dir, name, i ? "whole" : "joined");
        buf_putc(&path, 0);
        file_write(path.p, buf_str(&b));
        buf_free(&b);
        buf_free(&path);
    }
}

/**
 * Tell whether the window looks like a whole painting: to rounding, or where pictures are turned,
 * scaled or between pixels, to a pixel in place.
 * @param n (const Window*)
 * @param near (bool)
 * @param name (const char*)
 * @return (bool)
 */
static bool looks(const Window* n, bool near, const char* name) {
    const int reach = near ? (n->w > VIEW_W ? 2 : 1) : 0;
    int bad         = unlike(n->joined, n->whole, near ? 150 : 3, reach);
    if (near) {
        const int soft =
            unlike(n->joined, n->whole, 56, reach) + unlike(n->whole, n->joined, 56, reach);
        bad += soft > n->w * n->h / 1000 ? soft : 0;
    }
    if (bad) {
        printf("  %s: %d pixels differ, %d parts\n", name, bad, n->parts);
        save(n, name);
    }
    return !bad;
}

/**
 * Run a script in the page.
 * @param js (const char*)
 * @return (void)
 */
static void run(const char* js) {
    Buf b = {0};
    page_eval(P, str_c(js), &b);
    buf_free(&b);
}

/**
 * Show a page of its own for a test.
 * @param body (const char*)
 * @return (void)
 */
static void open(const char* body) {
    Buf b = {0};
    buf_puts(&b, S("<!doctype html><style>body{margin:0;height:2000px;background:linear-gradient("
                   "#fff,#9bd);font:14px Helvetica}div{position:absolute}.c{left:40px;top:40px;"
                   "width:90px;height:60px;background:#fff;border-radius:9px;box-shadow:0 4px 9px "
                   "#0006}</style>"));
    buf_puts(&b, str_c(body));
    page_load_html(P, buf_str(&b), S("about:blank"));
    page_run(P, 3000);
    buf_free(&b);
}

typedef struct Case {
    const char *name, *body, *step;
    int parts;
    bool near;
} Case;

static const Case CASES[] = {
    {"whole px", "<div id=a class=c>Card one</div>",
     "a.style.transform = `translate(${i * 3}px, ${i}px)`", 1, false},
    {"place", "<div id=a class=c style='z-index:1'>Card one</div>", "a.style.left = i * 4 + 'px'",
     1, false},
    {"fractions", "<div id=a class=c>Card one</div>",
     "a.style.transform = `translate(${i * 1.3}px, ${i * .7}px)`", 1, true},
    {"fade", "<div id=a class=c>Card one</div>", "a.style.opacity = .3 + (i % 10) * .05", 1, false},
    {"turn", "<div id=a class=c>Card one</div>",
     "a.style.transform = `rotate(${i * 4}deg) scale(${1 + i * .02})`; a.style.opacity = .8", 1,
     true},
    {"shrink", "<div id=a class=c>Card one</div>", "a.style.scale = 1 - i * .03", 1, true},
    {"blurred", "<div id=a class=c style='filter:blur(4px);background:#c30'>Card</div>",
     "a.style.transform = `translate(${i * 3}px, ${i}px)`", 1, false},
    {"masked", "<div id=a class=c style='clip-path:circle(40%);background:#c30'>Card</div>",
     "a.style.transform = `translate(${i * 3}px, ${i}px)`", 1, false},
    {"text over it",
     "<div id=a class=c style='background:#fb0'></div><div style='left:60px;top:60px;font-size:"
     "30px'>In front</div><div style='left:300px;top:280px'>elsewhere</div>",
     "a.style.transform = `translate(${i * 3}px, ${i}px)`", 2, false},
    {"between two",
     "<div id=a class=c style='background:#fb0'></div><div class=c style='left:70px;opacity:.6;"
     "background:#0a5'>between</div><div id=b class=c style='top:70px'>top</div>",
     "a.style.transform = `translate(${i * 2}px, 0)`; b.style.transform = `translate(0, ${i}px)`",
     3, false},
    {"glass over it",
     "<div id=a class=c style='background:#fb0'></div><div class=c style='backdrop-filter:blur("
     "5px);background:#fff4'>glass</div>",
     "a.style.transform = `translate(${i * 2}px, 0)`", 0, false},
    {"glass elsewhere",
     "<div id=a class=c style='background:#fb0'></div><div class=c style='left:300px;top:200px;"
     "backdrop-filter:blur(5px);background:#fff4'>glass</div>",
     "a.style.transform = `translate(${i * 2}px, 0)`", 1, false},
    {"mixed",
     "<div id=a class=c style='background:#fb0'></div><div class=c style='mix-blend-mode:"
     "multiply;background:#8cf'>mix</div>",
     "a.style.transform = `translate(${i * 2}px, 0)`", 0, false},
    {"cut off",
     "<div style='left:30px;top:30px;width:120px;height:90px;overflow:hidden;background:#eee'>"
     "<div id=a class=c>Card one</div></div>",
     "a.style.transform = `translate(${i * 4}px, ${i}px)`", 1, false},
    {"cut round",
     "<div style='left:30px;top:30px;width:120px;height:90px;overflow:hidden;border-radius:30px;"
     "background:#eee'><div id=a class=c>Card one</div></div>",
     "a.style.transform = `translate(${i * 4}px, ${i}px)`", 0, false},
    {"in a group", "<div style='opacity:.5'><div id=a class=c>Card one</div></div>",
     "a.style.transform = `translate(${i * 4}px, ${i}px)`", 0, false},
    {"with kids",
     "<div id=a class=c>Card<div class=c style='left:60px;top:30px;transform:rotate(9deg);"
     "background:#c06'>kid</div></div>",
     "a.style.transform = `translate(${i * 4}px, ${i}px)`", 1, false},
    {"moving kids",
     "<div id=a class=c>Card<div id=b class=c style='left:60px;top:30px;background:#c06'>kid</div>"
     "</div>",
     "a.style.transform = `translate(${i * 2}px, ${i}px)`; b.style.transform = `translate(0, "
     "${i * 2}px)`",
     -1, false},
    {"behind",
     "<div id=a class=c style='z-index:-1;background:#fb0'></div><p style='font-size:40px'>All "
     "of this is in front of it",
     "a.style.transform = `translate(${i * 4}px, ${i}px)`", 0, false},
    {"scrolled",
     "<div id=a class=c>Card one</div><div style='position:fixed;top:0;left:0;width:"
     "100%;height:60px;background:#fffc'>bar</div>",
     "a.style.transform = `translate(${i * 4}px, 0)`; scrollTo(0, i * 2)", 2, false},
    {"another text", "<div id=a class=c>Card one</div>",
     "a.style.transform = `translate(${i * 4}px, 0)`; if (i == 9) a.textContent = 'Two'", 1, false},
    {"caret",
     "<div id=a class=c style='background:#fb0'></div><input id=b value=text style='position:"
     "absolute;left:50px;top:60px;width:60px'>",
     "b.focus(); a.style.transform = `translate(${i * 2}px, 0)`", 2, false},
    {"out of sight", "<div id=a class=c style='left:-500px'>Card one</div>",
     "a.style.transform = `translate(${i * 4}px, 0)`", 0, false},
    {"slides",
     "<div style='left:10px;top:20px;width:300px;height:120px;overflow:hidden'><div id=a style='"
     "width:9000px;height:100px;background:repeating-linear-gradient(90deg,#fc0 0 40px,#06c 40px "
     "90px)'>One and more</div></div>",
     "a.style.transform = `translate(${-i * 70}px, 0)`", 1, false},
    {"slides turned",
     "<div id=a style='transform-origin:0 0;top:120px;width:9000px;height:100px;background:"
     "repeating-linear-gradient(90deg,#fc0,#06c 200px,#fc0 400px)'>One and more</div>",
     "a.style.transform = `translate(${-i * 70}px, 0) rotate(4deg)`", 2, true},
    {"far down", "<div id=a style='width:90px;height:30000px;background:#fff8'>text</div>",
     "a.style.transform = `translate(0, ${-i * 90}px)`", 1, false},
    {"in a frame",
     "<iframe id=f style='position:absolute;left:20px;top:20px' srcdoc='<body style="
     "background:#fd8><div id=a style=background:red>x</div>'></iframe>",
     "f.style.transform = `translate(${i * 4}px, 0)`", 1, false},
};

/**
 * Move things for some frames and compare each; then let them rest.
 * @param k (const Case*)
 * @param scale (f32)
 * @return (void)
 */
static void test_case(const Case* k, f32 scale) {
    enum { FRAMES = 14 };

    open(k->body);
    Window n = window_new(scale);
    page_run(P, 50);
    int quiet = 0;
    bool ok   = true;
    for (int i = 0; i < FRAMES && ok; i++) {
        Buf js = {0};
        buf_printf(&js, "{ const i = %d; %s }%c", i, k->step, 0);
        run(js.p);
        buf_free(&js);
        page_update_rendering(P);
        frame(&n);
        ok = looks(&n, k->near, k->name);
        if (i > 3 && k->parts >= 0 && n.parts != k->parts) {
            printf("  %s: %d parts in frame %d, not %d\n", k->name, n.parts, i, k->parts);
            ok = false;
        }
        quiet += !n.painted;
    }
    CHECK(ok);
    if (k->parts == 1 && ok)
        CHECK(quiet > 5);
    const bool had = n.parts > 0;
    if (had)
        CHECK(!page_needs_paint(P));
    paint_later(B, REST_MS);
    page_run(P, 20);
    if (had)
        CHECK(page_needs_paint(P));
    frame(&n);
    CHECK(!n.parts && !unlike(n.joined, n.whole, 0, 0));
    window_free(&n);
}

/**
 * A picture that always changes is no part for long; one that does not is made once.
 * @return (void)
 */
static void test_pictures(void) {
    open("<div id=a class=c>0</div><canvas id=b class=c style='position:absolute;top:150px'>"
         "</canvas>");
    Window n = window_new(1);
    int made = 0;
    for (int i = 0; i < 30; i++) {
        Buf js = {0};
        buf_printf(&js,
                   "a.style.transform = 'translate(%dpx,0)'; b.style.transform = 'translate(%dpx,"
                   "0)'; b.getContext('2d').fillRect(%d, 4, 3, 9)%c",
                   i, 2 * i, 5 * i, 0);
        run(js.p);
        buf_free(&js);
        page_update_rendering(P);
        g_made = 0;
        frame(&n);
        made += g_made;
        CHECK(looks(&n, false, "canvas"));
    }
    CHECK(n.parts == 1 && made <= 8);
    page_load_html(P, S("<p>Nothing moves"), S("about:blank"));
    page_run(P, 1000);
    frame(&n);
    CHECK(!n.parts && !g_live);
    window_free(&n);
}

/**
 * A tab out of sight keeps no pictures; it has them again soon after it is shown.
 * @return (void)
 */
static void test_hidden(void) {
    open("<div id=a class=c>Card</div>");
    Window n = window_new(1);
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 6; i++) {
            Buf js = {0};
            buf_printf(&js, "a.style.transform = 'translate(%dpx,0)'%c", 9 * i + round, 0);
            run(js.p);
            buf_free(&js);
            page_update_rendering(P);
            frame(&n);
            CHECK(looks(&n, false, "hidden"));
        }
        CHECK(n.parts == 1 && g_live > 0);
        page_show(P, false);
        CHECK(!g_live);
        page_show(P, true);
        CHECK(page_needs_paint(P));
    }
    window_free(&n);
}

/**
 * A page cannot have the host hold any number of large pictures, nor lose what the host has no room
 * for.
 * @return (void)
 */
static void test_room(void) {
    Buf b = {0};
    for (int i = 0; i < 24; i++)
        buf_printf(&b,
                   "<div class='c m' style='left:%dpx'></div><div style='width:100%%;height:2000px;"
                   "background:#0a%x1'></div>",
                   i * 9, i % 16);
    buf_putc(&b, 0);
    open(b.p);
    Window n  = window_new(1);
    int parts = 0;
    for (int i = 0; i < 20; i++) {
        b.n = 0;
        buf_printf(&b,
                   "document.querySelectorAll('.m').forEach(e => e.style.transform = "
                   "'translate(%dpx,0)')%c",
                   i, 0);
        run(b.p);
        page_update_rendering(P);
        frame(&n);
        parts = MAX(parts, n.parts);
        CHECK(looks(&n, false, "room"));
    }
    CHECK(parts <= 12);
    open("<div id=a class=c>Card</div>");
    g_full = true;
    for (int i = 0; i < 9; i++) {
        b.n = 0;
        buf_printf(&b, "a.style.transform = 'translate(%dpx,0)'%c", 9 * i, 0);
        run(b.p);
        page_update_rendering(P);
        frame(&n);
        if (n.again)
            frame(&n);
        CHECK(!n.parts && looks(&n, false, "no room"));
    }
    g_full = false;
    buf_free(&b);
    window_free(&n);
}

/**
 * Places and sizes that no picture can have do no harm.
 * @return (void)
 */
static void test_extremes(void) {
    static const char* const WILD[] = {"translate(1e30px,0)",
                                       "translate(-1e9px,3e9px)",
                                       "scale(1e30)",
                                       "scale(1e-30)",
                                       "scale(0)",
                                       "scale(-3,.001)",
                                       "scale(200)",
                                       "matrix(1,1,1,1,0,0)",
                                       "matrix(1e20,0,0,1e-20,1e20,5)",
                                       "rotate(1e30deg)",
                                       "skew(89.9999deg)",
                                       "perspective(1px) translateZ(1px)",
                                       "translate(9px,0)"};
    open("<div id=a class=c>Card</div><div id=b class=c style='left:1e9px;top:1e9px'>Far</div>"
         "<div id=e class=c style='width:1e9px;height:1e9px;opacity:.5'>Large</div>");
    Window n = window_new(2);
    for (int i = 0; i < 200; i++) {
        Buf js = {0};
        for (int k = 0; k < 3; k++)
            buf_printf(&js, "%c.style.transform = '%s translate(%dpx,0)';", "abe"[k],
                       WILD[rnd((int)ARRAY_LEN(WILD))], i);
        if (!rnd(9))
            buf_puts(&js, S("b.style.transform = 'translate(-1e9px,-1e9px)';"));
        buf_putc(&js, 0);
        run(js.p);
        buf_free(&js);
        page_update_rendering(P);
        frame(&n);
        int count           = 0;
        f64 area            = 0;
        const PagePart* got = page_parts(P, &count);
        for (int k = 0; k < count; k++)
            area += (f64)got[k].f->w * got[k].f->h;
        CHECK(area <= 32. * n.w * n.h);
    }
    window_free(&n);
}

/**
 * An animation of the style sheet is a part as well, and without a host there are none.
 * @return (void)
 */
static void test_animation(void) {
    open("<style>@keyframes go { to { translate: 200px 90px; rotate: 90deg } }</style><div class=c "
         "style='animation: go 1s infinite alternate'>Card</div>");
    Window n = window_new(2);
    int with = 0;
    for (int i = 0; i < 12; i++) {
        os_sleep(12);
        page_run(P, 1);
        page_update_rendering(P);
        frame(&n);
        with += n.parts;
        CHECK(looks(&n, true, "animation"));
    }
    CHECK(with >= 7);
    browser_parts(B, NULL);
    frame(&n);
    CHECK(!n.parts && !g_live && !unlike(n.joined, n.whole, 0, 0));
    browser_parts(B, &HOST);
    window_free(&n);
}

/**
 * While a view transition is under way nothing is a part of its own, and then it is again.
 * @return (void)
 */
static void test_transition(void) {
    open("<style>:root{view-transition-name:none}#b{left:200px;view-transition-name:b}"
         "::view-transition-group(*){animation-duration:600s}</style>"
         "<div id=a class=c>Card</div><div id=b class=c>Other</div>");
    Window n   = window_new(1);
    int before = 0, without = 0;
    run("var now = 0, over = 0");
    for (int i = 0; i < 80; i++) {
        Buf js = {0}, on = {0};
        buf_printf(&js, "a.style.transform = 'translate(%dpx,0)'; %s%c", i,
                   i == 6    ? "document."
                               "startViewTransition(() => b.style.top = '200px')"
                   : i == 40 ? "document.activeViewTransition.skipTransition()"
                             : "",
                   0);
        run(js.p);
        os_sleep(10);
        page_run(P, 1);
        page_eval(P, S("+!!document.activeViewTransition"), &on);
        if (page_needs_paint(P)) {
            frame(&n);
            CHECK(looks(&n, false, "transition"));
            without += str_eq(buf_str(&on), S("1")) && !n.parts;
            before += i <= 6 && n.parts;
        }
        buf_free(&js);
        buf_free(&on);
    }
    CHECK(before > 0);
    CHECK(without > 5);
    CHECK(n.parts == 1);
    window_free(&n);
}

/**
 * Show a page of boxes over and in each other.
 * @return (void)
 */
static void open_random(void) {
    Buf b = {0};
    buf_puts(&b, S("<script>const r = n => Math.floor(Math.random() * n)</script>"));
    for (int i = 0; i < 12; i++)
        buf_printf(&b, "<div class=c id=e%d style='left:%dpx;top:%dpx;background:#%x%x%x'>Box %d%s",
                   i, 20 + i % 4 * 90, 20 + i / 4 * 80, rnd(16), rnd(16), rnd(16), i,
                   i % 3 ? "</div>" : "");
    buf_putc(&b, 0);
    open(b.p);
    buf_free(&b);
}

/**
 * Many boxes over each other, changed at random.
 * @param steps (int)
 * @return (void)
 */
static void test_random(int steps) {
    static const char* const LOOKS[] = {"transform=`translate(${r(200)}px,${r(150)}px)`",
                                        "opacity=r(10)/9",
                                        "transform=`rotate(${r(90)}deg)`",
                                        "zIndex=r(5)-1",
                                        "left=r(300)+'px'",
                                        "filter=r(3)?'':'blur(2px)'",
                                        "overflow=r(2)?'hidden':'visible'",
                                        "borderRadius=r(3)?'0':'12px'",
                                        "mixBlendMode=r(20)?'normal':'multiply'",
                                        "backdropFilter=r(20)?'none':'blur(3px)'",
                                        "display=r(9)?'block':'none'",
                                        "position=r(4)?'absolute':'fixed'"};
    Buf b                            = {0};
    Window n                         = window_new(1);
    int bad = 0, with = 0, a = 1, c = 2;
    for (int i = 0; i < steps && bad < 3; i++) {
        if (!(i % 60))
            open_random();
        b.n = 0;
        if (!(i % 12)) {
            a = rnd(12);
            c = rnd(12);
        }
        buf_printf(&b, "e%d.style.transform='translate(%dpx,%dpx)';", a, i % 90, i % 40);
        buf_printf(&b, "e%d.style.transform='rotate(%ddeg)';", c, i * 3 % 360);
        if (!rnd(5))
            buf_printf(&b, "e%d.style.%s;", rnd(12), LOOKS[rnd((int)ARRAY_LEN(LOOKS))]);
        if (!rnd(25))
            buf_printf(&b, "scrollTo(0, r(300))");
        buf_putc(&b, 0);
        run(b.p);
        page_update_rendering(P);
        frame(&n);
        with += n.parts > 0;
        bad += !looks(&n, true, "random");
    }
    CHECK(!bad);
    if (with < steps / 10) {
        printf("  random: parts in %d of %d frames\n", with, steps);
        CHECK(false);
    }
    buf_free(&b);
    window_free(&n);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    const char *seed = getenv("SEED"), *steps = getenv("STEPS");
    g_seed = seed ? (u32)atoi(seed) : 7;
    B      = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_parts(B, &HOST);
    P = page_new(B, &(PageHost){0}, VIEW_W, VIEW_H, 1);
    for (size_t i = 0; i < ARRAY_LEN(CASES); i++)
        for (int scale = 1; scale <= 2; scale++)
            test_case(&CASES[i], (f32)scale);
    test_pictures();
    test_hidden();
    test_room();
    test_extremes();
    test_animation();
    test_transition();
    test_random(steps ? atoi(steps) : 400);
    page_free(P);
    CHECK(!g_live);
    browser_free(B);
    TEST_DONE();
}
