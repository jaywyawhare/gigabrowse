#include "../../src/shell/shell.h"
#include "../test.h"
#include <unistd.h>
static Profile prof;
static Buf log_;

/**
 * Build an internal or error page (PageHost.build_page).
 * @param ud (void*)
 * @param p (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (bool)
 */
static bool build(void* ud, Page* p, Document* d, Str url, Str err) {
    if (err.n) {
        pages_error(p, d, url, err);
        return true;
    }
    return pages_build(&prof, p, d, url);
}

/**
 * Collect console messages (PageHost.console).
 * @param ud (void*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
static void console(void* ud, int level, Str text, Str file, int line) { buf_puts(&log_, text); }

/**
 * Check the result of a script as text.
 * @param p (Page*)
 * @param js (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void eval(Page* p, const char* js, const char* want) {
    Buf b = {0};
    page_eval(p, str_c(js), &b);
    CHECK_STR(buf_str(&b), str_c(want));
    buf_free(&b);
}

/**
 * Test the browser's own pages in the real engine.
 * @return (int)
 */
int main(void) {
    profile_open(&prof, NULL, NULL);
    Browser* b = browser_new(&(BrowserConfig){0});
    Page* p    = page_new(b, &(PageHost){.build_page = build, .console = console}, 800, 600, 1);
    page_navigate(p, S("about:settings"));
    page_run(p, 3000);
    eval(p, "document.title+document.compatMode+document.readyState", "SettingsCSS1Compatcomplete");
    eval(p, "document.querySelectorAll('.set').length >= 5", "true");
    eval(p,
         "getComputedStyle(document.querySelector('.set')).display+getComputedStyle(document.body)."
         "backgroundColor",
         "flexrgb(255, 255, 255)");
    page_set_dark(p, true);
    page_run(p, 1000);
    eval(p, "getComputedStyle(document.body).backgroundColor", "rgb(28, 28, 30)");
    page_set_dark(p, false);
    CHECK(prof.set.engine == 0);
    eval(p, "document.querySelector('.seg a').click()", "undefined");
    page_run(p, 3000);
    CHECK(page_history_length(p) == 1);
    CHECK(prof.set.engine == 1);
    profile_visit(&prof, S("https://one.example/<x>"), S("First <b>"), false);
    profile_visit(&prof, S("https://two.example/"), S("Second"), false);
    page_navigate(p, S("about:newtab"));
    page_run(p, 3000);
    eval(p, "document.querySelectorAll('.tile .site .name').length", "2");
    eval(p, "document.querySelector('#tile1 .pin').click()", "undefined");
    page_run(p, 3000);
    CHECK(prof.set.pins.n == 1);
    eval(p, "document.querySelectorAll('.held').length+document.activeElement.parentNode.id",
         "1tile1");
    eval(p, "document.querySelector('#tile1 .pin').click()", "undefined");
    page_run(p, 3000);
    CHECK(prof.set.pins.n == 0);
    page_navigate(p, S("about:history"));
    page_run(p, 3000);
    eval(p, "document.querySelectorAll('.row').length", "2");
    eval(p, "document.querySelector('b')", "null");
    page_navigate(p, S("about:history?q=first"));
    page_run(p, 3000);
    eval(p, "document.querySelectorAll('.row').length+document.querySelector('.name').textContent",
         "1First <b>");
    page_navigate(p, S("http://127.0.0.1:1/"));
    page_run(p, 5000);
    eval(p, "document.querySelector('.btn').href", "http://127.0.0.1:1/");
    char path[64], url[80];
    snprintf(path, sizeof path, "/tmp/cbagain%d.html", (int)getpid());
    snprintf(url, sizeof url, "file://%s#at", path);
    unlink(path);
    page_navigate(p, str_c(url));
    page_run(p, 3000);
    eval(p, "document.querySelector('.btn').textContent", "Try Again");
    FILE* f = fopen(path, "w");
    CHECK(f && fputs("<title>Back</title>", f) >= 0);
    if (f)
        fclose(f);
    eval(p, "document.querySelector('.btn').click()", "undefined");
    page_run(p, 3000);
    eval(p, "document.title", "Back");
    page_load_html(p, S("<title>site</title>"), S("https://t.example/"));
    page_run(p, 3000);
    Buf go = {0};
    buf_printf(&go, "location.href = '%s'", url);
    buf_putc(&go, 0);
    eval(p, go.p, url);
    page_run(p, 3000);
    eval(p, "document.querySelector('code').textContent", "blocked: file access from the web");
    eval(p, "document.querySelector('.btn')", "null");
    buf_free(&go);
    unlink(path);
    page_navigate(p, S("about:nothing"));
    page_run(p, 3000);
    eval(p, "document.childNodes.length", "0");
    CHECK(!log_.n);
    words_use(S("ar"));
    page_navigate(p, S("about:version"));
    page_run(p, 3000);
    eval(p,
         "(s => document.documentElement.dir+s.paddingLeft+s.paddingRight)(getComputedStyle("
         "document.querySelector('td')))",
         "rtl24px0px");
    words_use(S("en"));
    page_load_html(
        p, S("<style>p::after{content:'x'}b{display:inline-block;float:left}</style><p><b>"),
        S("https://t.example/"));
    page_run(p, 3000);
    eval(p,
         "['::before','::after',null].map(e=>getComputedStyle(document.querySelector('p'),e)"
         ".content).join()",
         "none,\"x\",normal");
    eval(p, "getComputedStyle(document.querySelector('b')).display", "block");
    page_free(p);
    browser_free(b);
    profile_close(&prof);
    buf_free(&log_);
    TEST_DONE();
}
