#include "kit.h"
#include <setjmp.h>
#include <stdarg.h>
#include <unistd.h>

enum { WAIT_MS = 10000, SILENT_MS = 20000, SLOWEST = 6 };

/**
 * Return a limit in ms made as much longer as the machine has more to do than it has processors.
 * @param ms (int) what holds on a machine that is not busy
 * @return (int)
 */
int patient(int ms) {
    double load    = 0;
    const long cpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (getloadavg(&load, 1) != 1 || cpu < 1)
        return ms;
    return (int)(ms * CLAMP(load / (double)cpu, 1.0, (double)SLOWEST));
}

static struct {
    const char *program, *dir;
    Child child;
    bool on, spoiled, dead_end, trace;
    Buf got;
    int echo, page;
    Arena texts;
    jmp_buf out;
    char why[1500];
    bool failed;
    VEC(Surface*) pictures;
} suite;

/**
 * Format a text and fill in the names of kit.h.
 * @param fmt (const char*)
 * @param ap (va_list)
 * @return (const char*)
 */
static const char* text_v(const char* fmt, va_list ap) {
    va_list again;
    va_copy(again, ap);
    int n   = vsnprintf(NULL, 0, fmt, again);
    char* z = xmalloc((size_t)n + 1);
    va_end(again);
    vsnprintf(z, (size_t)n + 1, fmt, ap);
    Buf b = {0};
    server_fill(z, &b, suite.dir);
    Str kept = arena_str(&suite.texts, str_n(b.p, b.n - 1));
    free(z);
    buf_free(&b);
    return kept.p ? kept.p : "";
}

/**
 * Format a text and fill in the names of kit.h; it lives until the case ends.
 * @param fmt (const char*)
 * @return (const char*)
 */
const char* text(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const char* s = text_v(fmt, ap);
    va_end(ap);
    return s;
}

/**
 * End the case with a reason.
 * @param fmt (const char*)
 * @return (void)
 */
_Noreturn void fail(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(suite.why, sizeof suite.why, fmt, ap);
    va_end(ap);
    suite.failed = suite.spoiled = true;
    longjmp(suite.out, 1);
}

/**
 * Tell whether a text has another in it.
 * @param haystack (const char*)
 * @param part (const char*)
 * @return (bool)
 */
bool has(const char* haystack, const char* part) { return strstr(haystack, part) != NULL; }

/**
 * Count how often a text has another in it.
 * @param haystack (const char*)
 * @param part (const char*)
 * @return (int)
 */
int count_of(const char* haystack, const char* part) {
    int n = 0;
    for (const char* s = haystack; (s = strstr(s, part)); s += strlen(part))
        n++;
    return n;
}

/**
 * Let time pass: for what must not happen.
 * @param ms (int)
 * @return (void)
 */
void rest(int ms) { host_sleep(ms); }

/**
 * Return the end of the log of the browser, where a crash explains itself.
 * @return (const char*)
 */
static const char* log_tail(void) {
    Buf b = {0};
    file_read(text("~dir~/log"), &b);
    Str s = buf_str(&b), tail = str_sub(s, s.n > 600 ? s.n - 600 : 0, s.n);
    const char* kept = arena_str(&suite.texts, tail).p;
    buf_free(&b);
    return kept ? kept : "";
}

/**
 * Note that the browser has gone, and fail when it should not have.
 * @return (void)
 */
static void gone(void) {
    char how[40];
    host_end(&suite.child, false, 5000, how, sizeof how);
    suite.on = false;
    if (!suite.dead_end || !strcmp(how, "exit 0"))
        fail("the browser ended by itself: %s; %s", how, log_tail());
}

/**
 * Take what the browser has printed up to a text, waiting for it.
 * @param mark (const char*)
 * @param ms (int)
 * @return (const char*) without the mark; NULL when it did not come in time
 */
static const char* until(const char* mark, int ms) {
    char chunk[65536];
    f64 end     = now_ms() + ms;
    size_t from = 0;
    while (true) {
        ptrdiff_t at = str_find(str_sub(buf_str(&suite.got), from, suite.got.n), str_c(mark));
        if (at >= 0) {
            size_t n = from + (size_t)at, used = n + strlen(mark);
            const char* kept = arena_str(&suite.texts, str_n(suite.got.p, n)).p;
            memmove(suite.got.p, suite.got.p + used, suite.got.n - used);
            suite.got.n -= used;
            return kept ? kept : "";
        }
        from = suite.got.n > strlen(mark) ? suite.got.n - strlen(mark) : 0;
        if (now_ms() > end)
            return NULL;
        ptrdiff_t n = host_read(&suite.child, chunk, sizeof chunk, 100);
        if (n < 0)
            gone();
        if (n < 0)
            return NULL;
        buf_put(&suite.got, chunk, (size_t)n);
    }
}

/**
 * Send a line, given as a format and its arguments.
 * @param fmt (const char*)
 * @param ap (va_list)
 * @return (void)
 */
static void tell_v(const char* fmt, va_list ap) {
    if (!suite.on)
        fail("no browser to tell \"%s\"", fmt);
    Buf b = {0};
    buf_puts(&b, str_c(text_v(fmt, ap)));
    for (size_t i = 0; i < b.n; i++)
        if (b.p[i] == '\n')
            b.p[i] = ' ';
    buf_putc(&b, '\n');
    if (suite.trace && !str_starts(buf_str(&b), S("echo #")))
        fprintf(stderr, "> %.*s", (int)MIN(b.n, 400), b.p);
    bool ok = host_write(&suite.child, buf_str(&b));
    buf_free(&b);
    if (!ok)
        gone();
}

/**
 * Send a line to the browser.
 * @param fmt (const char*)
 * @return (void)
 */
void tell(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    tell_v(fmt, ap);
    va_end(ap);
}

/**
 * Send a line and return what the browser prints for it.
 * @param fmt (const char*)
 * @return (const char*)
 */
const char* ask(const char* fmt, ...) {
    char mark[40];
    va_list ap;
    va_start(ap, fmt);
    tell_v(fmt, ap);
    va_end(ap);
    tell("echo #%d#", ++suite.echo);
    snprintf(mark, sizeof mark, "#%d#\n", suite.echo);
    const char* s = until(mark, patient(SILENT_MS));
    if (!s) {
        browser_kill();
        fail("the browser hangs: no answer to \"%.200s\" in %d s", fmt, SILENT_MS / 1000);
    }
    if (suite.trace)
        fprintf(stderr, "%.1000s", s);
    return s;
}

/**
 * Start the browser.
 * @param how (Start)
 * @return (void)
 */
void browser_start(Start how) {
    const char* say    = getenv("BROWSER_PROCESSES");
    const char* frames = getenv("BROWSER_FRAMES");
    const char* env[]  = {text("HOME=~dir~/home"),
                          text("SSL_CERT_FILE=~dir~/ca.pem"),
                          "DRIVE_HIDDEN=1",
                          "TZ=UTC",
                          say ? text("BROWSER_PROCESSES=%s", say) : "",
                          frames && *frames ? text("BROWSER_FRAMES=%s", frames) : "",
                          how.env,
                          NULL};
    char* argv[]       = {
        (char*)(uintptr_t)suite.program,
        (char*)(uintptr_t)text("--profile=~dir~/%s", how.profile ? how.profile : "profile"),
        "--drive=-",
        "--light",
        (char*)(uintptr_t)(how.option ? how.option
                           : how.arg  ? text("%s", how.arg)
                                      : NULL),
        (char*)(uintptr_t)(how.option && how.arg ? text("%s", how.arg) : NULL),
        NULL};
    suite.got.n    = 0;
    suite.dead_end = how.dead_end;
    host_make_dir(text("~dir~/home/Downloads"));
    if (!host_spawn(&suite.child, argv, env, text("~dir~/log"), how.file_max))
        fail("cannot start %s", suite.program);
    suite.on = true;
    if (!how.dead_end)
        ask("size 1000 700");
}

/**
 * Tell whether pages live in processes of their own, unless a case has started the browser
 * otherwise.
 * @return (bool)
 */
bool in_processes(void) {
    const char* say = getenv("BROWSER_PROCESSES");
#if defined(__APPLE__) || defined(__linux__) || defined(__ANDROID__)
    return !say || strcmp(say, "0") != 0;
#else
    return say && strcmp(say, "0") != 0;
#endif
}

/**
 * Return the number of the process of a tab, 0: it is in the browser.
 * @param tab (int)
 * @return (long)
 */
long process_of(int tab) {
    const char* s = strstr(ask("state"), text("\n  tab %d", tab));
    s             = s ? strstr(s, " process=") : NULL;
    if (!s)
        fail("there is no tab %d", tab);
    return strtol(s + 9, NULL, 10);
}

/**
 * Quit, as the user does, and wait for the end.
 * @return (void)
 */
void browser_quit(void) {
    char how[40];
    if (!suite.on)
        return;
    host_write(&suite.child, S("quit\n"));
    suite.on     = false;
    bool in_time = host_end(&suite.child, false, patient(SILENT_MS), how, sizeof how);
    if (!in_time)
        fail("it does not quit");
    if (strcmp(how, "exit 0"))
        fail("quitting ended with %s; %s", how, log_tail());
}

/**
 * End the browser at once, as a power cut does.
 * @return (void)
 */
void browser_kill(void) {
    char how[40];
    if (suite.on)
        host_end(&suite.child, true, 5000, how, sizeof how);
    suite.on = false;
}

/**
 * Return the path of the browser under test.
 * @return (const char*)
 */
const char* browser_path(void) { return suite.program; }

/**
 * Wait until a browser started as dead_end has ended, and return what it wrote to its log.
 * @return (const char*)
 */
const char* browser_last(void) {
    char how[40];
    if (!host_end(&suite.child, false, patient(SILENT_MS), how, sizeof how)) {
        suite.on = false;
        fail("it goes on running");
    }
    suite.on = false;
    return text("%s\n%s", how, log_tail());
}

/**
 * Start anew with an empty profile.
 * @return (void)
 */
void fresh(void) {
    browser_kill();
    host_remove(text("~dir~/profile"));
    host_remove(text("~dir~/home"));
    host_remove(text("~dir~/log"));
    browser_start((Start){0});
    suite.spoiled = false;
}

/**
 * Say that the next case needs a fresh browser.
 * @return (void)
 */
void spoil(void) { suite.spoiled = true; }

/**
 * Run code in the page and return the result as text.
 * @param code (const char*)
 * @return (const char*)
 */
const char* js(const char* code) {
    char* s  = (char*)(uintptr_t)ask("js %s", code);
    size_t n = strlen(s);
    if (n && s[n - 1] == '\n')
        s[n - 1] = 0;
    char* last = strstr(s, "js: ");
    return last ? last + 4 : s;
}

/**
 * Wait until "state" shows no tab that loads, or a question, behind which pages stand still.
 * @return (void)
 */
void loaded(void) {
    f64 end = now_ms() + patient(2 * WAIT_MS);
    for (int ms = 2;; ms = MIN(ms + 2, 20)) {
        const char* s = ask("state");
        if (!has(s, "loading=1") || !strncmp(s, "ask ", 4))
            return;
        if (now_ms() > end)
            fail("still loading after %d s", 2 * WAIT_MS / 1000);
        host_sleep(ms);
    }
}

/**
 * Go to an address without waiting for the page.
 * @param url (const char*)
 * @return (void)
 */
void leave(const char* url) { tell("nav %s", url); }

/**
 * Go to an address and wait until nothing loads any more.
 * @param url (const char*)
 * @return (void)
 */
void go(const char* url) {
    leave(url);
    loaded();
}

/**
 * Show a page of the server with this body.
 * @param html (const char*)
 * @return (void)
 */
void show(const char* html) {
    const char* path = text("/page/%d", ++suite.page);
    serve(path, "text/html; charset=utf-8", text("<!DOCTYPE html><title>t</title>%s", html));
    go(text("~h~%s", path));
}

/**
 * Wait until code gives, or no longer gives, a text.
 * @param code (const char*)
 * @param what (const char*)
 * @param same (bool)
 * @return (void)
 */
static void wait_js(const char* code, const char* what, bool same) {
    f64 end         = now_ms() + patient(WAIT_MS);
    const char* got = "";
    what            = text("%s", what);
    for (int ms = 2;; ms = MIN(ms + 4, 40)) {
        got = js(code);
        if ((strcmp(got, what) == 0) == same)
            return;
        if (now_ms() > end)
            fail("%s is \"%.300s\", not \"%.300s\"", code, got, same ? what : "something else");
        host_sleep(ms);
    }
}

/**
 * Wait until code gives a text.
 * @param code (const char*)
 * @param want (const char*)
 * @return (void)
 */
void expect(const char* code, const char* want) { wait_js(code, want, true); }

/**
 * Wait until code gives another text.
 * @param code (const char*)
 * @param bad (const char*)
 * @return (void)
 */
void expect_not(const char* code, const char* bad) { wait_js(code, bad, false); }

/**
 * Wait until what a command prints has a text in it.
 * @param command_line (const char*)
 * @param part (const char*)
 * @return (void)
 */
void see_ask(const char* command_line, const char* part) {
    f64 end = now_ms() + patient(WAIT_MS);
    part    = text("%s", part);
    for (int ms = 2;; ms = MIN(ms + 4, 40)) {
        const char* got = ask("%s", command_line);
        if (has(got, part))
            return;
        if (now_ms() > end)
            fail("no \"%.300s\" in %s: %.800s", part, command_line, got);
        host_sleep(ms);
    }
}

/**
 * Wait until "state" has a text in it.
 * @param part (const char*)
 * @return (void)
 */
void see(const char* part) { see_ask("state", part); }

/**
 * Wait until a file has a text in it.
 * @param path (const char*) below the folder of the browser
 * @param part (const char*) "": it is enough that the file is there
 * @return (void)
 */
void see_file(const char* path, const char* part) {
    f64 end = now_ms() + patient(WAIT_MS);
    part    = text("%s", part);
    while (true) {
        Buf b   = {0};
        bool ok = file_read(text("~dir~/%s", path), &b) && str_find(buf_str(&b), str_c(part)) >= 0;
        const char* got = arena_str(&suite.texts, str_sub(buf_str(&b), 0, 300)).p;
        buf_free(&b);
        if (ok)
            return;
        if (now_ms() > end)
            fail("no \"%.300s\" in the file %s: %s", part, path, got ? got : "(empty or absent)");
        host_sleep(10);
    }
}

/**
 * Check that a file is not there.
 * @param path (const char*)
 * @return (void)
 */
void no_file(const char* path) {
    if (access(text("~dir~/%s", path), F_OK) == 0)
        fail("there is a file %s", path);
}

/**
 * Click the middle of an element of the page.
 * @param selector (const char*)
 * @return (void)
 */
void click(const char* selector) { click_times(selector, 1); }

/**
 * Click an element several times in a row.
 * @param selector (const char*)
 * @param times (int)
 * @return (void)
 */
void click_times(const char* selector, int times) {
    const char* got = ask("at %s", selector);
    if (*got)
        fail("cannot click: %s", got);
    ask("click @ 1 %d", times);
}

/**
 * Press a key, with the modifiers in front of it.
 * @param name (const char*) such as "a", "tab", "cmd+shift+z"
 * @return (void)
 */
void key(const char* name) {
    static const struct {
        const char *name, *line;
    } keys[] = {{"cr", "36 cr"},           {"esc", "53 esc"},    {"tab", "48 tab"},
                {"backtab", "48 backtab"}, {"del", "51 del"},    {"space", "49 space"},
                {"up", "126 up"},          {"down", "125 down"}, {"left", "123 left"},
                {"right", "124 right"},    {"home", "115 home"}, {"end", "119 end"}};

    const char* last = strrchr(name, '+');
    const char* bare = last && last[1] ? last + 1 : name;
    char held[40]    = "";
    if (bare != name)
        snprintf(held, sizeof held, "%.*s", (int)(bare - name - 1), name);
    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        if (!strcmp(bare, keys[i].name)) {
            ask("key %s %s", keys[i].line, held);
            return;
        }
    ask("key %d %s %s", bare[0] == 'z' ? 6 : bare[0] == 'a' ? 0 : 200, bare, held);
}

/**
 * Type a text, a key press for every character.
 * @param s (const char*)
 * @return (void)
 */
void type(const char* s) { ask("type %s", s); }

/**
 * Press a control of the browser's own interface, as assistive technology does.
 * @param name (const char*) how its name begins
 * @return (void)
 */
void press(const char* name) {
    const char* start = text("\"%s", name);
    see_ask("ax", start);
    char label[300] = "";
    for (int i = 0; i < 3; i++) {
        const char* at = strstr(ask("ax"), start);
        if (at && sscanf(at, "\"%299[^\"]", label) == 1 &&
            has(ask("axdo accessibilityPerformPress %s", label), "axdo: 1"))
            return;
    }
    fail("cannot press \"%s\"", label);
}

/**
 * Run a command of the menus.
 * @param cmd (int)
 * @return (void)
 */
void command(int cmd) { ask("cmd %d", cmd); }

/**
 * Wait for a question of the browser and answer it.
 * @param kind (const char*)
 * @param part (const char*) of its text
 * @param button (const char*)
 * @return (void)
 */
void answer(const char* kind, const char* part, const char* button) {
    see(text("ask %s", kind));
    const char* got = ask("state");
    if (!has(got, text("%s", part)))
        fail("no \"%s\" in the question: %.300s", part, got);
    got = ask("button %s", button);
    if (*got)
        fail("%s", got);
}

/**
 * Return where an element is in the window.
 * @param selector (const char*)
 * @return (Rect)
 */
Rect place(const char* selector) {
    Rect b;
    const char* got = ask("place %s", selector);
    if (sscanf(got, "place: %f %f %f %f", &b.x, &b.y, &b.w, &b.h) != 4)
        fail("place of %s: %s", selector, got);
    return b;
}

/**
 * Take a picture of the window.
 * @return (const Surface*) lives until the case ends
 */
const Surface* picture(void) {
    Buf b            = {0};
    const char* file = text("~dir~/picture%zu.png", suite.pictures.n);
    const char* got  = ask("shot %s", file);
    Image* im        = !*got && file_read(file, &b) ? image_decode(buf_str(&b)) : NULL;
    buf_free(&b);
    if (!im || !im->nframes)
        fail("no picture: %s", got);
    Surface* s      = im->frames[0].s;
    im->frames[0].s = NULL;
    image_free(im);
    vec_push(&suite.pictures, s);
    return s;
}

/**
 * Return how many pixels a point of the window has.
 * @param s (const Surface*)
 * @return (f32)
 */
static f32 scale_of(const Surface* s) {
    f32 w = 1000;
    sscanf(ask("state"), "window %*s %fx", &w);
    return (f32)s->w / w;
}

/**
 * Return the color at a point of the window.
 * @param s (const Surface*)
 * @param x (f32)
 * @param y (f32)
 * @return (u32) 0xRRGGBB
 */
u32 color_at(const Surface* s, f32 x, f32 y) {
    f32 k  = scale_of(s);
    int px = CLAMP((int)(x * k), 0, s->w - 1), py = CLAMP((int)(y * k), 0, s->h - 1);
    return s->px[py * s->stride + px] & 0xffffff;
}

/**
 * Tell whether two colors differ by no more than the tolerance in every channel.
 * @param a (u32)
 * @param b (u32)
 * @param tolerance (int)
 * @return (bool)
 */
bool near(u32 a, u32 b, int tolerance) {
    for (int i = 0; i < 24; i += 8)
        if (abs((int)(a >> i & 255) - (int)(b >> i & 255)) > tolerance)
            return false;
    return true;
}

/**
 * Wait until a place within an element has a color.
 * @param selector (const char*)
 * @param fx (f32) 0 at the left, 1 at the right
 * @param fy (f32)
 * @param want (u32)
 * @return (void)
 */
void expect_color(const char* selector, f32 fx, f32 fy, u32 want) {
    f64 end = now_ms() + patient(WAIT_MS);
    while (true) {
        Rect b  = place(selector);
        u32 got = color_at(picture(), b.x + b.w * fx, b.y + b.h * fy);
        if (near(got, want, 12))
            return;
        if (now_ms() > end)
            fail("%s is #%06x at %.2f %.2f, not #%06x", selector, got, fx, fy, want);
        host_sleep(20);
    }
}

/**
 * Compare two parts of a picture of the same size.
 * @param s (const Surface*)
 * @param a (Rect)
 * @param b (Rect)
 * @return (f32) the share of pixels that differ visibly, 0 to 1; 1 when the sizes differ
 */
f32 difference(const Surface* s, Rect a, Rect b) {
    f32 k = scale_of(s);
    int w = (int)(a.w * k), h = (int)(a.h * k), n = 0;
    if (abs(w - (int)(b.w * k)) > 1 || abs(h - (int)(b.h * k)) > 1 || w < 1 || h < 1)
        return 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int ax = CLAMP((int)(a.x * k) + x, 0, s->w - 1),
                bx = CLAMP((int)(b.x * k) + x, 0, s->w - 1);
            int ay = CLAMP((int)(a.y * k) + y, 0, s->h - 1),
                by = CLAMP((int)(b.y * k) + y, 0, s->h - 1);
            n += !near(s->px[ay * s->stride + ax], s->px[by * s->stride + bx], 24);
        }
    return (f32)n / (f32)(w * h);
}

/**
 * Count the pixels of a part of a picture that are unlike its first one.
 * @param s (const Surface*)
 * @param b (Rect)
 * @return (int)
 */
int ink(const Surface* s, Rect b) {
    f32 k  = scale_of(s);
    int x0 = CLAMP((int)(b.x * k), 0, s->w - 1), y0 = CLAMP((int)(b.y * k), 0, s->h - 1),
        x1 = MIN((int)((b.x + b.w) * k), s->w), y1 = MIN((int)((b.y + b.h) * k), s->h), n = 0;
    u32 ground = s->px[y0 * s->stride + x0];
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            n += !near(s->px[y * s->stride + x], ground, 24);
    return n;
}

/**
 * Bring the browser into the state every case expects: one window, one tab, no question.
 * @return (void)
 */
static void tidy_up(void) {
    if (suite.on && !suite.spoiled) {
        const char* s = ask("state");
        suite.spoiled = count_of(s, "\n  tab ") != 1 || count_of(s, "window ") != 1 ||
                        has(s, "ask ") || !has(s, "zoom=1.00") || !has(s, " 1000x700 ");
    }
    if (!suite.on || suite.spoiled)
        fresh();
}

/**
 * Run a case and print its verdict on one line.
 * @param c (const Case*)
 * @return (bool)
 */
static bool run_case(const Case* c) {
    f64 start    = now_ms();
    suite.failed = false;
    if (!setjmp(suite.out)) {
        tidy_up();
        if (c->run)
            c->run();
        else {
            show(c->page);
            expect(c->js, c->want);
        }
    }
    for (size_t i = 0; i < suite.pictures.n; i++)
        surface_free(suite.pictures.p[i]);
    suite.pictures.n = 0;
    server_offline(false);
    server_forget();
    arena_free(&suite.texts);
    suite.texts = (Arena){0};
    for (char* s = suite.why; *s; s++)
        if (*s == '\n')
            *s = ' ';
    printf("%s\t%s\t%.0f\t%s\n", suite.failed ? "FAIL" : "ok", c->name, now_ms() - start,
           suite.failed ? suite.why : "");
    fflush(stdout);
    return !suite.failed;
}

/**
 * Run the cases of an area that the arguments name, or all.
 * @param cases (const Case*)
 * @param n (size_t)
 * @param argc (int)
 * @param argv (char**)
 * @return (int) 0: all went well
 */
static int run_cases(const Case* cases, size_t n, int argc, char** argv) {
    bool ok = true, some = false;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--only=", 7))
            continue;
        some       = true;
        bool found = false;
        for (size_t k = 0; k < n; k++)
            if (!strcmp(argv[i] + 7, cases[k].name)) {
                found = true;
                ok &= run_case(&cases[k]);
            }
        if (!found)
            fprintf(stderr, "no case \"%s\"\n", argv[i] + 7);
        ok &= found;
    }
    for (size_t k = 0; k < n && !some; k++)
        ok &= run_case(&cases[k]);
    return !ok;
}

/**
 * Run the cases of an area.
 * @param area (const char*)
 * @param cases (const Case*)
 * @param n (size_t)
 * @param argc (int)
 * @param argv (char**) --browser=PROGRAM --dir=FOLDER [--only=CASE]... [--trace] or --list
 * @return (int)
 */
int suite_main(const char* area, const Case* cases, size_t n, int argc, char** argv) {
    const char* dir = "build/suite";
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--browser=", 10))
            suite.program = argv[i] + 10;
        else if (!strncmp(argv[i], "--dir=", 6))
            dir = argv[i] + 6;
        else if (!strcmp(argv[i], "--trace"))
            suite.trace = true;
        else if (!strcmp(argv[i], "--list")) {
            for (size_t k = 0; k < n; k++)
                printf("%s\n", cases[k].name);
            return 0;
        }
    }
    char here[4096] = "", folder[5000], ca[5100];
    if (dir[0] != '/' && !getcwd(here, sizeof here))
        return 2;
    snprintf(folder, sizeof folder, "%s%s%s/%s", here, *here ? "/" : "", dir, area);
    snprintf(ca, sizeof ca, "%s/ca.pem", folder);
    suite.dir = folder;
    host_remove(folder);
    if (!suite.program || !host_make_dir(folder) || !server_start(ca)) {
        fprintf(stderr, "%s: needs --browser=PROGRAM, a folder and free ports\n", area);
        return 2;
    }
    int bad = run_cases(cases, n, argc, argv);
    browser_kill();
    if (!bad)
        host_remove(folder);
    return bad;
}
