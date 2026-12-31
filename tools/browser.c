#include "../src/shell/shell.h"
#ifdef __linux__
#include "../src/shell/linux_app.h"
#endif
#include "os.h"
#include "../src/shell/agents.h"
#include "../src/shell/release.h"
#include "../src/shell/heads.h"
#include "../src/shell/dev.h"
#include "../src/shell/export.h"
#include "sandbox.h"
#include "web.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>

typedef struct Opts {
    bool mcp, headless, dom, markdown, layout, console, timing, get_only, block;
    bool links, assets, original, full, status;
    const char *shot, *pdf, *eval, *profile, *ui, *scene, *icon, *watch, *wait_for, *proxy;
    int w, h, icon_size, dark, jobs, memory;
    f32 scale;
    f64 timeout, stay, script;
    VEC(Str) urls;
} Opts;

/**
 * Print the command line help.
 * @param f (FILE*)
 * @return (void)
 */
static void usage(FILE* f) {
    fputs(
        "usage: browser [options] [URL...]\n"
        "  --profile=DIR          keep history, cookies and settings in DIR\n"
        "  --dark, --light        force the appearance\n"
        "  --remote-debugging-port=N  let programs on this computer that know the address, which "
        "is written to stderr, control the browser (0: any port); only with --profile. With "
        "--headless "
        "it runs without a window until such a program closes it\n"
        "  --proxy-server=ADDRESS  connect through http://HOST:PORT or socks5://HOST:PORT, or "
        "\"direct\", in place of the proxy of the system. A name and a password for it are taken "
        "from BROWSER_PROXY_LOGIN=NAME:PASSWORD in the environment\n"
        "  --new-window           a new window in the browser that runs\n"
        "  --private              a private window\n"
        "  --mcp                  connect an AI agent, on stdin and stdout, to the browser that "
        "runs\n"
        "headless, one URL or several:\n"
        "  --headless             load the page, do what the options below say, exit (0 = loaded)\n"
        "  --screenshot=FILE.png  --window-size=W,H (1280,800)  --scale=N (1)\n"
        "  --print-to-pdf=FILE.pdf  the page as it is printed, on A4 unless its rules say "
        "otherwise\n"
        "  --dump-dom  --dump-markdown  --dump-layout  --eval=JS  --console  --timeout=MS (30000)\n"
        "  --dump-links  --dump-assets  one address in each line, behind its kind\n"
        "  --dump-original        what the server sent for the document, decompressed\n"
        "  --full-page            the picture is of the whole page\n"
        "  --wait-for=SELECTOR    look at the page once it has such an element; without one within "
        "the timeout it has failed\n"
        "  --script-timeout=MS    a script that runs longer in one go is stopped\n"
        "  --stay=MS              look at the page no sooner than that, also when it is quiet\n"
        "  --get-only             pages may read, not send: no POST, beacons or WebSockets\n"
        "  --block                without ads and trackers, by the list that is built in\n"
        "  --jobs=N (4)           of several URLs, how many are loaded at once; what they give "
        "comes "
        "in their order, each below a line with its address, and files get its number: page-2.png. "
        "One that fails does not end the others, but the exit code is 1 then. With --profile it is "
        "one at a time\n"
        "  --status               in place of that line one of JSON: url, ok, exit, ms, bytes\n"
        "  --memory=MB (1024)     a page that needs more is given up, with several URLs always\n"
        "  --timing               where the time went, and what was still going on at a timeout\n"
        "looking at the browser's own interface:\n"
        "  --selftest-ui=FILE.png "
        "[--selftest-scene=normal|omnibox|find|downloads|crowded|newtab|inactive]\n"
        "  --write-icon=FILE.png [--icon-size=1024]\n",
        f);
}

/**
 * Match "name=value" and store the value; false for any other argument.
 * @param arg (const char*)
 * @param name (const char*)
 * @param v (const char**)
 * @return (bool)
 */
static bool opt(const char* arg, const char* name, const char** v) {
    size_t n = strlen(name);
    if (strncmp(arg, name, n) || arg[n] != '=')
        return false;
    *v = arg + n + 1;
    return true;
}

/**
 * Apply an option without a value; false when a is none.
 * @param a (const char*)
 * @param o (Opts*)
 * @return (bool)
 */
static bool switch_option(const char* a, Opts* o) {
    const struct {
        const char* name;
        bool* on;
    } switches[] = {{"--headless", &o->headless},
                    {"--mcp", &o->mcp},
                    {"--dump-dom", &o->dom},
                    {"--dump-markdown", &o->markdown},
                    {"--dump-layout", &o->layout},
                    {"--get-only", &o->get_only},
                    {"--timing", &o->timing},
                    {"--console", &o->console},
                    {"--dump-links", &o->links},
                    {"--dump-assets", &o->assets},
                    {"--dump-original", &o->original},
                    {"--full-page", &o->full},
                    {"--status", &o->status},
                    {"--block", &o->block},
                    {"--restore-tabs", &release_restoring},
                    {"--new-window", &start_window},
                    {"--private", &start_private}};

    for (size_t i = 0; i < ARRAY_LEN(switches); i++)
        if (!strcmp(a, switches[i].name)) {
            *switches[i].on = true;
            return true;
        }
    if (strcmp(a, "--dark") && strcmp(a, "--light"))
        return false;
    o->dark = !strcmp(a, "--dark");
    return true;
}

/**
 * Apply an option of the form --name=value; false when a is none.
 * @param a (const char*)
 * @param o (Opts*)
 * @return (bool)
 */
static bool value_option(const char* a, Opts* o) {
    const struct {
        const char *name, **value;
    } texts[] = {{"--screenshot", &o->shot},
                 {"--eval", &o->eval},
                 {"--wait-for", &o->wait_for},
                 {"--profile", &o->profile},
                 {"--selftest-ui", &o->ui},
                 {"--selftest-scene", &o->scene},
                 {"--drive", &drive_file},
                 {"--write-icon", &o->icon},
                 {"--print-to-pdf", &o->pdf},
                 {"--watch-update", &o->watch},
                 {"--moved-from", &install_from},
                 {"--proxy-server", &o->proxy},
                 {"--remote-debugging-port", &dev_option}};

    const char* v;
    for (size_t i = 0; i < ARRAY_LEN(texts); i++)
        if (opt(a, texts[i].name, &v)) {
            *texts[i].value = v;
            return true;
        }
    if (opt(a, "--icon-size", &v))
        o->icon_size = atoi(v);
    else if (opt(a, "--timeout", &v))
        o->timeout = atof(v);
    else if (opt(a, "--stay", &v))
        o->stay = atof(v);
    else if (opt(a, "--script-timeout", &v))
        o->script = atof(v);
    else if (opt(a, "--scale", &v))
        o->scale = (f32)atof(v);
    else if (opt(a, "--jobs", &v))
        o->jobs = atoi(v);
    else if (opt(a, "--memory", &v))
        o->memory = atoi(v);
    else
        return false;
    return true;
}

/**
 * Tell whether the window size, scale, timeout and icon size are usable.
 * @param o (const Opts*)
 * @return (bool)
 */
static bool in_range(const Opts* o) {
    return o->w >= 1 && o->h >= 1 && o->w <= 16384 && o->h <= 16384 && o->scale >= 0 &&
           o->scale <= 8 && o->timeout >= 0 && o->stay >= 0 && o->script >= 0 && o->jobs >= 1 &&
           o->jobs <= HEADS_MAX && o->memory >= 0 && o->memory <= 1 << 20 && o->icon_size >= 16 &&
           o->icon_size <= 2048;
}

/**
 * Have everything go through the proxy that was named.
 * @param how (const char*) or NULL
 * @return (bool) false when it is none
 */
static bool use_proxy(const char* how) {
    const char* login = getenv("BROWSER_PROXY_LOGIN");
    if (!how)
        return true;
    if (strcmp(how, "direct") && !net_proxy_ok(str_c(how))) {
        fprintf(stderr, "browser: --proxy-server wants http://HOST:PORT, socks5://HOST:PORT or "
                        "direct\n");
        return false;
    }
    net_proxy_start(str_c(how), str_c(login ? login : ""));
    proxy_fixed = true;
    return true;
}

/**
 * Parse the command line: -1 to go on, else the exit code of the program.
 * @param argc (int)
 * @param argv (char**)
 * @param o (Opts*)
 * @return (int)
 */
static int parse(int argc, char** argv, Opts* o) {
    *o = (Opts){.w         = 1280,
                .h         = 800,
                .scale     = 0,
                .timeout   = 30000,
                .dark      = -1,
                .icon_size = 1024,
                .jobs      = HEADS_USUAL};
    const char* v;
    bool more = true;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!more || a[0] != '-' || !a[1]) {
            vec_push(&o->urls, str_c(a));
            continue;
        }
        if (switch_option(a, o) || value_option(a, o))
            continue;
        if (!strcmp(a, "--"))
            more = false;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            usage(stdout);
            return 0;
        } else if (opt(a, "--window-size", &v)) {
            if (sscanf(v, "%d%*[,x]%d", &o->w, &o->h) != 2) {
                fprintf(stderr, "browser: --window-size wants W,H\n");
                return 2;
            }
        } else if (!strncmp(a, "-psn", 4) || !strncmp(a, "-NS", 3) || !strncmp(a, "-Apple", 6)) {
            if (a[1] != 'p' && i + 1 < argc)
                i++;
        } else {
            fprintf(stderr, "browser: unknown option %s\n", a);
            usage(stderr);
            return 2;
        }
    }
    if (!in_range(o)) {
        fprintf(stderr, "browser: a number is out of range\n");
        return 2;
    }
    return use_proxy(o->proxy) ? -1 : 2;
}

typedef struct Head {
    bool failed, console;
    Str why;
    Page* page;
    Profile prof;
} Head;

/**
 * Build internal and error pages for the headless page host; remembers a failed load.
 * @param ud (void*)
 * @param p (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (bool)
 */
static bool h_build(void* ud, Page* p, Document* d, Str url, Str err) {
    Head* h = ud;
    if (!err.n)
        return pages_build(&h->prof, p, d, url);
    h->failed = true;
    fprintf(stderr, "browser: " STR_FMT ": " STR_FMT "\n", STR_ARG(url), STR_ARG(err));
    pages_error(p, d, url, err);
    return true;
}

/**
 * Print a console message to stderr when --console is given.
 * @param ud (void*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
static void h_console(void* ud, int level, Str text, Str file, int line) {
    Head* h = ud;
    if (h->console)
        fprintf(stderr, "console: " STR_FMT " (" STR_FMT ":%d)\n", STR_ARG(text), STR_ARG(file),
                line);
}

/**
 * Refuse ads and trackers when --block is given.
 * @param ud (void*)
 * @param url (Str)
 * @param dest (Str)
 * @return (bool)
 */
static bool h_block(void* ud, Str url, Str dest) {
    const Head* h = ud;
    return h->page && block_wants(page_url(h->page)->href, url, dest);
}

/**
 * Write a buffer to stdout with a newline at its end; false on a write error.
 * @param b (const Buf*)
 * @return (bool)
 */
static bool out_line(const Buf* b) {
    fwrite(b->p, 1, b->n, stdout);
    if (!b->n || b->p[b->n - 1] != '\n')
        putchar('\n');
    return !ferror(stdout);
}

static f64 script_most;

/**
 * BrowserConfig.stuck with --script-timeout.
 * @param p (Page*)
 * @param ms (f64)
 * @return (int)
 */
static int stuck(Page* p, f64 ms) {
    UNUSED(p);
    if (ms <= script_most)
        return STUCK_GO_ON;
    fputs("browser: a script took too long and was stopped\n", stderr);
    return STUCK_STOP;
}

/**
 * Wait until a page has an element.
 * @param p (Page*)
 * @param selector (const char*)
 * @param until (f64) of now_ms()
 * @return (bool) false after saying that it has not come
 */
static bool wait_for(Page* p, const char* selector, f64 until) {
    Buf js = {0}, got = {0};
    bool is = false;
    dev_put(&js, "!!document.querySelector(%z)", selector);
    for (;;) {
        got.n = 0;
        page_eval(p, buf_str(&js), &got);
        is = str_eq(buf_str(&got), S("true"));
        if (is || now_ms() >= until)
            break;
        page_run(p, 50);
        os_sleep(10);
    }
    if (!is)
        fprintf(stderr, "browser: nothing fits %s\n", selector);
    buf_free(&js);
    buf_free(&got);
    return is;
}

/**
 * Save a picture of a loaded page, of what is in view or of all of it.
 * @param p (Page*)
 * @param o (const Opts*)
 * @param scale (f32)
 * @return (bool)
 */
static bool write_picture(Page* p, const Opts* o, f32 scale) {
    enum { PIXELS_MAX = 400000000, SIDE_MAX = 65535 };

    Rect r = {0, 0, (f32)o->w, (f32)o->h};
    Buf b  = {0};
    page_update_rendering(p);
    if (o->full) {
        page_eval(p, S("Math.max(document.documentElement.scrollHeight, innerHeight)"), &b);
        buf_putc(&b, 0);
        r.h = MAX(r.h, (f32)atof(b.p));
        b.n = 0;
    }
    const f64 w = round((f64)r.w * scale), h = round((f64)r.h * scale);
    Surface* s = h <= SIDE_MAX && w * h <= PIXELS_MAX ? surface_new((int)w, (int)h) : NULL;
    if (s && o->full)
        page_paint_part(p, r, scale, s);
    else if (s)
        page_paint(p, s);
    const bool ok = s && png_encode(s, &b) && file_write(o->shot, buf_str(&b));
    if (!ok)
        fprintf(stderr, "browser: could not write %s\n", o->shot);
    if (s)
        surface_free(s);
    buf_free(&b);
    return ok;
}

/**
 * Print a loaded page into a file.
 * @param p (Page*)
 * @param path (const char*) NULL: that is not wanted
 * @return (bool)
 */
static bool write_pdf(Page* p, const char* path) {
    if (!path)
        return true;
    const PrintSetup set = {
        .w = 793.70f, .h = 1122.52f, .scale = 1, .fit = true, .backgrounds = true};
    Buf out = {0};
    bool ok = page_print_begin(p, &set);
    for (const f64 end = now_ms() + 5000; ok && page_print_loading(p) && now_ms() < end;)
        page_run(p, 100);
    ok = ok && page_print_layout(p, &set) && page_print_pdf(p, NULL, &out);
    page_print_end(p);
    ok = ok && file_write(path, buf_str(&out));
    if (!ok)
        fprintf(stderr, "browser: could not write %s\n", path);
    buf_free(&out);
    return ok;
}

/**
 * Print a loaded page as Markdown, and say on stderr whether it is all of it.
 * @param p (Page*)
 * @return (void)
 */
static void dump_markdown(Page* p) {
    Buf out            = {0};
    app.prof.set.block = true;
    fputs(export_dump(p, &out) ? "browser: the article of the page\n" : "browser: the whole page\n",
          stderr);
    out_line(&out);
    buf_free(&out);
}

/**
 * Turn an address or the path of a file into an address.
 * @param in (Str)
 * @param url (Buf*)
 * @return (bool) false after saying that it is neither
 */
static bool what_to_open(Str in, Buf* url) {
    Buf real = {0};
    char* z  = str_dupz(in);
    bool ok  = true;
    if (str_find(in, S("://")) < 0 && os_readable(z) && os_full_path(z, &real)) {
        buf_puts(url, real.p[0] == '/' ? S("file://") : S("file:///"));
        url_percent_encode(str_c(real.p), "path", url);
    } else if (omni_classify(in, 0, url) != OMNI_URL) {
        fprintf(stderr, "browser: not an address or a file: %s\n", z);
        ok = false;
    }
    free(z);
    buf_free(&real);
    return ok;
}

/**
 * Go on with a page that is quiet: some show themselves only after a time.
 * @param b (Browser*)
 * @param p (Page*)
 * @param until (f64) of now_ms()
 * @return (void)
 */
static void stay_on(Browser* b, Page* p, f64 until) {
    for (f64 now; (now = now_ms()) < until;) {
        page_step(p, 50);
        os_bell_wait(net_fd(browser_net(b)), CLAMP(MIN(page_next_wake(p), until) - now, 1, 50));
    }
}

/**
 * Print what is wanted of a loaded page as text.
 * @param p (Page*)
 * @param o (const Opts*)
 * @param original (const Buf*) what the server sent
 * @return (void)
 */
static void say_all(Page* p, const Opts* o, const Buf* original) {
    Buf out = {0};
    if (o->eval) {
        page_eval(p, str_c(o->eval), &out);
        out_line(&out);
        page_run(p, MIN(o->timeout, 1000));
    }
    if (o->dom && page_document(p)) {
        out.n = 0;
        html_serialize(&page_document(p)->n, false, &out);
        out_line(&out);
    }
    if (o->markdown)
        dump_markdown(p);
    if (o->original)
        fwrite(original->p, 1, original->n, stdout);
    for (int k = 0; k < 2; k++)
        if (k ? o->assets : o->links) {
            out.n = 0;
            heads_list(p, k, &out);
            fwrite(out.p, 1, out.n, stdout);
        }
    if (o->layout) {
        page_update_rendering(p);
        if (page_layout(p)) {
            out.n = 0;
            layout_dump(page_layout(p), &out);
            out_line(&out);
        }
    }
    buf_free(&out);
}

/**
 * Load one URL, produce the requested output and return the exit code.
 * @param o (const Opts*)
 * @return (int)
 */
static int headless(const Opts* o) {
    if (o->memory)
        heads_limit(o->memory);
    Buf url = {0};
    if (!what_to_open(o->urls.p[0], &url)) {
        buf_free(&url);
        return 2;
    }
    Head h      = {.console = o->console};
    script_most = o->script;
    profile_open(&h.prof, NULL, NULL);
    f32 scale  = o->scale > 0 ? o->scale : 1;
    bool dark  = o->dark == 1;
    Browser* b = browser_new(&(BrowserConfig){.profile_dir    = o->profile,
                                              .dark           = dark,
                                              .get_only       = o->get_only,
                                              .stuck          = o->script > 0 ? stuck : NULL,
                                              .profile_script = o->timing});
    if (!b) {
        fprintf(stderr, "browser: the engine did not start\n");
        return 1;
    }
    HeadsOriginal whole = {0};
    if (o->original)
        heads_keep(browser_net(b), &whole);
    Page* p = page_new(b,
                       &(PageHost){.ud         = &h,
                                   .console    = h_console,
                                   .build_page = h_build,
                                   .block      = o->block ? h_block : NULL},
                       o->w, o->h, scale);
    h.page  = p;
    int rc  = 0;
    page_set_dark(p, dark);
    const f64 stay = now_ms() + MIN(o->stay, o->timeout);
    page_navigate(p, buf_str(&url));
    Buf out = {0};
    if (!page_run(p, o->timeout) && o->timing) {
        fprintf(stderr, "not idle after %.0f ms:\n", o->timeout);
        page_pending(p, &out);
        fwrite(out.p, 1, out.n, stderr);
    }
    if (o->wait_for && !wait_for(p, o->wait_for, now_ms() + o->timeout))
        rc = 1;
    stay_on(b, p, o->stay ? MAX(stay, now_ms() + 500) : stay);
    say_all(p, o, &whole.body);
    if (o->shot && !write_picture(p, o, scale))
        rc = 1;
    if (!write_pdf(p, o->pdf))
        rc = 1;
    if (o->timing) {
        out.n = 0;
        browser_timing(b, &out);
        fwrite(out.p, 1, out.n, stderr);
    }
    if (h.failed)
        rc = 1;
    buf_free(&out);
    buf_free(&url);
    page_free(p);
    browser_free(b);
    buf_free(&whole.body);
    profile_close(&h.prof);
    return fflush(stdout) == 0 ? rc : 1;
}

/**
 * Load the addresses: one here, several each in a process of its own that gets the same options.
 * @param o (const Opts*)
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
static int headless_all(const Opts* o, int argc, char** argv) {
    VEC(const char*) options = {0}, files = {0};
    char memory[32];
    const char* v;
    if (!o->urls.n) {
        fprintf(stderr, "browser: --headless wants a URL\n");
        return 2;
    }
    if (o->urls.n == 1 && !o->status)
        return headless(o);
    for (int i = 1; i < argc && strcmp(argv[i], "--"); i++) {
        if (argv[i][0] != '-' || opt(argv[i], "--jobs", &v) || opt(argv[i], "--memory", &v) ||
            !strcmp(argv[i], "--status"))
            continue;
        if (opt(argv[i], "--screenshot", &v) || opt(argv[i], "--print-to-pdf", &v))
            vec_push(&files, argv[i]);
        else
            vec_push(&options, argv[i]);
    }
    snprintf(memory, sizeof memory, "--memory=%d", o->memory ? o->memory : HEADS_MEMORY);
    vec_push(&options, memory);
    const HeadsWish w = {.program  = argv[0],
                         .options  = options.p,
                         .files    = files.p,
                         .urls     = o->urls.p,
                         .noptions = (int)options.n,
                         .nfiles   = (int)files.n,
                         .nurls    = (int)o->urls.n,
                         .status   = o->status,
                         .jobs     = o->profile ? 1 : o->jobs,
                         .each_ms  = o->timeout + o->stay};
    const int r       = heads_run(&w);
    vec_free(&options);
    vec_free(&files);
    return r;
}

/**
 * Start the new version of this browser and see that it runs, as the old version does after it was
 * replaced.
 * @param o (const Opts*)
 * @return (int)
 */
static int watch_update(const Opts* o) {
    VEC(char*) args = {0};
    for (size_t i = 0; i < o->urls.n; i++)
        vec_push(&args, (char*)o->urls.p[i].p);
    int r = stage_watch(o->watch, args.p, (int)args.n);
    vec_free(&args);
    return r;
}

/**
 * Tell whether connections are to be in a process of their own: BROWSER_NETWORK_PROCESS=0 says no.
 * @return (bool)
 */
static bool connections_apart(void) {
#if defined(__APPLE__) || defined(__linux__)
    const char* say = getenv("BROWSER_NETWORK_PROCESS");
    return !say || strcmp(say, "0") != 0;
#else
    return false;
#endif
}

/**
 * Have confined processes do the work that needs one, as far as their programs are there.
 * @return (void)
 */
static void start_children(void) {
    if (connections_apart()) {
        const bool net = network_install(), phones = phones_install();
        if (!net || !phones)
            fprintf(stderr, "browser: no browser-child-net, or no way to confine it: connections "
                            "are in this process\n");
    }
    pac_install();
    if (!(decoder_install() && demuxer_install() && pdffile_install()))
        fprintf(stderr, "browser: no browser-child, files are decoded in this process\n");
}

/**
 * Prepare to ask the system for its proxy, or to pretend in the suite, which has every other
 * command over the browser too.
 * @return (void)
 */
static void look_for_proxy(void) {
    if (drive_file)
        net_system_pretend(str_c(getenv("BROWSER_SYSTEM_PROXY")));
#ifdef __linux__
    desktop_proxy_start();
#endif
}

/**
 * Start the browser: the app, the headless loader or a self-test, by the options.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    Opts o;
    os_args(&argc, &argv);
    int r = parse(argc, argv, &o);
    if (r < 0 && o.mcp)
        r = agents_bridge(o.profile);
    if (r < 0) {
        web_set_driven(o.headless || drive_file || dev_option);
        look_for_proxy();
        if (!o.watch)
            start_children();
        if (o.watch)
            r = watch_update(&o);
        else if (o.ui)
            r = !shell_selftest_ui(o.ui, o.scene, o.w == 1280 && o.h == 800 ? 0 : o.w,
                                   o.w == 1280 && o.h == 800 ? 0 : o.h, o.scale);
        else if (o.icon)
            r = !shell_write_icon(o.icon, o.icon_size);
        else if (o.headless && !dev_option)
            r = headless_all(&o, argc, argv);
        else if (o.shot || o.pdf || o.dom || o.markdown || o.layout || o.eval) {
            fprintf(stderr, "browser: that option needs --headless\n");
            r = 2;
        } else if (dev_option && !o.profile) {
            fprintf(stderr, "browser: --remote-debugging-port wants a --profile of its own\n");
            r = 2;
        } else {
            if (o.headless) {
                drive_file = DRIVE_NOBODY;
                setenv("DRIVE_HIDDEN", "1", 1);
            }
            release_load();
            stage_boot(argv + 1);
            r = shell_main(o.profile, o.urls.p, (int)o.urls.n, o.dark);
        }
    }
    vec_free(&o.urls);
    return r;
}
