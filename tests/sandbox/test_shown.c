#include "children.h"
#include "engine.h"
#include "paint.h"
#include "../engine/server.h"
#include "../test.h"
#include <unistd.h>

static const Route routes[] = {
    {"/", "text/html", "<div style=position:fixed;inset:0;background:#000></div>", 0, 0, NULL, 0},
    {.path = NULL}};

/**
 * Give a page some time.
 * @param p (Page*)
 * @param ms (int)
 * @return (void)
 */
static void run_for(Page* p, int ms) {
    for (const f64 end = now_ms() + ms; now_ms() < end; usleep(2000))
        page_step(p, 2);
}

/**
 * Paint a page, as a window would, until it is black or five seconds have gone.
 * @param p (Page*)
 * @param s (Surface*)
 * @return (bool) whether it is
 */
static bool turns_black(Page* p, Surface* s) {
    for (int i = 0; i < 500 && s->px[0] != 0xff000000; i++) {
        run_for(p, 10);
        page_paint(p, s);
    }
    return s->px[0] == 0xff000000;
}

/**
 * A tab that is hidden and shown while its renderer is at work paints into the memory it was given
 * last.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    char url[64];
    Buf out = {0};
    use_program(argv[0], "browser-child");
    srv_start(routes);
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_use_processes(b, true);
    Page* p    = page_new(b, &(PageHost){0}, 100, 100, 1);
    Surface* s = surface_new(100, 100);
    snprintf(url, sizeof url, "http://localhost:%d/", srv_port);
    page_navigate(p, str_c(url));
    CHECK(page_run(p, 8000) && page_is_far(p));
    CHECK(turns_black(p, s));
    page_eval(p, S("setTimeout(() => { const end = Date.now() + 500; while (Date.now() < end); })"),
              &out);
    run_for(p, 100);
    page_show(p, false);
    page_show(p, true);
    memset(s->px, 0, 100 * sizeof *s->px);
    CHECK(turns_black(p, s));
    surface_free(s);
    buf_free(&out);
    page_free(p);
    browser_free(b);
    sandbox_cool();
    TEST_DONE();
}
