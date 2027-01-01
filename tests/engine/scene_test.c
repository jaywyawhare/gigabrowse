#include "../../src/engine/far.h"
#include "engine.h"
#include "media.h"
#include "os.h"
#include "paced.h"
#include "../test.h"
#include <pthread.h>

enum { W = 420, H = 320, RING = 3 };

static Browser *B, *HERE;
static Page *P, *Q;
static Far F;
static FarProcess PR;
static FarView V;
static Surface *g_ring[RING], *g_joined, *g_whole;
static CanvasSum g_shown[RING];
static int g_cur, g_live, g_parts, g_seen;
static u32 g_seed;

/**
 * Return a random number below n.
 * @param n (u32)
 * @return (u32)
 */
static u32 rnd(u32 n) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 8) % n;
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
    Surface* s = surface_new(w, h);
    if (!s)
        return NULL;
    MediaFrame* f = xcalloc(1, sizeof *f);
    *f            = (MediaFrame){.refs = 1, .s = s, .w = w, .h = h, .release = release};
    g_live++;
    return f;
}

/**
 * PartHost.done.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void done(MediaFrame* f) { CHECK(f->s->frozen); }

static const PartHost HOST = {.make = make, .done = done};

/**
 * Give the page a view of a size, on both sides.
 * @param w (int) points
 * @param h (int)
 * @param dpr (f32)
 * @return (void)
 */
static void view(int w, int h, f32 dpr) {
    const u32 pw = (u32)lroundf((f32)w * dpr), ph = (u32)lroundf((f32)h * dpr);
    page_resize(P, w, h, dpr);
    CHECK(far_scene_new(&F, pw, ph));
    IpcShm there;
    const IpcShared way = ipc_shm_share(&F.shared);
    CHECK(ipc_shm_open(&there, &way, true));
    far_painter_into(&V, pw, ph, there);
    for (int i = 0; i < RING; i++) {
        surface_free(g_ring[i]);
        g_ring[i] = surface_new((int)pw, (int)ph);
        canvas_sum_free(&g_shown[i]);
    }
    surface_free(g_joined);
    surface_free(g_whole);
    g_joined = surface_new((int)pw, (int)ph);
    g_whole  = surface_new((int)pw, (int)ph);
}

/**
 * Have the renderer paint, as its loop does.
 * @return (void)
 */
static void paint(void) {
    paint_later(B, 16);
    atomic_store(&((SceneHead*)(void*)(V.shared.p + V.scene.map.head))->looks, 1);
    page_update_rendering(P);
    CHECK(!far_painter_waits(&V));
    far_painter_paint(&V);
}

/**
 * Take the frame as a window does, and put it together.
 * @return (void)
 */
static void take(void) {
    Surface* front       = g_ring[g_cur];
    const CanvasSum* was = &g_shown[g_cur];
    const int w = front->w, h = front->h;
    const Rect all       = {0, 0, (f32)w, (f32)h};
    const CanvasSum* now = page_sum(Q, w, h);
    if (!now || !canvas_sum_eq(was, now)) {
        g_cur      = (g_cur + 1) % RING;
        Surface* s = g_ring[g_cur];
        if (!now || !page_paint_moved(Q, s, &g_shown[g_cur], front, was))
            page_paint_over(Q, s, &g_shown[g_cur]);
    }
    const PagePart* v = page_parts(Q, &g_parts);
    g_seen += g_parts;
    Canvas* c = canvas_new(g_joined);
    canvas_draw_image(c, g_ring[g_cur], all, all, false);
    for (int i = 0; i < g_parts; i++) {
        const Rect r = {0, 0, (f32)v[i].f->w, (f32)v[i].f->h}, in = v[i].clip;
        CHECK(in.x >= 0 && in.y >= 0 && in.x + in.w <= (f32)w && in.y + in.h <= (f32)h);
        CHECK(isfinite(v[i].m.a + v[i].m.b + v[i].m.c + v[i].m.d + v[i].m.e + v[i].m.f));
        CHECK(v[i].alpha >= 0 && v[i].alpha <= 1);
        canvas_save(c);
        canvas_clip_rect(c, in);
        canvas_concat(c, v[i].m);
        canvas_set_alpha(c, v[i].alpha);
        canvas_draw_image(c, v[i].f->s, r, r, true);
        canvas_restore(c);
    }
    canvas_free(c);
    page_painted(Q);
}

/**
 * Tell whether the window looks like a painting of the page, but for rounding.
 * @param name (const char*)
 * @return (bool)
 */
static bool looks(const char* name) {
    int bad = 0;
    page_paint(P, g_whole);
    for (int y = 0; y < g_whole->h; y++)
        for (int x = 0; x < g_whole->w; x++) {
            const u32 a = g_joined->px[y * g_joined->stride + x],
                      b = g_whole->px[y * g_whole->stride + x];
            int d       = 0;
            for (int k = 0; k < 32; k += 8)
                d = MAX(d, abs((int)(a >> k & 255) - (int)(b >> k & 255)));
            if (d > 3 && !bad++)
                printf("  %s: %d,%d is %08x, not %08x; %d parts\n", name, x, y, a, b, g_parts);
        }
    return !bad;
}

/**
 * Show a page.
 * @return (void)
 */
static void open(void) {
    page_load_html(
        P,
        S("<!doctype html><style>:root{color-scheme:light dark}body{margin:0;width:900px;height:"
          "3000px;background:linear-gradient(light-dark(#fff,#123),#9bd);font:14px Helvetica}"
          "div{position:absolute;width:90px;height:60px;left:40px;top:40px;border-radius:9px;"
          "background:light-dark(#fff,#333);box-shadow:0 4px 9px #0006}#b{top:70px;left:80px;"
          "opacity:.7}</style><script>for(let i=0;i<150;i++)document.write('<p>Line '+i+' of a "
          "text that goes on for a while')</script><div id=a>Card</div><div id=b>Over it</div>"),
        S("about:blank"));
    page_run(P, 3000);
}

/**
 * Run a script in the page.
 * @param js (const char*)
 * @param i (int) the i in it
 * @return (void)
 */
static void run(const char* js, int i) {
    Buf b = {0}, out = {0};
    buf_printf(&b, "{ const i = %d; %s }", i, js);
    page_eval(P, buf_str(&b), &out);
    buf_free(&b);
    buf_free(&out);
}

/**
 * Things that move, scroll and change look as they do in a painting, at different sizes, dark and
 * enlarged.
 * @return (void)
 */
static void test_same(void) {
    static const struct {
        const char *name, *step;
        int parts;
    } cases[] = {
        {"at rest", "", 0},
        {"moves", "a.style.transform = `translate(${i * 4}px, ${i * 2}px)`", 2},
        {"fades", "a.style.opacity = .3 + i * .02", 2},
        {"down", "scrollTo(0, i * 37)", 0},
        {"to the end and back", "scrollTo(0, 2600 * Math.abs(Math.sin(i / 5)))", 0},
        {"up", "scrollTo(0, 2000 - i * 61)", 0},
        {"sideways", "scrollTo(i * 13, 400)", 0},
        {"both ways", "scrollTo(i * 7, 900 - i * 23)", 0},
        {"jumps", "scrollTo(0, i % 2 * 1500)", 0},
        {"moves and scrolls", "a.style.transform = `translate(${i * 4}px, 0)`; scrollTo(0, i * 2)",
         -1},
        {"blurred",
         "a.style.filter = 'blur(6px)'; b.style.backdropFilter = 'blur(5px)'; "
         "document.querySelectorAll('p')[i % 7].style.color = i % 2 ? 'red' : 'blue'",
         -1},
        {"blurred, scrolled",
         "a.style.filter = 'blur(6px)'; b.style.backdropFilter = 'blur(5px)'; scrollTo(0, i * 5)",
         -1},
        {"other text", "document.querySelectorAll('p')[i % 9].textContent = 'Now ' + i", 0},
    };

    static const struct {
        int w, h;
        f32 dpr, zoom;
        bool dark;
    } views[] = {{W, H, 1, 1, false}, {W, H, 2, 1, true}, {W, H, 2, 1.25f, false}};

    for (size_t k = 0; k < ARRAY_LEN(views); k++) {
        page_set_dark(P, views[k].dark);
        page_set_zoom(P, views[k].zoom);
        for (size_t c = 0; c < ARRAY_LEN(cases); c++) {
            open();
            view(views[k].w, views[k].h, views[k].dpr);
            for (int i = 0; i < 24; i++) {
                run(cases[c].step, i);
                paint();
                take();
                if (!looks(cases[c].name) ||
                    (i > 4 && cases[c].parts >= 0 && g_parts != cases[c].parts)) {
                    printf("  %s: view %zu, frame %d, %d parts\n", cases[c].name, k, i, g_parts);
                    CHECK(false);
                    break;
                }
            }
        }
    }
    page_set_dark(P, false);
    page_set_zoom(P, 1);
}

/**
 * page_paint of the browser has what moves, too; pictures that are in use no more are let go of.
 * @return (void)
 */
static void test_whole(void) {
    open();
    view(W, H, 1);
    for (int i = 0; i < 9; i++) {
        run("a.style.transform = `translate(${i * 3}px, ${i}px)`", i);
        paint();
        take();
    }
    CHECK(g_parts == 2 && g_live == 2);
    page_paint(Q, g_joined);
    CHECK(looks("page_paint"));
    far_scene_drop(&F);
    CHECK(!g_live);
}

/**
 * Bring what the browser knows back to the beginning after it has ended the renderer.
 * @return (void)
 */
static void anew(void) {
    PR.lost = false;
    view(W, H, 1);
    paint();
    take();
    CHECK(!PR.lost);
}

/**
 * Write nonsense into the numbers of a frame.
 * @return (void)
 */
static void spoil(void) {
    static const u32 odd[] = {0,          1,          2,          65,         255,
                              0x7fffffff, 0x80000000, 0xffffffff, 0x7fc00000, 0x7f800000,
                              0xff800000, 0x7f7fffff, 0x3f800000, 0xbf800000, 16384,
                              16385,      1u << 26};
    u8* at                 = F.shared.p + F.scene.map.body;
    const u64 words        = (rnd(4) ? sizeof(SceneBody) : F.scene.map.body_size) / 4;
    const u32 many         = 1 + rnd(rnd(3) ? 3 : 60);
    for (u32 i = 0; i < many; i++) {
        const u64 word = rnd(3) ? rnd(6 + 2 * sizeof(ScenePart) / 4) : rnd((u32)words);
        u32 v          = rnd(2) ? odd[rnd(ARRAY_LEN(odd))] : rnd(1u << 24) << rnd(9);
        if (!rnd(4)) {
            memcpy(&v, at + word * 4, 4);
            v ^= 1u << rnd(32);
        }
        memcpy(at + word * 4, &v, 4);
    }
}

/**
 * A renderer that describes pictures that cannot be is ended, and nothing of it leaves the view.
 * @param steps (int)
 * @return (void)
 */
static void test_lies(int steps) {
    int ended = 0;
    open();
    anew();
    g_seen = 0;
    for (int i = 0; i < steps; i++) {
        run("a.style.transform = `translate(${i % 90}px, ${i % 7}px)`; scrollTo(0, i % 5)", i);
        paint();
        if (i % 8 > 4)
            spoil();
        take();
        if (PR.lost) {
            ended++;
            anew();
        }
    }
    printf("  %d frames, ended %d times, %d parts\n", steps, ended, g_seen);
    CHECK(ended > steps / 40 && g_seen > steps / 4);
}

static atomic_bool g_stop;

/**
 * Thread: change the numbers and the pixels all the time.
 * @param ud (void*)
 * @return (void*)
 */
static void* scribble(void* ud) {
    u32 r          = 9;
    volatile u8* p = F.shared.p;
    while (!atomic_load(&g_stop)) {
        r              = r * 1664525u + 1013904223u;
        const u64 body = F.scene.map.body, size = r & 1 << 20 ? 400 : F.scene.map.body_size;
        p[body + (r >> 8) % size]      = (u8)(r >> 3);
        p[(r >> 6) % F.scene.map.head] = (u8)r;
    }
    return ud;
}

/**
 * The same while the browser reads.
 * @return (void)
 */
static void test_races(void) {
    open();
    for (int round = 0; round < 12; round++) {
        pthread_t t;
        anew();
        for (int i = 0; i < 5; i++) {
            run("a.style.transform = `translate(${i * 9}px, 0)`", i);
            paint();
            take();
        }
        atomic_store(&g_stop, false);
        CHECK(!pthread_create(&t, NULL, scribble, NULL));
        for (int i = 0; i < 40 && !PR.lost; i++) {
            atomic_fetch_add(&((SceneHead*)(void*)(F.shared.p + F.scene.map.head))->made, 1);
            take();
        }
        atomic_store(&g_stop, true);
        pthread_join(t, NULL);
    }
    PR.lost = false;
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    const char *seed = getenv("SEED"), *steps = getenv("STEPS");
    IpcHandle pair[2];
    g_seed = seed ? (u32)atoi(seed) : 7;
    B      = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    HERE   = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_parts(HERE, &HOST);
    P = page_new(B, &(PageHost){0}, W, H, 1);
    Q = page_new(HERE, &(PageHost){0}, W, H, 1);
    CHECK(ipc_pair(pair));
    IpcChannel* other = ipc_open(pair[0], IPC_BROKER, &renderer_page_protocol);
    far_child.c       = ipc_open(pair[1], IPC_CHILD, &renderer_page_protocol);
    PR                = (FarProcess){.b = HERE};
    F                 = (Far){.p = Q, .pr = &PR, .number = 1, .shared.peer = IPC_NO_HANDLE};
    V                 = (FarView){.p = P, .number = 1, .shared.peer = IPC_NO_HANDLE};
    Q->far            = &F;
    test_same();
    test_whole();
    test_lies(steps ? atoi(steps) : 1500);
    test_races();
    far_scene_drop(&F);
    far_painter_drop(&V);
    CHECK(!g_live);
    Q->far = NULL;
    page_free(P);
    page_free(Q);
    browser_free(B);
    browser_free(HERE);
    canvas_sum_free(&V.shown);
    for (int i = 0; i < RING; i++) {
        surface_free(g_ring[i]);
        canvas_sum_free(&g_shown[i]);
    }
    surface_free(g_joined);
    surface_free(g_whole);
    ipc_free(far_child.c);
    ipc_free(other);
    TEST_DONE();
}
