#include "engine.h"
#include "net.h"
#include "../test.h"
#include "server.h"

static char away[64];

static const Route routes[] = {
    {"/page", "text/html",
     "<meta name=referrer content=unsafe-url><body style='margin:0'><a id=l href='#x' ping='/ping' "
     "style='position:absolute;left:0;top:0;width:100px;height:40px'>p</a>",
     0, 0, NULL, 0},
    {"/ahead", "text/html",
     "<body><script>const other = location.origin.replace('a.', 'b.');"
     "for (const [rel, href] of [['prefetch', '/own'], ['prefetch', other + '/next'], "
     "['preconnect', other], ['dns-prefetch', other], ['preload', other + '/count']]) {"
     "const l = document.createElement('link'); l.rel = rel; l.as = rel == 'preload' ? 'fetch' : "
     "''; "
     "l.crossOrigin = ''; l.href = href; document.head.append(l) }</script>",
     0, 0, NULL, 0},
    {"/early", "text/html",
     "<body><script>const l = document.createElement('link'); l.rel = 'preconnect';"
     "l.href = location.origin.replace(/[a-z]+\\./, 'b.'); document.head.append(l)</script>",
     0, 0, NULL, 0},
    {"/insists", "text/html",
     "<script>if (!location.search) location.replace('?utm_source=me')</script><a id=l "
     "href='#part' "
     "style='position:absolute;left:0;top:0;width:100px;height:40px'>p</a>",
     0, 0, NULL, 0},
    {"/icon", "text/html",
     "<script>const l = document.createElement('link'); l.rel = 'icon'; "
     "l.href = location.origin.replace(/[a-z]+\\./, 'b.') + '/next'; document.head.append(l)"
     "</script>",
     0, 0, NULL, 0},
    {"/framed", "text/html",
     "<body><script>const f = document.createElement('iframe'); "
     "f.src = location.origin.replace(/[a-z]+\\./, 'b.') + '/reports'; document.body.append(f)"
     "</script>",
     0, 0, NULL, 0},
    {"/reports", "text/html", "<script>navigator.sendBeacon('/count?framed', 'x')</script>", 0, 0,
     NULL, 0},
    {"/strict", "text/html", "<p>ok", 0, 0, "Content-Security-Policy: connect-src 'self'\r\n", 0},
    {"/ok", "text/html", "<p>ok", 0, 0, NULL, 0},
    {"/moved", "text/html",
     "<script>const l = document.createElement('link'); l.rel = 'icon'; l.href = '/away.ico'; "
     "document.head.append(l)</script>",
     0, 0, NULL, 0},
    {"/away.ico", "text/plain", "", 0, 302, away, 0},
    {"/own", "text/plain", "x", 0, 0, NULL, 0},
    {"/next", "text/plain", "x", 0, 0, NULL, 0},
    {"/count", "text/plain", "x", 0, 0, "Access-Control-Allow-Origin: *\r\n", 0},
    {"http://from.test/page", "text/html",
     "<meta name=referrer content=unsafe-url><body style='margin:0'><a id=l href='#x' "
     "style='position:absolute;left:0;top:0;width:100px;height:40px'>p</a>",
     0, 0, NULL, 0},
    {"http://t.co/x", "text/html", "<p>on the way", 0, 0, "Set-Cookie: seen=1; Path=/\r\n", 0},
    {"http://long.test/x", "text/html", "<p>there", 0, 0, "Set-Cookie: seen=1; Path=/\r\n", 0},
    {0}};

static Browser* B;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static Buf heads;
static char shown[300];

/**
 * Write a request head down (srv_seen).
 * @param head (const char*)
 * @return (void)
 */
static void seen(const char* head) {
    pthread_mutex_lock(&mu);
    buf_puts(&heads, str_c(head));
    pthread_mutex_unlock(&mu);
}

/**
 * Tell whether a text is in what the server was told since forget().
 * @param s (const char*)
 * @return (bool)
 */
static bool told(const char* s) {
    pthread_mutex_lock(&mu);
    bool there = str_find(buf_str(&heads), str_c(s)) >= 0;
    pthread_mutex_unlock(&mu);
    return there;
}

/**
 * Forget what the server was told.
 * @return (void)
 */
static void forget(void) {
    pthread_mutex_lock(&mu);
    heads.n = 0;
    pthread_mutex_unlock(&mu);
}

/**
 * PageHost.discreet: every site but open.localhost.
 * @param ud (void*)
 * @param url (Str)
 * @return (bool)
 */
static bool discreet(void* ud, Str url) {
    UNUSED(ud);
    return str_find(url, S("//open.localhost")) < 0;
}

/**
 * Format a text with the port of the server; valid for the next three calls.
 * @param fmt (const char*) with one %d
 * @return (const char*)
 */
static const char* at(const char* fmt) {
    static char b[4][512];
    static int k;
    char* o = b[k++ & 3];
    snprintf(o, sizeof b[0], fmt, srv_port);
    return o;
}

/**
 * Evaluate a script in a page and return the result as text; valid until the next call.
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

/**
 * Send a tab to an address and let it load.
 * @param p (Page*)
 * @param url (const char*)
 * @return (void)
 */
static void go(Page* p, const char* url) {
    page_navigate(p, str_c(url));
    page_run(p, 5000);
}

/**
 * Click the link of a page after giving it an address.
 * @param p (Page*)
 * @param href (const char*) or NULL to leave it
 * @return (void)
 */
static void follow(Page* p, const char* href) {
    if (href) {
        Buf js = {0};
        buf_printf(&js, "l.href = '%s'; 1", href);
        buf_putc(&js, 0);
        ev(p, js.p);
        buf_free(&js);
    }
    page_run(p, 1000);
    page_paint(p, NULL);
    MouseInfo m = {.x = 20, .y = 20, .button = 0, .buttons = 1, .detail = 1};
    page_mouse_move(p, &m);
    page_mouse_button(p, &m, true);
    m.buttons = 0;
    page_mouse_button(p, &m, false);
    page_run(p, 5000);
}

/**
 * Wait until the server was told something, for at most ms milliseconds.
 * @param p (Page*)
 * @param s (const char*)
 * @param ms (f64)
 * @return (bool)
 */
static bool wait_told(Page* p, const char* s, f64 ms) {
    f64 end = now_ms() + ms;
    while (!told(s) && now_ms() < end) {
        page_step(p, 5);
        os_sleep(2);
    }
    return told(s);
}

/**
 * Check what becomes of an address on its way to the network.
 * @param p (Page*)
 * @return (void)
 */
static void t_addresses(Page* p) {
    go(p, at("http://a.localhost:%d/ok?a=1&utm_source=x&gclid=2"));
    CHECK_STR(ev(p, "location.href"), str_c(at("http://a.localhost:%d/ok?a=1")));
    go(p, at("http://a.localhost:%d/page"));
    follow(p, at("http://b.localhost:%d/ok?fbclid=1&b=2"));
    CHECK_STR(ev(p, "location.href"), str_c(at("http://b.localhost:%d/ok?b=2")));
    CHECK_STR(ev(p, "document.referrer"), str_c(at("http://a.localhost:%d/")));
    go(p, at("http://a.localhost:%d/page"));
    follow(p, at("https://www.google.com/url?sa=t&url=http%%3A%%2F%%2Fb.localhost%%3A%d%%2Fok"));
    CHECK_STR(ev(p, "location.href"), str_c(at("http://b.localhost:%d/ok")));
    CHECK(!told("utm_") && !told("gclid") && !told("fbclid"));
    forget();
    go(p, at("http://a.localhost:%d/insists"));
    page_run(p, 1000);
    CHECK_STR(ev(p, "location.href"), str_c(at("http://a.localhost:%d/insists?utm_source=me")));
    ev(p, "window.mark = 1");
    follow(p, NULL);
    CHECK_STR(ev(p, "location.hash + mark"), S("#part1"));
    go(p, at("http://open.localhost:%d/ok?utm_source=x"));
    CHECK_STR(ev(p, "location.search"), S("?utm_source=x"));
}

/**
 * Check pings, beacons and keepalive requests.
 * @param p (Page*)
 * @return (void)
 */
static void t_reports(Page* p) {
    go(p, at("http://a.localhost:%d/page"));
    forget();
    follow(p, NULL);
    CHECK(!wait_told(p, "POST /ping", 200));
    CHECK_STR(ev(p, at("String(navigator.sendBeacon('http://b.localhost:%d/count', 'x'))")),
              S("true"));
    CHECK_STR(ev(p, "String(navigator.sendBeacon('/own', 'x'))"), S("true"));
    ev(p, at("const u = 'http://b.localhost:%d/count'; window.got = '';"
             "(async () => { let r = await fetch(u, {keepalive: true, method: 'POST', body: 'x'});"
             "got += r.ok + ' ' + r.status + ' ' + (r.url == u) + ' ' + (await r.text()).length;"
             "r = await fetch(u, {keepalive: true, mode: 'no-cors'}); got += ' done' })(); 1"));
    page_run(p, 3000);
    CHECK_STR(ev(p, "got"), S("true 200 true 0 done"));
    CHECK(wait_told(p, "POST /own", 3000) && !told("/count"));
    ev(p, "fetch('/own?k', {keepalive: true}).then(r => r.text()).then(t => { got = t }); 1");
    page_run(p, 3000);
    CHECK_STR(ev(p, "got"), S("x"));
    ev(p,
       at("fetch('http://b.localhost:%d/count').then(r => r.text()).then(t => { got += t }); 1"));
    page_run(p, 3000);
    CHECK_STR(ev(p, "got"), S("xx"));
    CHECK(told("GET /count") && told(at("Referer: http://a.localhost:%d/\r\n")));
    CHECK(!told("/page\r\nSec") && told(at("Referer: http://a.localhost:%d/page")));

    go(p, at("http://open.localhost:%d/page"));
    forget();
    follow(p, NULL);
    CHECK(wait_told(p, "POST /ping", 3000));
    ev(p, at("navigator.sendBeacon('http://b.localhost:%d/count', 'x'); 1"));
    CHECK(wait_told(p, "POST /count", 3000));
    ev(p, at("fetch('http://b.localhost:%d/count?all'); 1"));
    CHECK(wait_told(p, "GET /count?all", 3000));
    CHECK(told(at("Referer: http://open.localhost:%d/page")));
}

/**
 * Check that reports of frames stay here too, and that a policy of the page still refuses.
 * @param p (Page*)
 * @return (void)
 */
static void t_frames(Page* p) {
    forget();
    go(p, at("http://a.localhost:%d/framed"));
    CHECK(told("GET /reports") && !wait_told(p, "/count?framed", 200));
    go(p, at("http://open.localhost:%d/framed"));
    CHECK(wait_told(p, "/count?framed", 3000));
    go(p, at("http://a.localhost:%d/strict"));
    ev(p, at("window.got = ''; fetch('http://b.localhost:%d/count', {keepalive: true})"
             ".then(() => { got = 'sent' }, e => { got = e.name }); 1"));
    page_run(p, 3000);
    CHECK_STR(ev(p, "got"), S("TypeError"));
}

/**
 * PageHost.favicon: icons are asked for only when somebody wants them.
 * @param ud (void*)
 * @param s (const Surface*)
 * @return (void)
 */
static void icon(void* ud, const Surface* s) {
    UNUSED(ud);
    UNUSED(s);
}

/**
 * Check that the icon of a tab comes from the site itself.
 * @param p (Page*)
 * @return (void)
 */
static void t_icon(Page* p) {
    forget();
    go(p, at("http://icon.localhost:%d/icon"));
    CHECK(wait_told(p, "GET /favicon.ico", 3000) && !told("GET /next"));
    forget();
    go(p, at("http://open.localhost:%d/icon"));
    CHECK(wait_told(p, "GET /next", 3000) && !told("GET /favicon.ico"));
}

/**
 * Check that the icon does not lead to another site by a redirect either.
 * @param p (Page*)
 * @return (void)
 */
static void t_icon_moved(Page* p) {
    snprintf(away, sizeof away, "Location: http://b.localhost:%d/next\r\n", srv_port);
    forget();
    go(p, at("http://a.localhost:%d/moved"));
    CHECK(wait_told(p, "GET /away.ico", 3000) && !wait_told(p, "GET /next", 300));
    forget();
    go(p, at("http://open.localhost:%d/moved"));
    CHECK(wait_told(p, "GET /next", 3000));
}

/**
 * PageHost.status: keep the address that is shown for a link.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void status(void* ud, Str s) {
    UNUSED(ud);
    snprintf(shown, sizeof shown, STR_FMT, STR_ARG(s));
}

/**
 * Check that the address shown for a link is the one it leads to.
 * @param p (Page*)
 * @return (void)
 */
static void t_shown(Page* p) {
    static const char* const is[][2] = {
        {"http://b.localhost:%d/ok?fbclid=1&b=2#c", "http://b.localhost:%d/ok?b=2#c"},
        {"https://www.google.com/url?q=http%%3A%%2F%%2Fb.localhost%%3A%d%%2Fok",
         "http://b.localhost:%d/ok"},
        {"http://open.localhost:%d/ok?fbclid=1", "http://open.localhost:%d/ok?fbclid=1"},
        {"mailto:%d@a.example", "mailto:%d@a.example"}};
    for (size_t i = 0; i < ARRAY_LEN(is); i++) {
        go(p, at("http://a.localhost:%d/page"));
        Buf js = {0};
        buf_printf(&js, "l.href = '%s'; 1", at(is[i][0]));
        buf_putc(&js, 0);
        ev(p, js.p);
        buf_free(&js);
        page_paint(p, NULL);
        page_mouse_move(p, &(MouseInfo){.x = 20, .y = 20});
        CHECK_STR(str_c(shown), str_c(at(is[i][1])));
        page_mouse_move(p, &(MouseInfo){.x = 300, .y = 200});
    }
    ev(p, "const f = document.createElement('iframe'); f.name = 'side'; document.body.append(f);"
          "l.href = '/ok?fbclid=1'; l.target = 'side'; 1");
    page_paint(p, NULL);
    page_mouse_move(p, &(MouseInfo){.x = 20, .y = 20});
    CHECK_STR(str_c(shown), str_c(at("http://a.localhost:%d/ok?fbclid=1")));
    page_mouse_move(p, &(MouseInfo){.x = 300, .y = 200});
}

/**
 * Check that nothing is fetched from another site before it is needed.
 * @param p (Page*)
 * @return (void)
 */
static void t_ahead(Page* p) {
    forget();
    go(p, at("http://a.localhost:%d/ahead"));
    CHECK(wait_told(p, "GET /own", 3000));
    CHECK(wait_told(p, "GET /count", 3000));
    CHECK(!wait_told(p, "GET /next", 200) && !told("GET / "));
}

/**
 * Count the connections that the server gets while a tab loads a page.
 * @param p (Page*)
 * @param url (const char*)
 * @return (int)
 */
static int connections(Page* p, const char* url) {
    page_run(p, 200);
    const int before = srv_conns;
    go(p, url);
    wait_told(p, "never", 200);
    return srv_conns - before;
}

/**
 * Check that not even a connection tells another site of a visit.
 * @param p (Page*)
 * @return (void)
 */
static void t_early(Page* p) {
    const int plain = connections(p, at("http://a.localhost:%d/ok"));
    CHECK(connections(p, at("http://a.localhost:%d/early")) == plain);
    const int open = connections(p, at("http://open.localhost:%d/ok"));
    CHECK(connections(p, at("http://open.localhost:%d/early")) == open + 1);
}

/**
 * Check that pages and workers can read what the header says.
 * @param p (Page*)
 * @return (void)
 */
static void t_gpc(Page* p) {
    forget();
    go(p, at("http://a.localhost:%d/page"));
    CHECK(told("Sec-GPC: 1"));
    CHECK_STR(ev(p, "String(navigator.globalPrivacyControl)"), S("true"));
    ev(p, "window.got = ''; const w = new Worker(URL.createObjectURL(new Blob(["
          "'postMessage(navigator.globalPrivacyControl)']))); w.onmessage = e => { got = "
          "String(e.data) }; 1");
    for (f64 end = now_ms() + 5000; now_ms() < end && !str_eq(ev(p, "got"), S("true"));)
        page_run(p, 50);
    CHECK_STR(ev(p, "got"), S("true"));
}

/**
 * Check that a short link hears neither where it was found nor who came before; other sites do.
 * Runs last: from here on all that is not of this computer goes to the test server as to a proxy.
 * @param p (Page*)
 * @return (void)
 */
static void t_short(Page* p) {
    net_set_proxy(browser_net(B), str_c(at("http://127.0.0.1:%d")));
    static const char* const to[] = {"http://t.co/x", "http://long.test/x"};
    for (int i = 0; i < 2; i++)
        for (int visit = 0; visit < 2; visit++) {
            go(p, "http://from.test/page");
            forget();
            follow(p, to[i]);
            CHECK_STR(ev(p, "location.href"), str_c(to[i]));
            CHECK(told(i ? "GET http://long.test/x " : "GET http://t.co/x "));
            CHECK(told("Referer: http://from.test/") == (i == 1));
            CHECK(told("seen=1") == (i == 1));
            CHECK(str_eq(ev(p, "document.referrer"), S("")) == (i == 0));
        }
}

/**
 * Test what pages of a discreet tab tell others.
 * @return (int)
 */
int main(void) {
    srv_seen = seen;
    srv_start(routes);
    B       = browser_new(&(BrowserConfig){.insecure_test_mode = true, .gpc = true});
    Page* p = page_new(B, &(PageHost){.discreet = discreet, .favicon = icon, .status = status}, 400,
                       300, 1);
    t_addresses(p);
    t_reports(p);
    t_frames(p);
    t_icon(p);
    t_icon_moved(p);
    t_shown(p);
    t_ahead(p);
    t_early(p);
    t_gpc(p);
    t_short(p);
    page_free(p);
    browser_free(B);
    buf_free(&heads);
    TEST_DONE();
}
