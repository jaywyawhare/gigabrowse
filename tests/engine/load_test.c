#ifdef NO_PAINT
#define FAKE_PAINT
#endif
#include "os.h"
#include "fake_web.h"
#include "server.h"
#include "image.h"

/**
 * Stand in for web_sealed.
 * @return (void)
 */
void web_sealed(void) {}

/**
 * Stand in for web_idb_elsewhere.
 * @param f (const WebDbFiles*)
 * @return (void)
 */
void web_idb_elsewhere(const WebDbFiles* f) {}

/**
 * Stand in for web_idb_path.
 * @param dir (Str)
 * @param origin (Str)
 * @param id (Str)
 * @param path (Buf*)
 * @return (bool)
 */
bool web_idb_path(Str dir, Str origin, Str id, Buf* path) { return false; }

/**
 * Stand in for web_idb_is_of.
 * @param bytes (Str)
 * @param origin (Str)
 * @return (bool)
 */
bool web_idb_is_of(Str bytes, Str origin) { return false; }

/**
 * Stand in for web_idb_ids.
 * @param origin (Str)
 * @param out (Buf*)
 * @return (void)
 */
void web_idb_ids(Str origin, Buf* out) {}

/**
 * Stand in for web_idb_head.
 * @param bytes (Str)
 * @return (size_t)
 */
size_t web_idb_head(Str bytes) { return 0; }

/**
 * Stand in for page_fullscreen.
 * @param p (Page*)
 * @return (bool)
 */
bool page_fullscreen(Page* p) { return false; }

#define LOG_EVENTS                                                                                 \
    "<script>on('*', (t, n) => { if (!/scroll|resize|page|unload|visibility/.test(t)) log(t + "    \
    "'@' + n) })</script>"
#define PNG1                                                                                       \
    "data:image/"                                                                                  \
    "png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+"                     \
    "M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="
static char g_away[64], g_back[64], g_away_f[64], g_back_f[64];

static const Route routes[] = {
    {"/order", "text/html",
     LOG_EVENTS "<body id=body><script>log('inline1')</script><script id=d1 src=/slow.js "
                "defer></script><script id=d2 src=/fast.js defer></script>"
                "<script id=b src=/blocking.js></script><script>log('after-blocking')</script><p "
                "id=p>x</p><script>log('end')</script>",
     0, 0, NULL, 0},
    {"/slow.js", "text/javascript", "log('slow')", 80, 0, NULL, 0},
    {"/fast.js", "text/javascript", "log('fast')", 0, 0, NULL, 0},
    {"/blocking.js", "text/javascript",
     "log('blocking'); write('<script>log(\"written\")<\\/script>')", 30, 0, NULL, 0},
    {"/css", "text/html",
     LOG_EVENTS "<link id=l rel=stylesheet href=/slow.css><body><div "
                "id=w>a</div><script>log('width=' + width('w'))</script>",
     0, 0, NULL, 0},
    {"/charset", "text/html; charset=windows-1252",
     "<!doctype html><link rel=stylesheet href=/charset.css><body><div id=w class=\xC3\xA9>a</div>",
     0, 0, NULL, 0},
    {"/charset.css", "text/css", "@charset \"utf-8\"; .\xC3\x83\xC2\xA9 { width: 7px }", 0, 0, NULL,
     0},
    {"/slow.css", "text/css", "@import '/sub.css'; #w { height: 5px }", 50, 0, NULL, 0},
    {"/sub.css", "text/css", "#w { width: 123px }", 50, 0, NULL, 0},
    {"/unstyled", "text/html",
     "<!doctype html><style>#w { width: 10px }</style><link rel=stylesheet href=/late.css><body>"
     "<div id=w>a</div>",
     0, 0, NULL, 0},
    {"/late.css", "text/css", "#w { width: 50px; transition: width 9s }", 500, 0, NULL, 0},
    {"/err", "text/html",
     LOG_EVENTS
     "<script id=s src=/missing.js></script><img id=i src=/missing.png><img id=ok src=\"" PNG1
     "\"><link id=l rel=stylesheet href=/missing.css>",
     0, 0, NULL, 0},
    {"/dyn", "text/html",
     LOG_EVENTS "<body id=body><script>insert('body', '<script id=x src=/slow.js><\\/script>', "
                "false); insert('body', '<script id=y src=/fast.js><\\/script>', false);"
                "insert('body', '<script>log(\"sync\")<\\/script>'); log('after')</script>",
     0, 0, NULL, 0},
    {"/frames", "text/html",
     LOG_EVENTS "<body><iframe id=a src=/child></iframe><iframe id=b srcdoc='<p "
                "id=q>hi'></iframe><iframe id=c src='data:text/html,<p id=q>hi'></iframe><iframe "
                "id=d sandbox src=/child></iframe><iframe id=e></iframe>",
     0, 0, NULL, 0},
    {"/child", "text/html", "<script>var who = 'child'; log('child-script')</script><body>", 40, 0,
     NULL, 0},
    {"/deny", "text/html", "<script>log('must not run')</script>", 0, 0,
     "X-Frame-Options: DENY\r\n", 0},
    {"/denied", "text/html", LOG_EVENTS "<iframe id=a src=/deny></iframe>", 0, 0, NULL, 0},
    {"/a", "text/html",
     "<title> Page\n A </title><script>log('A')</script><h1 id=h "
     "style='margin-top:3000px'>h</h1><div style='height:3000px'>",
     0, 0, NULL, 0},
    {"/b", "text/html", "<title>B</title><script>log('B')</script>", 0, 0, NULL, 0},
    {"/to-app", "text/plain", "", 0, 302, "Location: someapp://signed-in?code=1\r\n", 0},
    {"/to-data", "text/plain", "", 0, 302, "Location: data:text/html,x\r\n", 0},
    {"/trickle", "text/html", "<body>first<p id=p>second", 0, 0, NULL, -11},
    {"/late-meta", "text/html",
     "<!--"
     "012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012"
     "345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345"
     "6789012345678901234567890123456789"
     "012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012"
     "345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345"
     "6789012345678901234567890123456789"
     "012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012"
     "345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345"
     "6789012345678901234567890123456789"
     "012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012"
     "345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345"
     "6789012345678901234567890123456789"
     "012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012"
     "345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345"
     "6789012345678901234567890123456789"
     "--><meta charset=windows-1251><p id=p>\xcf\xf0\xe8</p>",
     0, 0, NULL, 0},
    {"/cp", "text/html; charset=windows-1251", "<p id=p>\xcf\xf0\xe8</p>", 0, 0, NULL, 9},
    {"/sheet-charsets", "text/html; charset=windows-1251",
     "<link rel=stylesheet href=/by-rule.css><style>@import '/by-page.css';</style>"
     "<body><div id=\xcf>a</div><div id=\xf0>b</div>"
     "<script>log(width('\xcf') + ' ' + width('\xf0'))</script>",
     0, 0, NULL, 0},
    {"/by-rule.css", "text/css", "@charset \"utf-8\"; #\xd0\x9f { width: 11px }", 0, 0, NULL, 0},
    {"/by-page.css", "text/css", "#\xf0 { width: 12px }", 0, 0, NULL, 0},
    {"/refresh", "text/html",
     "<meta http-equiv=refresh content='0; URL=/b'><script>log('R')</script>", 0, 0, NULL, 0},
    {"/text", "text/plain", "a <b> &amp; c", 0, 0, NULL, 0},
    {"/x.xml", "application/xhtml+xml",
     "<html xmlns='http://www.w3.org/1999/xhtml'><body><p "
     "id='p'>x</p><script>log('xml')</script></body></html>",
     0, 0, NULL, 0},
    {"/pic", "image/svg+xml",
     "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='30'><rect width='40' height='30' "
     "fill='red'/></svg>",
     0, 0, NULL, 0},
    {"/imgs", "text/html",
     LOG_EVENTS "<img id=v src=/pic><picture><source media='(min-width: 1px)' srcset='/pic?1 1x, "
                "/pic?2 2x'><img id=s src=/none></picture><img id=w srcset='/pic?a 400w, /pic?b "
                "1600w' sizes='calc(50vw + 10px)'>",
     0, 0, NULL, 0},
    {"/icons.svg", "image/svg+xml",
     "<svg xmlns='http://www.w3.org/2000/svg'><symbol id='a' viewBox='0 0 1 1'><path d='M0 "
     "0h1v1H0z'/></symbol></svg>",
     30, 0, NULL, 0},
    {"/uses", "text/html",
     LOG_EVENTS
     "<body style='margin:0;color:rgb(1,2,3)'><svg style='display:block' width=20 height=20 "
     "fill=currentColor><use href='/icons.svg#a'/></svg><svg style='display:block' width=20 "
     "height=20 fill=blue><use id=u xlink:href='icons.svg#a'/></svg>"
     "<svg style='display:block' width=20 height=20><use "
     "href='http://b.localhost/icons.svg#a'/></svg><svg style='display:block' width=20 height=20 "
     "fill=lime><use id=w href='#none'/></svg>",
     0, 0, NULL, 0},
    {"/big.png", "image/png", "@binary", 0, 0, NULL, 0},
    {"/big", "text/html",
     LOG_EVENTS "<body id=body><img id=a src=/big.png><img id=b src=/big.png><img id=c "
                "src='/big.png?2'><div id=d style='height:9px;background:url(/big.png?3)'></div>",
     0, 0, NULL, 0},
    {"/dl", "application/zip", "PK", 0, 0, NULL, 0},
    {"/204", "text/html", "", 0, 204, NULL, 0},
    {"/500", "text/html", "", 0, 500, NULL, 0},
    {"/500-words", "text/html", "<p id=p>sorry", 0, 500, NULL, 0},
    {"/link-b", "text/html", "<a id=a href=/b>b</a><a id=f href='#frag'>f</a>", 0, 0, NULL, 0},
    {"/csp", "text/html",
     "<script nonce=n>on('*', (t, n) => { if (!/scroll|resize|page|unload|visibility/.test(t)) "
     "log(t + '@' + n) })</script>"
     "<script>log('no nonce')</script><script nonce=n>log('nonce')</script><script "
     "src=/fast.js></script><script nonce=n src=/slow.js></script><img id=i src=/pic><img id=j "
     "src='http://b.localhost/x'>"
     "<style>#p { width: 10px }</style><p id=p style='display:inline-block'>x</p><iframe id=f "
     "src=/child></iframe><object id=o data=/pic></object>",
     0, 0,
     "Content-Security-Policy: script-src 'nonce-n'; img-src 'self'; style-src 'none', frame-src "
     "'none'\r\nContent-Security-Policy: object-src 'none'\r\n",
     0},
    {"/csp-hops", "text/html",
     LOG_EVENTS "<img id=i src=/away><img id=j src=/stay><iframe id=f src=/away-f></iframe>", 0, 0,
     "Content-Security-Policy: img-src 'self'; frame-src 'self'\r\n", 0},
    {"/away", "text/plain", "", 0, 302, g_away, 0},
    {"/back", "text/plain", "", 0, 302, g_back, 0},
    {"/away-f", "text/plain", "", 0, 302, g_away_f, 0},
    {"/back-f", "text/plain", "", 0, 302, g_back_f, 0},
    {"/stay", "text/plain", "", 0, 302, "Location: /pic\r\n", 0},
    {"/csp-hash", "text/html", "<script>log('hashed')</script><script>log('other')</script>", 0, 0,
     "Content-Security-Policy: script-src 'unsafe-inline' "
     "'sha256-kaUotn+dde26Hq+yY1HzcJZ3VmJdl/D4SSx523xIPGA='\r\n",
     0},
    {"/csp-meta", "text/html",
     "<head><script>log('before')</script><meta http-equiv=content-security-policy "
     "content=\"script-src 'self'; frame-ancestors 'none'\"><script>log('after')</script><script "
     "src=/fast.js></script></head>",
     0, 0, NULL, 0},
    {"/csp-report", "text/html", LOG_EVENTS "<script>log('ran')</script>", 0, 0,
     "Content-Security-Policy-Report-Only: script-src 'none'\r\n", 0},
    {"/csp-strict", "text/html",
     "<body id=body><script nonce=n>insert('body', '<script src=/fast.js></scr' + 'ipt>'); "
     "log('strict')</script><script src=/slow.js></script>",
     0, 0, "Content-Security-Policy: script-src 'strict-dynamic' 'nonce-n'\r\n", 0},
    {"/csp-inherit", "text/html",
     "<body><iframe srcdoc=\"<script>log('inherited')</script>\"></iframe>", 0, 0,
     "Content-Security-Policy: script-src 'none'\r\n", 0},
    {"/csp-sandbox", "text/html", "<script>log('must not run')</script><p id=p>x", 0, 0,
     "Content-Security-Policy: sandbox\r\n", 0},
    {"/csp-base", "text/html",
     "<head><base href='http://b.localhost/'></head><body><img id=i src=/pic>", 0, 0,
     "Content-Security-Policy: base-uri 'self'\r\n", 0},
    {"/anc-none", "text/html", "<script>log('must not run')</script>", 0, 0,
     "Content-Security-Policy: frame-ancestors 'none'\r\n", 0},
    {"/anc-self", "text/html", "<script>log('framed')</script>", 0, 0,
     "Content-Security-Policy: frame-ancestors 'self'\r\nX-Frame-Options: DENY\r\n", 0},
    {"/anc", "text/html", "<iframe src=/anc-none></iframe><iframe src=/anc-self></iframe>", 0, 0,
     NULL, 0},
    {"/pre", "text/html",
     LOG_EVENTS "<link id=l rel=preload as=script href=/slow.js><link id=m rel=preload as=image "
                "href=/pic><link id=e rel=preload as=script href=/missing.js><script id=a "
                "src=/blocking.js></script>"
                "<!-- <script src=/never.js></script> --><script>'<script "
                "src=/never.js>'</script><script id=b src=/slow.js></script><link id=s "
                "rel=stylesheet href=/slow.css><img id=i src=/pic><body>",
     0, 0, NULL, 0},
    {"/pre-header", "text/html", "<body>", 0, 0,
     "Link: junk; rel=preload; as=style, </slow.css>; REL=\"x preload\"; as=style; title=\", "
     "</never.css>; rel=preload; as=style\"\r\nLink: </blocking.js>;;rel=preload;as=script, "
     "</never.css>; rel=preload; as=style; media=print, </pic>; rel=other; as=image, "
     "<http://b.localhost:1>; rel=preconnect, <no-end; rel=preload; as=style\r\n",
     0},
    {"/lazy", "text/html",
     LOG_EVENTS "<body id=body><iframe id=near loading=lazy src=/child></iframe><div "
                "style='height:6000px'></div><iframe id=far loading=lazy src=/b></iframe>",
     0, 0, NULL, 0},
    {"/objects", "text/html",
     LOG_EVENTS "<body id=body><object id=a data=/pic><p id=pa>fallback</p></object><object id=b "
                "data=/missing><p id=pb style='width:30px'>fallback</p></object><object id=c "
                "data=/child width=100></object><embed id=d src=/pic width=20>",
     0, 0, NULL, 0},
    {"/rest", "text/html",
     "<title>Rest</title><script>log('rest'); on('*', (t, n) => { if "
     "(/page|^unload|visibility|pop/.test(t)) log(t) }); var kept = 0</script><body id=body>"
     "<iframe id=f src=/rest-child></iframe><div style='height:5000px'>",
     0, 0, "Cache-Control: no-cache\r\n", 0},
    {"/rest-child", "text/html", "<script>var who = 'child'</script>", 0, 0,
     "Cache-Control: no-cache\r\n", 0},
    {"/rest-b", "text/html", "<script>log('B')</script>", 0, 0, "Cache-Control: no-cache\r\n", 0},
    {"/rest-moves", "text/html",
     "<body>needle<script>var kept = 7; on('pagehide', () => nav('/rest-b')); on('*', (t) => { if "
     "(/page/.test(t)) log(t) })</script>",
     0, 0, "Cache-Control: no-cache\r\n", 0},
    {"/no-store", "text/html", "<script>log('no-store')</script>", 0, 0,
     "Cache-Control: private, No-Store\r\n", 0},
    {0}};

typedef struct Host {
    Buf titles, urls, errors, dl, outside;
    int loads;
    bool busy;
    Page* self;
    bool free_on_title;
} Host;

/**
 * Log a title, freeing the page from inside the callback when asked to (PageHost.title).
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_title(void* ud, Str s) {
    Host* h = ud;
    buf_putc(&h->titles, '[');
    buf_puts(&h->titles, s);
    buf_putc(&h->titles, ']');
    if (h->free_on_title)
        page_free(h->self);
}

/**
 * Log an address change without scheme and host (PageHost.url).
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_url(void* ud, Str s) {
    Host* h     = ud;
    ptrdiff_t k = str_find(str_sub(s, 8, s.n), S("/"));
    buf_puts(&h->urls, str_starts(s, S("http")) ? str_sub(s, 8 + (size_t)k, s.n) : s);
    buf_putc(&h->urls, ' ');
}

/**
 * Log a load error and supply the error page (PageHost.error_page).
 * @param ud (void*)
 * @param url (Str)
 * @param err (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void h_error(void* ud, Str url, Str err, Buf* out) {
    UNUSED(url);
    Host* h = ud;
    buf_puts(&h->errors, err);
    buf_puts(out, S("<p id=p>failed"));
}

/**
 * Log an address for another program (PageHost.outside).
 * @param ud (void*)
 * @param by (Str)
 * @param url (Str)
 * @return (void)
 */
static void h_outside(void* ud, Str by, Str url) {
    buf_printf(&((Host*)ud)->outside, STR_FMT " " STR_FMT, STR_ARG(by), STR_ARG(url));
}

/**
 * Log the last two characters of a download's address (PageHost.download).
 * @param ud (void*)
 * @param url (Str)
 * @param name (Str)
 * @return (void)
 */
static void h_dl(void* ud, Str url, Str name) {
    UNUSED(name);
    Host* h = ud;
    buf_puts(&h->dl, str_sub(url, url.n - 2, url.n));
}

/**
 * Count finished loads and note whether one is under way (PageHost.loading).
 * @param ud (void*)
 * @param on (bool)
 * @param p (f32)
 * @return (void)
 */
static void h_loading(void* ud, bool on, f32 p) {
    UNUSED(p);
    Host* h = ud;
    h->busy = on;
    h->loads += !on;
}

/**
 * Serve about:test and refuse other internal pages (PageHost.internal_page).
 * @param ud (void*)
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool h_internal(void* ud, Str url, Buf* out) {
    UNUSED(ud);
    if (!str_eq(url, S("about:test")))
        return false;
    buf_puts(out, S("<p id=p>internal"));
    return true;
}

static Browser* B;
static Host H;

/**
 * Free and clear what the host callbacks logged.
 * @return (void)
 */
static void host_reset(void) {
    buf_free(&H.titles);
    buf_free(&H.urls);
    buf_free(&H.errors);
    buf_free(&H.dl);
    buf_free(&H.outside);
    memset(&H, 0, sizeof H);
}

/**
 * Create a page with all host callbacks and an empty log.
 * @return (Page*)
 */
static Page* open_page(void) {
    host_reset();
    fake_log.n    = 0;
    return H.self = page_new(B,
                             &(PageHost){.ud            = &H,
                                         .title         = h_title,
                                         .url           = h_url,
                                         .error_page    = h_error,
                                         .download      = h_dl,
                                         .loading       = h_loading,
                                         .outside       = h_outside,
                                         .internal_page = h_internal},
                             800, 600, 1);
}

/**
 * Load a path of the test server, or a full address, and run the page until it is idle.
 * @param p (Page*)
 * @param path (const char*)
 * @return (void)
 */
static void go(Page* p, const char* path) {
    Buf u = {0};
    if (path[0] == '/')
        buf_printf(&u, "http://a.localhost:%d", srv_port);
    buf_puts(&u, str_c(path));
    page_navigate(p, buf_str(&u));
    CHECK(page_run(p, 8000));
    if (H.errors.n) {
        fprintf(stderr, "load error: %.*s\n", STR_ARG(buf_str(&H.errors)));
        H.errors.n = 0;
    }
    buf_free(&u);
}

/**
 * Evaluate a script and return its result as text; valid until the next call.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str ev(Page* p, const char* js) {
    static Buf b;
    b.n = 0;
    page_eval(p, str_c(js), &b);
    return buf_str(&b);
}

#define LOGGED(want)                                                                               \
    do {                                                                                           \
        CHECK_STR(buf_str(&fake_log), S(want));                                                    \
        fake_log.n = 0;                                                                            \
    } while (0)

/**
 * Check script order with parser, async, defer, dynamic and failing resources.
 * @return (void)
 */
static void t_order(void) {
    Page* p = open_page();
    go(p, "/order");
    LOGGED(
        "inline1 blocking written load@#b after-blocking end readystatechange@document slow "
        "load@#d1 fast load@#d2 DOMContentLoaded@document readystatechange@document load@window");
    CHECK_STR(page_ready_state(p), S("complete"));
    CHECK(H.loads == 1);
    go(p, "/css");
    LOGGED("load@#l width=123 readystatechange@document DOMContentLoaded@document "
           "readystatechange@document load@window");
    go(p, "/dyn");
    CHECK(str_starts(buf_str(&fake_log), S("sync after ")));
    CHECK(str_find(buf_str(&fake_log), S("slow load@#x")) >= 0 &&
          str_find(buf_str(&fake_log), S("slow")) < str_find(buf_str(&fake_log), S("fast")));
    fake_log.n = 0;
    go(p, "/err");
    Str l = buf_str(&fake_log);
    CHECK(str_find(l, S("error@#s")) >= 0 && str_find(l, S("error@#i")) >= 0 &&
          str_find(l, S("load@#ok")) >= 0 && str_find(l, S("error@#l")) >= 0 &&
          str_ends(l, S("load@window")));
    page_free(p);
}

/**
 * Check frames of all kinds: load order, origins, script access and removal.
 * @return (void)
 */
static void t_frames(void) {
    Page* p = open_page();
    go(p, "/frames");
    CHECK(page_nframes(p) == 5);
    Str l = buf_str(&fake_log);
    CHECK(str_ends(l, S("load@window")));
    static const char* const fr[] = {"load@#a", "load@#b", "load@#c", "load@#d", "load@#e"};
    for (size_t i = 0; i < ARRAY_LEN(fr); i++)
        CHECK(str_find(l, str_c(fr[i])) >= 0);
    CHECK_STR(ev(p, "frame(0, 'who')"), S("child"));
    CHECK_STR(ev(p, "[same(0), same(1), same(2), same(3), same(4)].join()"),
              S("true,true,false,false,true"));
    CHECK_STR(ev(p, "frame(1, 'get(\"q\", \"text\")')"), S("hi"));
    CHECK_STR(ev(p, "frame(3, '1')"), S("Error: scripting is off"));
    CHECK_STR(ev(p, "typeof who"), S("undefined"));
    ev(p, "remove('a'); remove('c')");
    CHECK(page_nframes(p) == 3);
    CHECK_STR(ev(p, "insert('b', 'x'); insert('body', '<iframe id=z srcdoc=\"<script>log(1)</scr' "
                    "+ 'ipt>\"></iframe>'); 1"),
              S("1"));
    CHECK(page_run(p, 5000));
    CHECK(H.loads == 1 && !H.busy);
    fake_log.n = 0;
    go(p, "/denied");
    LOGGED("readystatechange@document DOMContentLoaded@document load@#a readystatechange@document "
           "load@window");
    CHECK(page_document(page_frame(p, 0)) != NULL);
    CHECK_STR(page_origin(page_frame(p, 0)), S("null"));
    page_free(p);
}

/**
 * Check traversal, restored scroll positions, pushState, fragments and refused addresses.
 * @return (void)
 */
static void t_history(void) {
    Page* p = open_page();
    go(p, "/a");
    CHECK_STR(buf_str(&H.titles), S("[Page A]"));
    CHECK(page_history_length(p) == 1 && !page_can_go(p, -1));
    page_scroll_to(p, 0, 500, false);
    go(p, "/b");
    CHECK(page_history_length(p) == 2);
    CHECK(page_go(p, -1) && page_run(p, 5000));
    LOGGED("A B A");
    f32 x, y;
    page_scroll_pos(p, &x, &y);
    CHECK(y == 500);
    CHECK(page_can_go(p, 1) && !page_can_go(p, -1));
    ev(p, "on('popstate', () => log('pop:' + JSON.stringify(state()))); on('hashchange', () => "
          "log('hash')); push({n: 1}, '/a?1'); push({n: 2}, '/a?2')");
    CHECK(page_history_length(p) == 3 && !page_can_go(p, 1));
    CHECK_STR(ev(p, "JSON.stringify(state())"), S("{\"n\":2}"));
    ev(p, "go(-1)");
    CHECK(page_run(p, 5000));
    LOGGED("pop:{\"n\":1}");
    CHECK_STR(str_sub(page_url(p)->query, 0, 9), S("1"));
    ev(p, "nav('#h')");
    CHECK(page_run(p, 5000));
    LOGGED("pop:null hash");
    page_scroll_pos(p, &x, &y);
    CHECK(y > 2000);
    ev(p, "go(-1)");
    CHECK(page_run(p, 5000));
    LOGGED("pop:{\"n\":1} hash");
    CHECK_STR(ev(p, "try { push(1, 'http://other.test/') } catch (e) { e }"), S("SecurityError"));
    CHECK_STR(ev(p, "try { push(() => 1, '') } catch (e) { 'thrown' }"), S("thrown"));
    ev(p, "nav('about:settings')");
    CHECK(page_run(p, 5000));
    CHECK_STR(page_url(p)->path, S("/a"));
    static const char* const stay[] = {"/a?1#h", "/a?1#h", "javascript:void(0)"};
    for (size_t i = 0; i < ARRAY_LEN(stay); i++) {
        H.busy = true;
        go(p, stay[i]);
        CHECK(!H.busy);
    }
    page_free(p);
}

/**
 * Check that the start of a small document shows while a slow server still sends the rest.
 * @return (void)
 */
static void t_trickle(void) {
    Page* p = open_page();
    Buf u   = {0};
    buf_printf(&u, "http://a.localhost:%d/trickle", srv_port);
    page_navigate(p, buf_str(&u));
    buf_free(&u);
    for (f64 end = now_ms() + 700; now_ms() < end && !str_eq(page_url(p)->path, S("/trickle"));)
        page_run(p, 50);
    CHECK_STR(page_url(p)->path, S("/trickle"));
    CHECK(H.busy && !str_eq(page_ready_state(p), S("complete")));
    CHECK(page_run(p, 8000));
    CHECK_STR(ev(p, "get('p', 'text')"), S("second"));
    page_free(p);
}

/**
 * Check that a page without scripts, whose content is there long before its sheet, is not laid out
 * without it: what the sheet sets would move there from the state before.
 * @return (void)
 */
static void t_late_sheet(void) {
    Page* p = open_page();
    go(p, "/unstyled");
    CHECK_STR(ev(p, "String(width('w'))"), S("50"));
    go(p, "/charset");
    CHECK_STR(ev(p, "String(width('w'))"), S("7"));
    page_free(p);
}

/**
 * Check that a redirect to another program goes there and leaves the page, and that one to an
 * address nobody may send to is an error.
 * @return (void)
 */
static void t_to_app(void) {
    Page* p = open_page();
    go(p, "/to-app");
    CHECK(str_ends(buf_str(&H.outside), S("/to-app someapp://signed-in?code=1")));
    H.outside.n = 0;
    go(p, "/a");
    ev(p, "nav('/to-app')");
    page_run(p, 8000);
    CHECK(!H.outside.n);
    CHECK_STR(ev(p, "get('p', 'text')"), S("failed"));
    go(p, "/a");
    page_key(p, &(KeyInfo){.key = S("x"), .code = S("KeyX")}, true);
    go(p, "/to-app");
    CHECK(str_starts(buf_str(&H.outside), S("http://a.localhost:")));
    CHECK(str_ends(buf_str(&H.outside), S("/to-app someapp://signed-in?code=1")));
    CHECK_STR(page_url(p)->path, S("/a"));
    CHECK(!H.busy && !H.errors.n && page_history_length(p) == 3);
    go(p, "/to-data");
    CHECK(!H.busy);
    CHECK_STR(ev(p, "get('p', 'text')"), S("failed"));
    CHECK_STR(page_url(p)->path, S("/to-data"));
    page_free(p);
}

/**
 * Check encodings, refresh, text, XML, images, downloads, status 204 and error pages.
 * @return (void)
 */
static void t_kinds(void) {
    Page* p = open_page();
    go(p, "/late-meta");
    CHECK_STR(ev(p, "get('p', 'text')"), S("При"));
    go(p, "/cp");
    CHECK_STR(ev(p, "get('p', 'text')"), S("При"));
    fake_log.n = 0;
    go(p, "/sheet-charsets");
    LOGGED("11 12");
    go(p, "/refresh");
    LOGGED("R B");
    go(p, "/text");
    Buf b = {0};
    node_text_content(&doc_body(page_document(p))->n, &b);
    CHECK_STR(buf_str(&b), S("a <b> &amp; c"));
    buf_free(&b);
    go(p, "/x.xml");
    LOGGED("xml");
    CHECK_STR(ev(p, "get('p', 'text')"), S("x"));
    go(p, "/pic");
    CHECK(el_is_svg(&doc_element(page_document(p))->n, T_svg));
    go(p, "/dl");
    CHECK_STR(buf_str(&H.dl), S("dl"));
    CHECK_STR(page_url(p)->path, S("/pic"));
    go(p, "/204");
    CHECK_STR(page_url(p)->path, S("/pic"));
    go(p, "/500-words");
    CHECK_STR(ev(p, "get('p', 'text')"), S("sorry"));
    go(p, "/500");
    CHECK_STR(ev(p, "get('p', 'text')"), S("failed"));
    go(p, "about:test");
    CHECK_STR(ev(p, "get('p', 'text')"), S("internal"));
    page_navigate(p, S("http://a.localhost:1/"));
    CHECK(page_run(p, 8000));
    CHECK(H.errors.n > 0);
    CHECK_STR(ev(p, "get('p', 'text')"), S("failed"));
    CHECK_STR(page_origin(p), S("null"));
    page_load_html(p, S("<p id=p>direct"), S("http://base.test/x/"));
    CHECK_STR(ev(p, "url()"), S("http://base.test/x/"));
    CHECK(page_run(p, 5000));
    CHECK_STR(ev(p, "get('p', 'text')"), S("direct"));
    fake_log.n = 0;
    page_load_html(p,
                   S("<body><script>log(1); write('<p id=p>w</p>'); log(get('p', 'text')); "
                     "setTimeout(() => { write('<p id=n>new'); write('</p><script>log(2)</scr' + "
                     "'ipt>'); doc_close() }, 1)</script>"),
                   S(""));
    CHECK(page_run(p, 5000));
    LOGGED("1 w 2");
    CHECK_STR(ev(p, "get('p', 'text') + get('n', 'text')"), S("nullnew"));
    page_free(p);
}

/**
 * Check that a window of another size loads another picture only, says nothing about the others,
 * and keeps what is shown when that one is missing.
 * @param p (Page*) with /imgs
 * @return (void)
 */
static void resize_images(Page* p) {
    Element* w = doc_by_id(page_document(p), atom(S("w")));
    fake_log.n = 0;
    page_resize(p, 790, 600, 1);
    CHECK(page_run(p, 5000));
    LOGGED("");
    page_resize(p, 300, 600, 1);
    CHECK(page_run(p, 5000));
    LOGGED("load@#w");
    CHECK(str_ends(page_image_src(p, w), S("/pic?a")));
    ev(p, "set('w', 'srcset', '/pic?a 400w, /missing 1600w')");
    CHECK(page_run(p, 5000));
    fake_log.n = 0;
    page_resize(p, 800, 600, 1);
    CHECK(page_run(p, 5000));
    LOGGED("");
    CHECK(str_ends(page_image_src(p, w), S("/pic?a")));
    ev(p, "set('w', 'srcset', '/pic?a 400w, /pic?b 1600w')");
    CHECK(page_run(p, 5000));
}

/**
 * Check image size, srcset choice, and that a failed change keeps the old size.
 * @return (void)
 */
static void t_images(void) {
    Page* p = open_page();
    go(p, "/imgs");
    int w, h;
    bool c, b;
    Surface* s = page_image_surface(p, doc_by_id(page_document(p), atom(S("v"))), &w, &h, &c, &b);
    CHECK(s && w == 40 && h == 30 && c && !b);
    CHECK(str_ends(page_image_src(p, doc_by_id(page_document(p), atom(S("s")))), S("/pic?1")));
    CHECK(str_ends(page_image_src(p, doc_by_id(page_document(p), atom(S("w")))), S("/pic?b")));
    CHECK_STR(ev(p, "width('v')"), S("40"));
    resize_images(p);
    fake_log.n = 0;
    CHECK_STR(ev(p, "set('v', 'src', '/missing'); width('v')"), S("40"));
    CHECK(page_run(p, 5000));
    LOGGED("error@#v");
    fake_log.n = 0;
    Element* v = doc_by_id(page_document(p), atom(S("w")));
    node_append(v->n.parent->parent, &v->n);
    CHECK(page_run(p, 5000));
    LOGGED("");
    CHECK(page_image_surface(p, v, &w, &h, &c, &b) && c && !b);
    Element* out = doc_by_id(page_document(p), atom(S("s")));
    node_append(v->n.parent, &out->n);
    CHECK(page_run(p, 5000));
    LOGGED("error@#s");
    CHECK(str_ends(page_image_src(p, out), S("/none")));
    page_free(p);
}

/**
 * NetCallbacks.done: count what came to a good end.
 * @param ud (void*) int
 * @param err (const char*)
 * @return (void)
 */
static void count_good(void* ud, const char* err) { *(int*)ud += !err; }

/**
 * Check that the name of a request that is over cancels none that was made later, whichever memory
 * that one got.
 * @return (void)
 */
static void t_old_names(void) {
    Page* p  = open_page();
    int good = 0;
    Buf u    = {0};
    go(p, "/a");
    buf_printf(&u, "http://a.localhost:%d/pic", srv_port);
    const NetFetch f      = {.method = S("GET"), .url = buf_str(&u), .priority = -1};
    const NetCallbacks cb = {.ud = &good, .done = count_good};
    NetRequest* old[20];
    for (int i = 0; i < 20; i++)
        old[i] = page_fetch(p, &f, &cb);
    for (int i = 0; i < 20; i++)
        page_fetch_cancel(p, old[i]);
    for (f64 end = now_ms() + 100; now_ms() < end;)
        page_step(p, 20);
    for (int i = 0; i < 20; i++)
        CHECK(page_fetch(p, &f, &cb));
    for (int i = 0; i < 20; i++) {
        page_fetch_unread(p, old[i], 1 << 30);
        page_fetch_leave(p, old[i]);
        page_fetch_cancel(p, old[i]);
    }
    for (f64 end = now_ms() + 8000; good < 20 && now_ms() < end;)
        page_step(p, 20);
    CHECK(good == 20);
    buf_free(&u);
    page_free(p);
}

/**
 * Tell whether fake_log contains s.
 * @param s (const char*)
 * @return (bool)
 */
static bool logged(const char* s) { return str_find(buf_str(&fake_log), str_c(s)) >= 0; }

/**
 * Return the pixels of a picture as decoded.
 * @param p (Page*)
 * @param id (const char*)
 * @return (const Surface*)
 */
static const Surface* decoded(Page* p, const char* id) {
    int w, h;
    bool c, b;
    return page_image_surface(p, doc_by_id(page_document(p), atom(str_c(id))), &w, &h, &c, &b);
}

/**
 * Pictures of known size are scaled where they are decoded, to just what the painter asks for;
 * those far below are left alone.
 * @return (void)
 */
static void t_scaling(void) {
    static const char* const near[] = {"a", "b", "c", "d"};
    const void* early[ARRAY_LEN(near)];
    Surface *s = surface_new(900, 600), *t = surface_new(800, 600);
    Buf png = {0}, base = {0};
    for (int i = 0; i < 900 * 600; i++)
        s->px[i] = 0xFF000000 | (u32)i * 7;
    CHECK(png_encode(s, &png));
    srv_binary = buf_str(&png);
    buf_printf(&base, "http://a.localhost:%d/", srv_port);
    Page* p = open_page();
    page_load_html(
        p,
        S("<!DOCTYPE html><style>img { display: block; width: 211.4px; height: 90.3px; "
          "margin: 7.3px; border: 1px solid; padding: 3px }</style><img id=a src='/big.png?a'>"
          "<img id=b src='/big.png?b' style='object-fit: cover'>"
          "<img id=c src='/big.png?c' style='object-fit: contain'>"
          "<img id=d src='/big.png?d' style='object-fit: none; position: relative; left: .4px'>"
          "<img id=far src='/big.png?e' style='margin-top: 5000px'>"),
        buf_str(&base));
    CHECK(page_run(p, 5000));
    for (size_t i = 0; i < ARRAY_LEN(near); i++) {
        const Surface* d = decoded(p, near[i]);
        CHECK(d && (d->scaled || i == 3));
        early[i] = d ? d->scaled : NULL;
    }
    CHECK(decoded(p, "far") && !decoded(p, "far")->scaled);
    for (int i = 0; i < 3; i++)
        page_paint(p, t);
    for (size_t i = 0; i < ARRAY_LEN(near); i++)
        CHECK(decoded(p, near[i]) && decoded(p, near[i])->scaled == early[i]);
    page_free(p);
    surface_free(s);
    surface_free(t);
    srv_binary = S("");
    buf_free(&png);
    buf_free(&base);
}

/**
 * So are those whose size on the page follows from the picture, once its head has come.
 * @param tag (const char*) an <img id=i> with the address /big.png
 * @return (bool)
 */
static bool scaled_unseen(const char* tag) {
    Surface *s = surface_new(900, 600), *t = surface_new(800, 600);
    Buf png = {0}, base = {0};
    for (int i = 0; i < 900 * 600; i++)
        s->px[i] = 0xFF000000 | (u32)i * 7;
    png_encode(s, &png);
    srv_binary = buf_str(&png);
    buf_printf(&base, "http://a.localhost:%d/", srv_port);
    Page* p = open_page();
    page_load_html(p, str_c(tag), buf_str(&base));
    bool ok           = page_run(p, 5000);
    const Surface* d  = decoded(p, "i");
    const void* early = d ? d->scaled : NULL;
    for (int i = 0; i < 3; i++)
        page_paint(p, t);
    d = decoded(p, "i");
    ok &= early && d && d->scaled == early;
    page_free(p);
    surface_free(s);
    surface_free(t);
    srv_binary = S("");
    buf_free(&png);
    buf_free(&base);
    return ok;
}

/**
 * Pictures without a size in the markup, as most are.
 * @return (void)
 */
static void t_scaling_unseen(void) {
    CHECK(scaled_unseen("<!DOCTYPE html><img id=i style='max-width: 100%' src='/big.png?1'>"));
    CHECK(scaled_unseen("<!DOCTYPE html><img id=i style='max-width: 100%; height: auto' "
                        "alt='a word' src='/big.png?2'>"));
    CHECK(scaled_unseen("<!DOCTYPE html><p style='width: 333px'><a href=x><img id=i style='width: "
                        "50%; border: 2px solid' alt='x' src='/big.png?3'></a>"));
    CHECK(scaled_unseen("<!DOCTYPE html><img id=i srcset='/big.png?4 2x'>"));
}

/**
 * Large pictures are decoded on other threads: the load event waits for them, and a page can go at
 * any moment.
 * @return (void)
 */
static void t_decoding(void) {
    enum { SIDE = 700 };

    Surface* s = surface_new(SIDE, SIDE);
    u32 x      = 1;
    for (int i = 0; i < SIDE * SIDE; i++) {
        x        = x * 1103515245 + 12345;
        s->px[i] = 0xFF000000 | (x >> 8);
    }
    const u32 last = s->px[SIDE * SIDE - 1];
    Buf png        = {0};
    CHECK(png_encode(s, &png));
    surface_free(s);
    srv_binary = buf_str(&png);
    Page* p    = open_page();
    go(p, "/big");
    CHECK(logged("load@#a") && logged("load@#b") && logged("load@#c"));
    CHECK(str_ends(buf_str(&fake_log), S("load@window")));
    int w, h;
    bool c, b;
    const Surface* got =
        page_image_surface(p, doc_by_id(page_document(p), atom(S("a"))), &w, &h, &c, &b);
    CHECK(got && w == SIDE && h == SIDE && c && !b && got->px[SIDE * SIDE - 1] == last);
    fake_log.n = 0;
    ev(p, "set('c', 'src', '/big.png?4'); set('c', 'src', '/big.png?5'); remove('b')");
    CHECK(page_run(p, 5000));
    LOGGED("load@#c");
    Buf u = {0};
    buf_printf(&u, "http://a.localhost:%d/big", srv_port);
    for (int i = 0; i < 30; i++) {
        page_navigate(p, buf_str(&u));
        const f64 end = now_ms() + 2 * i;
        while (now_ms() < end)
            page_step(p, 1);
        if (i % 3 == 0) {
            page_free(p);
            p = open_page();
        }
    }
    srv_binary.n /= 2;
    go(p, "/big");
    CHECK(logged("load@window"));
    page_free(p);
    os_sleep(100);
    srv_binary = S("");
    buf_free(&png);
    buf_free(&u);
}

/**
 * Icons out of another file: fetched once, there before the load event, never from another origin.
 * @param p (Page*)
 * @param x (int)
 * @param y (int)
 * @return (u32)
 */
static u32 pixel(Page* p, int x, int y) {
    Surface* s = surface_new(800, 600);
    page_paint(p, s);
    const u32 c = s->px[y * s->stride + x];
    surface_free(s);
    return c;
}

/**
 * Check SVG use elements that refer to other files, and that these are fetched once.
 * @return (void)
 */
static void t_uses(void) {
    Page* p        = open_page();
    const int hits = srv_hits;
    go(p, "/uses");
    CHECK(srv_hits - hits == 2);
    CHECK(pixel(p, 10, 10) == 0xFF010203);
    CHECK(pixel(p, 10, 30) == 0xFF0000FF);
    CHECK(pixel(p, 10, 50) == 0xFFFFFFFF);
    CHECK(pixel(p, 10, 70) == 0xFFFFFFFF);
    ev(p, "set('w', 'href', 'icons.svg#a')");
    CHECK(page_run(p, 2000));
    CHECK(pixel(p, 10, 70) == 0xFF00FF00 && srv_hits - hits == 2);
    page_free(p);
}

/**
 * Append a data: URL of the font Ahem.
 * @param h (Buf*)
 * @return (void)
 */
static void put_ahem(Buf* h) {
    static const char d[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    Buf f                 = {0};
    CHECK(file_read("third_party/wpt/fonts/Ahem.ttf", &f));
    buf_puts(h, S("data:font/ttf;base64,"));
    for (size_t i = 0; i < f.n; i += 3) {
        u32 v = (u32)(u8)f.p[i] << 16 | (i + 1 < f.n ? (u32)(u8)f.p[i + 1] << 8 : 0) |
                (i + 2 < f.n ? (u8)f.p[i + 2] : 0);
        buf_putc(h, d[v >> 18]);
        buf_putc(h, d[v >> 12 & 63]);
        buf_putc(h, i + 1 < f.n ? d[v >> 6 & 63] : '=');
        buf_putc(h, i + 2 < f.n ? d[v & 63] : '=');
    }
    buf_free(&f);
}

/**
 * SVG pictures of the content and list-style-image properties take their natural size.
 * @return (void)
 */
static void t_vectors(void) {
    Page* p = open_page();
    page_load_html(
        p,
        S("<style>i { content: url(\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' "
          "width='40' height='30'/>\") } b { display: inline-block } b::before { content: "
          "url(\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='50' "
          "height='30'/>\") } li { position: absolute; list-style: inside url(\"data:image/"
          "svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='60' height='30'/>\") } "
          "</style><body><i id=i></i><b id=b></b><li id=l>"),
        S("http://a.localhost/"));
    CHECK(page_run(p, 5000));
    CHECK_STR(ev(p, "width('i')"), S("40"));
    CHECK_STR(ev(p, "width('b')"), S("50"));
    CHECK(atoi(ev(p, "width('l')").p) >= 60);
    page_free(p);
}

/**
 * The first source fails, the second is used; the load event waits for it, and text is measured
 * again.
 * @return (void)
 */
static void t_fonts(void) {
    Buf h = {0}, base = {0};
    buf_puts(&h, S("<style>@font-face { font-family: T; src: url(/missing) format('woff2'), url("));
    put_ahem(&h);
    buf_puts(&h, S(") } span { font: 20px T; display: inline-block }</style><body><span "
                   "id=s>iiii</span><script>on('load', () => log(width('s')))</script>"));
    buf_printf(&base, "http://a.localhost:%d/", srv_port);
    Page* p = open_page();
    page_load_html(p, buf_str(&h), buf_str(&base));
    CHECK(page_run(p, 5000));
    CHECK(str_ends(buf_str(&fake_log), S(" 80")));
    page_free(p);
    buf_free(&h);
    buf_free(&base);
}

/**
 * A face that comes after the first layout is loaded for a unit alone, without any text.
 * @return (void)
 */
static void t_late_face(void) {
    Buf h = {0};
    buf_puts(&h, S("<style>i { font: 20px T; display: block; width: 5ex }</style><body>"
                   "<i id=u></i><style id=f media=print>@font-face { font-family: T; src: url("));
    put_ahem(&h);
    buf_puts(&h, S(") }</style>"));
    Page* p = open_page();
    page_load_html(p, buf_str(&h), S(""));
    CHECK(page_run(p, 5000));
    ev(p, "width('u'); set('f', 'media', 'all'); width('u')");
    CHECK(page_run(p, 5000));
    ev(p, "log(width('u'))");
    CHECK(str_ends(buf_str(&fake_log), S("80")));
    page_free(p);
    buf_free(&h);
}

/**
 * Check timers, frames and jobs, painting on demand, zoom, resize and endless scripts.
 * @return (void)
 */
static void t_loop(void) {
    Page* p = open_page();
    page_load_html(p,
                   S("<body><div id=d></div><script>setTimeout(() => log('t2'), 20); setTimeout(() "
                     "=> log('t1'), 0); raf(() => { log('f1'); raf(() => log('f2')) }); "
                     "Promise.resolve().then(() => log('job')); log('sync')</script>"),
                   S(""));
    CHECK(page_run(p, 5000));
    CHECK(str_starts(buf_str(&fake_log), S("sync job ")) &&
          str_find(buf_str(&fake_log), S("t2")) > 0 && str_find(buf_str(&fake_log), S("f2")) > 0);
    CHECK(page_needs_paint(p));
    Surface* s = surface_new(800, 600);
    page_paint(p, s);
    CHECK(!page_needs_paint(p));
    ev(p, "set('d', 'style', 'width:77px')");
    CHECK_STR(ev(p, "width('d')"), S("77"));
    CHECK(page_needs_paint(p));
    surface_free(s);
    page_set_zoom(p, 2);
    CHECK_STR(ev(p, "set('d', 'style', ''); width('d')"), S("384"));
    page_resize(p, 416, 300, 1);
    CHECK_STR(ev(p, "width('d')"), S("192"));
    f64 t0 = now_ms();
    page_load_html(p, S("<script>log('loop'); for (;;) {}</script><p id=p>after"), S(""));
    page_run(p, 600);
    CHECK(now_ms() - t0 < 16000);
    page_run(p, 1000);
    CHECK_STR(ev(p, "get('p', 'text')"), S("after"));
    page_free(p);
}

/**
 * Check freeing, stopping and reloading pages inside callbacks and during loads.
 * @return (void)
 */
static void t_teardown(void) {
    Page* p         = open_page();
    H.free_on_title = true;
    Buf u           = {0};
    buf_printf(&u, "http://a.localhost:%d/a", srv_port);
    page_navigate(p, buf_str(&u));
    size_t before = 0;
    UNUSED(before);
    f64 end = now_ms() + 5000;
    while (!H.titles.n && now_ms() < end) {
        page_step(p, 5);
        if (H.titles.n)
            break;
        os_sleep(1);
    }
    CHECK(H.titles.n > 0);
    p = open_page();
    go(p, "/frames");
    page_navigate(p, buf_str(&u));
    page_step(p, 1);
    page_free(p);
    p = open_page();
    go(p, "/frames");
    ev(p, "nested('remove(\"a\")'); set('b', 'srcdoc', 'new'); remove('b')");
    page_run(p, 1000);
    page_navigate(p, buf_str(&u));
    page_stop(p);
    CHECK(page_run(p, 1000));
    page_reload(p, true);
    CHECK(page_run(p, 5000));
    CHECK(page_nframes(p) == 5);
    page_free(p);
    buf_free(&u);
}

/**
 * Random changes to the tree while everything is loading, with the page thrown away at any moment.
 * @return (void)
 */
static void t_stress(void) {
    static const char* const bits[] = {
        "<iframe id=k%d src=/child></iframe>",
        "<iframe id=k%d srcdoc=\"<img src=/pic?%d><iframe src=/child></iframe>\"></iframe>",
        "<img id=k%d src=/pic?%d>",
        "<style id=k%d>@import '/sub.css?%d'; p { color: red }</style>",
        "<link id=k%d rel=stylesheet href=/slow.css?%d>",
        "<script id=k%d src=/fast.js?%d><\\/script>",
        "<picture id=k%d><source srcset='/pic?%d 2x'><img src=/missing></picture>",
        "<div id=k%d><img src=/missing?%d><style>p{}</style></div>",
        "<iframe id=k%d src='javascript:remove(1)'></iframe>",
        "<svg id=k%d><style>rect{}</style><image href=/pic?%d /></svg>",
        "<div id=k%d style='background:url(/pic?b%d)'>x</div>",
        "<base id=k%d href='/x%d/'>",
        "<title id=k%d>%d</title>",
        "<object id=k%d data=/pic?%d><p>x</p></object>",
        "<object id=k%d data=/child?%d></object>",
        "<iframe id=k%d loading=lazy src=/child?%d></iframe>",
        "<link id=k%d rel=preload as=image href=/pic?%d>",
        "<link id=k%d rel=preload as=script href=/fast.js?%d>"};
    srand(7);
    f64 end    = now_ms() + 6000;
    int rounds = 0;
    for (; now_ms() < end && rounds < 60; rounds++) {
        Page* p = open_page();
        page_load_html(p, S("<body id=body><p>x</p>"), S(""));
        Buf base = {0}, js = {0};
        buf_printf(&base, "http://a.localhost:%d/b", srv_port);
        page_navigate(p, buf_str(&base));
        page_run(p, 2000);
        ev(p, "insert('body', '<div id=root></div>'); var n = 0; on('load', () => { if (++n % 5 == "
              "0) remove('k' + n) }); on('error', () => { if (++n % 7 == 0) insert('body', '<img "
              "src=/missing>') })");
        for (int i = 0; i < 40; i++) {
            js.n  = 0;
            int k = rand() % 12;
            switch (rand() % 8) {
            case 0:
            case 1:
            case 2:
            case 3:
                buf_puts(&js, S("insert('root', `"));
                buf_printf(&js, bits[(size_t)rand() % ARRAY_LEN(bits)], k, i);
                buf_puts(&js, S("`)"));
                break;
            case 4:
                buf_printf(&js, "remove('k%d')", k);
                break;
            case 5:
                buf_printf(&js, "set('k%d', '%s', '/pic?%d')", k, rand() % 2 ? "src" : "href", i);
                break;
            case 6:
                buf_printf(&js, "push(%d, '?%d'); go(-%d)", i, i, rand() % 3);
                break;
            default:
                buf_printf(&js, "width('k%d'); setTimeout(() => remove('k%d'), %d)", k,
                           (k + 1) % 12, rand() % 10);
                break;
            }
            page_eval(p, buf_str(&js), &base);
            if (rand() % 2)
                page_step(p, rand() % 6);
            if (rand() % 40 == 0)
                page_stop(p);
            if (rand() % 40 == 0)
                page_reload(p, false);
        }
        if (rand() % 2)
            page_run(p, 1500);
        page_free(p);
        buf_free(&base);
        buf_free(&js);
    }
    CHECK(rounds > 5);
}

/**
 * Check content security policy: nonces, hashes, reports, inheritance and source matching.
 * @return (void)
 */
static void t_csp(void) {
    Page* p = open_page();
    go(p, "/csp");
    CHECK(!logged("no nonce") && logged("nonce") && !logged("fast") && logged("slow"));
    CHECK(logged("load@#i") && logged("error@#j") && logged("load@#f") && logged("error@#o") &&
          logged("securitypolicyviolation@"));
    CHECK_STR(ev(p, "frame(0, 'typeof who')"), S("undefined"));
    CHECK(strcmp(ev(p, "width('p')").p, "10") != 0);
    fake_log.n = 0;
    go(p, "/csp-hops");
    CHECK(logged("error@#i") && !logged("load@#i") && logged("load@#j"));
    CHECK(logged("securitypolicyviolation@"));
    CHECK_STR(ev(p, "frame(0, 'typeof who')"), S("undefined"));
    fake_log.n = 0;
    go(p, "/csp-meta");
    LOGGED("before fast");
    go(p, "/csp-hash");
    LOGGED("hashed");
    go(p, "/csp-report");
    CHECK(logged("ran") && logged("securitypolicyviolation@"));
    fake_log.n = 0;
    go(p, "/csp-strict");
    CHECK(logged("strict") && logged("fast") && !logged("slow"));
    fake_log.n = 0;
    go(p, "/csp-inherit");
    go(p, "/csp-sandbox");
    LOGGED("");
    CHECK_STR(page_origin(p), S("null"));
    go(p, "/csp-base");
    CHECK(str_find(page_image_src(p, doc_by_id(page_document(p), atom(S("i")))), S("a.localhost")) >
          0);
    go(p, "/anc");
    LOGGED("framed");
    page_free(p);

    static const struct {
        const char *src, *url;
        bool ok;
    } m[] = {{"*", "https://x.test/", true},
             {"*", "data:,x", false},
             {"https:", "https://x.test/a", true},
             {"https:", "http://x.test/a", false},
             {"http:", "https://x.test/a", true},
             {"x.test", "http://x.test/a", true},
             {"x.test", "https://x.test/a", true},
             {"x.test", "http://y.x.test/a", false},
             {"*.x.test", "http://y.x.test/a", true},
             {"*.x.test", "http://x.test/a", false},
             {"*.x.test", "http://evilx.test/", false},
             {"x.test:8080", "http://x.test:8080/", true},
             {"x.test:8080", "http://x.test/", false},
             {"x.test:*", "http://x.test:99/", true},
             {"x.test", "http://x.test:99/", false},
             {"https://x.test/js/", "https://x.test/js/a", true},
             {"https://x.test/js", "https://x.test/js/a", false},
             {"https://x.test/%6As/", "https://x.test/js/a", true},
             {"'self'", "http://self.test/x", true},
             {"'self'", "https://self.test/x", true},
             {"'self'", "http://self.test:81/x", false},
             {"'none'", "http://self.test/", false},
             {"data:", "data:,x", true},
             {"", "http://self.test/", false}};

    p = open_page();
    for (size_t i = 0; i < ARRAY_LEN(m); i++) {
        Buf h = {0};
        buf_printf(&h,
                   "<head><meta http-equiv=Content-Security-Policy content=\"img-src %s\"></head>",
                   m[i].src);
        page_load_html(p, buf_str(&h), S("http://self.test/"));
        page_run(p, 2000);
        if (page_csp_url(p, S("image"), str_c(m[i].url)) != m[i].ok) {
            CHECK(false);
            fprintf(stderr, "  %s against %s\n", m[i].src, m[i].url);
        }
        buf_free(&h);
    }
    page_free(p);
}

/**
 * Go back or forward and run the page until it is idle.
 * @param p (Page*)
 * @param delta (int)
 * @return (void)
 */
static void move(Page* p, int delta) { CHECK(page_go(p, delta) && page_run(p, 5000)); }

/**
 * Check that Back and Forward show live documents again as they were left, with their frames,
 * unless the server forbids it, the way there is cut off, or too many rest.
 * @return (void)
 */
static void t_rest(void) {
    f32 x, y;
    fake_can_rest = true;
    Page* p       = open_page();
    go(p, "/rest");
    ev(p, "kept = 42; push({n: 1}, '/rest?1')");
    page_scroll_to(p, 0, 700, false);
    CHECK(page_run(p, 5000));
    fake_log.n = 0;
    go(p, "/rest-b");
    LOGGED("pagehide visibilitychange B");
    int hits = srv_hits, loads = H.loads;
    CHECK(page_nframes(p) == 0 && page_can_go(p, -1));
    H.titles.n = H.urls.n = 0;
    move(p, -1);
    LOGGED("visibilitychange pageshow");
    CHECK(srv_hits == hits && H.loads == loads + 1 && page_nframes(p) == 1);
    CHECK_STR(buf_str(&H.titles), S("[Rest]"));
    CHECK_STR(buf_str(&H.urls), S("/rest?1 "));
    CHECK_STR(ev(p, "kept + JSON.stringify(state())"), S("42{\"n\":1}"));
    CHECK_STR(ev(p, "frame(0, 'who')"), S("child"));
    page_scroll_pos(p, &x, &y);
    CHECK(y == 700);
    move(p, 1);
    LOGGED("pagehide visibilitychange");
    page_resize(p, 500, 400, 1);
    move(p, -2);
    LOGGED("visibilitychange pageshow popstate");
    CHECK_STR(page_url(p)->query, S(""));
    CHECK_STR(ev(p, "String(width('body') < 500)"), S("true"));
    CHECK(srv_hits == hits);

    go(p, "/no-store");
    fake_log.n = 0;
    go(p, "/rest-b");
    move(p, -1);
    LOGGED("B no-store");
    move(p, -1);
    LOGGED("visibilitychange pageshow");
    for (int i = 0; i < 6; i++)
        go(p, i % 2 ? "/rest-b" : "/rest-child");
    for (int i = 0; i < 50 && page_next_wake(p) <= now_ms(); i++)
        page_step(p, 1);
    fake_log.n = 0;
    move(p, -6);
    CHECK(logged("rest") && !logged("visibilitychange"));
    CHECK_STR(ev(p, "String(kept)"), S("0"));

    go(p, "/rest-b");
    browser_drop_resting(B);
    fake_log.n = 0;
    move(p, -1);
    CHECK(logged("rest") && !logged("visibilitychange"));
    go(p, "/rest-b");
    fake_missed = true;
    fake_log.n  = 0;
    move(p, -1);
    CHECK(logged("rest") && !logged("visibilitychange"));
    fake_can_rest = fake_missed = false;
    page_free(p);
}

/**
 * Check that the steps of frames count while their document rests, that a document which starts to
 * go elsewhere when it is left does not take the restored one with it, and that a search ends.
 * @return (void)
 */
static void t_rest_edges(void) {
    fake_can_rest = true;
    Page* p       = open_page();
    go(p, "/rest");
    ev(p, "frame(0, \"nav('/rest-child?2')\")");
    CHECK(page_run(p, 5000));
    ev(p, "frame(0, 'who = 2')");
    int length = page_history_length(p);
    go(p, "/rest-b");
    CHECK(page_history_length(p) == length + 1);
    move(p, -1);
    CHECK_STR(ev(p, "frame(0, 'who') + 0"), S("20"));
    CHECK_STR(page_url(page_frame(p, 0))->query, S("2"));
    move(p, 1);
    CHECK_STR(page_url(p)->path, S("/rest-b"));
    page_free(p);

    p = open_page();
    go(p, "/rest");
    ev(p, "kept = 1");
    go(p, "/rest-moves");
    int at;
    CHECK(page_find(p, S("needle"), true, false, &at) == 1);
    fake_log.n = 0;
    move(p, -1);
    LOGGED("pagehide visibilitychange pageshow");
    CHECK_STR(page_url(p)->path, S("/rest"));
    CHECK_STR(ev(p, "String(kept)"), S("1"));
    move(p, 1);
    CHECK_STR(page_url(p)->path, S("/rest-moves"));
    CHECK_STR(ev(p, "String(kept)"), S("7"));
    fake_can_rest = false;
    page_free(p);
}

/**
 * Check that the preload scanner fetches each resource once, and nothing from text, and that the
 * Link header of a document is obeyed.
 * @return (void)
 */
static void t_preload(void) {
    Page* p  = open_page();
    int hits = srv_hits;
    go(p, "/pre");
    CHECK(srv_hits - hits == 7);
    CHECK(logged("load@#l") && logged("load@#m") && logged("error@#e") && logged("load@#b") &&
          logged("load@#s") && logged("load@#i") && logged("slow"));
    hits = srv_hits;
    go(p, "/pre-header");
    CHECK(srv_hits - hits == 3);
    page_free(p);
}

/**
 * Check lazy frames and images, and object elements with their fallback.
 * @return (void)
 */
static void t_embedded(void) {
    Page* p = open_page();
    go(p, "/lazy");
    CHECK(logged("child-script") && !logged("load@#far"));
    fake_log.n = 0;
    page_scroll_to(p, 0, 5600, false);
    CHECK(page_run(p, 5000));
    CHECK(logged("B") && logged("load@#far"));
    fake_log.n = 0;
    go(p, "/objects");
    CHECK(logged("load@#a") && logged("error@#b") && logged("load@#c") && logged("load@#d") &&
          page_nframes(p) == 1);
    CHECK_STR(ev(p, "[width('a'), width('pa'), width('pb'), width('c'), width('d')].join()"),
              S("40,-1,30,100,20"));
    ev(p, "set('a', 'data', '/missing')");
    CHECK(page_run(p, 5000));
    CHECK_STR(ev(p, "String(width('pa') > 0)"), S("true"));
    ev(p, "remove('c'); remove('a')");
    CHECK(page_nframes(p) == 0);
    page_free(p);
}

static u64 owners[8];
static int nowners;

/**
 * Stand in for the confined decoder and note whose picture it is.
 * @param data (Str)
 * @param owner (u64)
 * @param straight (bool)
 * @return (Image*)
 */
static Image* note_owner(Str data, u64 owner, bool straight) {
    if (nowners < (int)ARRAY_LEN(owners))
        owners[nowners++] = owner;
    return image_decode(data);
}

/**
 * Check that all pictures of a page, in SVG inside SVG too, belong to its site: a process is
 * started for each owner.
 * @return (void)
 */
static void t_owners(void) {
    static const char* const pages[] = {
        "data:text/html,<img "
        "src='data:image/gif;base64,R0lGODlhAQABAIAAAAEAAAAAACwAAAAAAQABAAACAkQBADs='><svg><image "
        "width=9 height=9 "
        "href='data:image/gif;base64,R0lGODlhAQABAIAAAAIAAAAAACwAAAAAAQABAAACAkQBADs='/><image "
        "width=9 height=9 "
        "href='data:image/gif;base64,R0lGODlhAQABAIAAAAMAAAAAACwAAAAAAQABAAACAkQBADs='/></svg>",
        "data:text/html,<svg><image width=9 height=9 "
        "href='data:image/"
        "svg+xml;base64,"
        "PHN2ZyB4bWxucz0naHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmcnIHdpZHRoPSc5JyBoZWlnaHQ9JzknPjxpbWFnZS"
        "B3aWR0aD0nOScgaGVpZ2h0PSc5JyBocmVmPSdkYXRhOmltYWdlL2dpZjtiYXNlNjQsUjBsR09EbGhBUUFCQUlBQUFB"
        "UUFBQUFBQUN3QUFBQUFBUUFCQUFBQ0FrUUJBRHM9Jy8+PC9zdmc+'/></svg>"};
    static const int want[] = {3, 1};
    Surface* s              = surface_new(800, 600);
    image_decode_elsewhere  = note_owner;
    for (size_t i = 0; i < ARRAY_LEN(pages); i++) {
        Page* p = open_page();
        nowners = 0;
        go(p, pages[i]);
        page_paint(p, s);
        CHECK(nowners >= want[i] && owners[0]);
        for (int k = 1; k < nowners; k++)
            CHECK(owners[k] == owners[0]);
        page_free(p);
    }
    image_decode_elsewhere = NULL;
    surface_free(s);
}

/**
 * Test page loading against a local server with the fake web layer.
 * @return (int)
 */
int main(void) {
    srv_start(routes);
    snprintf(g_away, sizeof g_away, "Location: http://b.localhost:%d/back\r\n", srv_port);
    snprintf(g_back, sizeof g_back, "Location: http://a.localhost:%d/pic\r\n", srv_port);
    snprintf(g_away_f, sizeof g_away_f, "Location: http://b.localhost:%d/back-f\r\n", srv_port);
    snprintf(g_back_f, sizeof g_back_f, "Location: http://a.localhost:%d/child\r\n", srv_port);
    B = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    t_order();
    t_frames();
    t_history();
    t_trickle();
    t_late_sheet();
    t_to_app();
    t_kinds();
    t_images();
    t_old_names();
    t_decoding();
    t_scaling();
    t_scaling_unseen();
    t_uses();
    t_vectors();
    t_fonts();
    t_late_face();
    t_loop();
    t_csp();
    t_preload();
    t_rest();
    t_rest_edges();
    t_embedded();
    t_owners();
    t_teardown();
    t_stress();
    host_reset();
    browser_free(B);
    CHECK(fake_live == 0);
    TEST_DONE();
}
