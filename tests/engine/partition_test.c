#include "engine.h"
#include "web.h"
#include "../child.h"
#include "../scratch.h"
#include "../test.h"
#include "server.h"
#include <math.h>

static char to_plain[512], over_there[512], over_sandboxed[512], over_again[512], nested[256],
    embeds[256];

static Route routes[] = {
    {"/plain", "text/html", "<body>plain", 0, 0, NULL, 0},
    {"/cookies", "text/html", "@cookies", 0, 0, NULL, 0},
    {"/log", "text/html", "<body>in", 0, 0,
     "Set-Cookie: n=1; SameSite=None; Secure; Max-Age=9999999\r\n"
     "Set-Cookie: p=1; SameSite=None; Secure; Partitioned; Max-Age=9999999\r\n",
     0},
    {"/through", "text/html", "", 0, 302, to_plain, 0},
    {"/script", "text/html", over_there, 0, 0, NULL, 0},
    {"/sandboxed", "text/html", over_sandboxed, 0, 0,
     "Content-Security-Policy: sandbox allow-scripts allow-top-navigation\r\n"
     "Set-Cookie: id=42; Max-Age=9999999\r\n",
     0},
    {"/again", "text/html", over_again, 0, 0, NULL, 0},
    {"/back", "text/html",
     "<script>document.cookie = 'js=1; max-age=99999'; setTimeout(() => history.back(), 50)"
     "</script>",
     0, 0, NULL, 0},
    {"/opaque", "text/html", nested, 0, 0, "Content-Security-Policy: sandbox allow-scripts\r\n", 0},
    {"/save", "text/html",
     "<a download href=/plain style='position:fixed;left:0;top:0;width:100%;height:100%'>x</a>", 0,
     0, NULL, 0},
    {"/nested", "text/html", nested, 0, 0, NULL, 0},
    {"/embeds", "text/html", embeds, 0, 0, "Content-Security-Policy: sandbox allow-scripts\r\n", 0},
    {"/sw.js", "text/javascript",
     "onmessage = async e => e.source.postMessage('got ' + await (await fetch('/cookies')).text())",
     0, 0, NULL, 0},
    {"/kept.js", "text/javascript", "window.kept = 1", 0, 0, "Cache-Control: max-age=999\r\n", 0},
    {.path = NULL}};

static Browser* B;
static int asked;
static bool answer;
static char asked_for[128], saved_for[256];

/**
 * Count the questions and give the answer of the test (PageHost.storage_access).
 * @param ud (void*)
 * @param embedded (Str)
 * @param top (Str)
 * @return (bool)
 */
static bool h_access(void* ud, Str embedded, Str top) {
    UNUSED(ud);
    asked++;
    snprintf(asked_for, sizeof asked_for, STR_FMT " " STR_FMT, STR_ARG(embedded), STR_ARG(top));
    return answer;
}

/**
 * Note who a download is for: the origin that caused it and that of the tab, when it was a frame
 * (PageHost.download_from).
 * @param ud (void*)
 * @param url (Str)
 * @param name (Str)
 * @param origin (Str)
 * @param top (Str)
 * @return (void)
 */
static void h_download(void* ud, Str url, Str name, Str origin, Str top) {
    UNUSED(ud);
    UNUSED(url);
    UNUSED(name);
    snprintf(saved_for, sizeof saved_for, STR_FMT " " STR_FMT, STR_ARG(origin), STR_ARG(top));
}

static Page* go(Page* p, const char* host, const char* path);
static Page* tab;

/**
 * Open a tab as the application does (PageHost.open).
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param fg (bool)
 * @return (Page*)
 */
static Page* h_open(void* ud, Str url, Str target, bool fg) {
    UNUSED(ud);
    UNUSED(target);
    UNUSED(fg);
    tab = page_new(B, &(PageHost){0}, 400, 300, 1);
    page_navigate(tab, url);
    return tab;
}

/**
 * Start a browser on a profile, NULL for none.
 * @param dir (const char*)
 * @return (void)
 */
static void start(const char* dir) {
    B = browser_new(&(BrowserConfig){.profile_dir = dir, .insecure_test_mode = true});
}

/**
 * Load a path of the test server under a host name in a page, a new tab when it is NULL.
 * @param p (Page*)
 * @param host (const char*)
 * @param path (const char*)
 * @return (Page*)
 */
static Page* go(Page* p, const char* host, const char* path) {
    if (!p)
        p = page_new(
            B, &(PageHost){.storage_access = h_access, .download_from = h_download, .open = h_open},
            400, 300, 1);
    Buf u = {0};
    buf_printf(&u, "http://%s:%d%s", host, srv_port, path);
    page_navigate(p, buf_str(&u));
    CHECK(page_run(p, 8000));
    buf_free(&u);
    return p;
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

/**
 * Run the body of an async function in a page and return what it returned, or the error's name.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str later(Page* p, const char* js) {
    Buf b = {0};
    buf_printf(&b,
               "window.res = 'pending'; (async () => { %s })().then(v => { res = String(v) }, e => "
               "{ res = e.name }); 1",
               js);
    buf_putc(&b, 0);
    ev(p, b.p);
    buf_free(&b);
    f64 end = now_ms() + 8000;
    do
        page_run(page_top(p), 200);
    while (str_eq(ev(p, "res"), S("pending")) && now_ms() < end);
    return ev(p, "res");
}

/**
 * Append a frame with further attributes to a page and wait for it to load.
 * @param p (Page*)
 * @param host (const char*)
 * @param path (const char*)
 * @param attr (const char*) script that sets them on f
 * @return (Page*)
 */
static Page* frame_as(Page* p, const char* host, const char* path, const char* attr) {
    char js[512];
    snprintf(js, sizeof js,
             "{ const f = document.createElement('iframe'); f.style = 'position:fixed;left:0;top:0;"
             "width:100%%;height:100%%;border:0'; %s; f.src = 'http://%s:%d%s'; "
             "document.body.append(f) } 1",
             attr, host, srv_port, path);
    int n = page_nframes(p);
    ev(p, js);
    CHECK(page_run(p, 8000));
    CHECK(page_nframes(p) == n + 1);
    return page_frame(p, n);
}

/**
 * Append a frame to a page and wait for it to load.
 * @param p (Page*)
 * @param host (const char*)
 * @param path (const char*)
 * @return (Page*)
 */
static Page* frame(Page* p, const char* host, const char* path) {
    return frame_as(p, host, path, "");
}

/**
 * Click in the middle of a page.
 * @param p (Page*)
 * @return (void)
 */
static void click(Page* p) {
    MouseInfo m = {.x = 200, .y = 150, .detail = 1};
    page_mouse_move(p, &m);
    page_mouse_button(p, &m, true);
    page_mouse_button(p, &m, false);
    page_run(p, 200);
}

#define TEXT "document.body.textContent"
#define SENT "return (await fetch('/cookies')).text()"

/**
 * Check cookies of an embedded site, on the wire and in script.
 * @return (void)
 */
static void t_cookies(void) {
    start(NULL);
    Page* p = go(NULL, "t.localhost", "/log");
    CHECK_STR(ev(p, "document.cookie"), S("n=1; p=1"));
    go(p, "a.localhost", "/plain");
    CHECK_STR(ev(frame(p, "t.localhost", "/cookies"), TEXT), S(""));
    Page* t = frame(p, "t.localhost", "/log");
    CHECK_STR(ev(t, "document.cookie"), S("p=1"));
    CHECK_STR(later(t, SENT), S("p=1"));
    ev(t, "document.cookie = 'x=1; SameSite=None; Secure'; "
          "document.cookie = 'y=1; SameSite=None; Secure; Partitioned'; 1");
    CHECK_STR(ev(t, "document.cookie"), S("p=1; y=1"));

    CHECK_STR(ev(page_frame(frame(p, "b.localhost", "/nested"), 0), TEXT), S("p=1; y=1"));
    go(p, "b.localhost", "/plain");
    CHECK_STR(ev(frame(p, "t.localhost", "/cookies"), TEXT), S(""));
    go(p, "t.localhost", "/cookies");
    CHECK_STR(ev(p, TEXT), S("n=1; p=1"));
    go(p, "a.localhost", "/opaque");
    CHECK_STR(ev(page_frame(p, 0), TEXT), S(""));
    page_free(p);
    browser_free(B);
}

/**
 * Click a link to a path of the tracker with the Command key, which opens `tab`.
 * @param p (Page*)
 * @param path (const char*)
 * @return (void)
 */
static void command_click(Page* p, const char* path) {
    char js[256];
    snprintf(js, sizeof js,
             "document.body.innerHTML = '<a href=http://t.localhost:%d%s style=\"position:fixed;"
             "left:0;top:0;width:100%%;height:100%%\">x</a>'; 1",
             srv_port, path);
    ev(p, js);
    page_run(p, 200);
    MouseInfo m = {.x = 200, .y = 150, .detail = 1, .meta = true};
    tab         = NULL;
    page_mouse_move(p, &m);
    page_mouse_button(p, &m, true);
    page_mouse_button(p, &m, false);
    CHECK(tab && page_run(tab, 8000));
}

/**
 * Check that a link opened in a new tab is one of the page it is on, not an address that the user
 * entered: Strict cookies stay behind.
 * @return (void)
 */
static void t_link_in_tab(void) {
    start(NULL);
    Page* p = go(NULL, "t.localhost", "/log");
    ev(p, "document.cookie = 's=1; SameSite=Strict'; document.cookie = 'l=1; SameSite=Lax'; 1");
    go(p, "t.localhost", "/cookies");
    CHECK_STR(ev(p, TEXT), S("n=1; p=1; s=1; l=1"));
    go(p, "a.localhost", "/plain");
    command_click(p, "/cookies");
    CHECK_STR(ev(tab, TEXT), S("n=1; p=1; l=1"));
    CHECK_STR(ev(tab, "document.referrer"), S(""));
    page_free(tab);
    page_free(p);
    browser_free(B);
}

static _Atomic int kept_asked;

/**
 * Count the requests for /kept.js (srv_seen).
 * @param head (const char*)
 * @return (void)
 */
static void count_kept(const char* head) { kept_asked += strstr(head, "GET /kept.js") != NULL; }

/**
 * Check that pages without an origin do not share a cache, but for those of one site.
 * @return (void)
 */
static void t_opaque(void) {
    static const char* const hosts[] = {"a.localhost", "b.localhost", "www.a.localhost"};
    static const int want[]          = {1, 2, 2};
    start(NULL);
    srv_seen   = count_kept;
    kept_asked = 0;
    for (size_t i = 0; i < ARRAY_LEN(hosts); i++) {
        Page* p = go(NULL, hosts[i], "/embeds");
        CHECK_STR(ev(p, "origin + kept"), S("null1"));
        CHECK(kept_asked == want[i]);
        page_free(p);
    }
    srv_seen = NULL;
    browser_free(B);
}

/**
 * Check that a download tells the host when it was a frame that asked, and in whose tab.
 * @return (void)
 */
static void t_download(void) {
    char want[128];
    start(NULL);
    Page* p = go(NULL, "t.localhost", "/save");
    click(p);
    snprintf(want, sizeof want, "http://t.localhost:%d ", srv_port);
    CHECK_STR(str_c(saved_for), str_c(want));
    go(p, "a.localhost", "/plain");
    frame(p, "t.localhost", "/save");
    click(p);
    snprintf(want, sizeof want, "http://t.localhost:%d http://a.localhost:%d", srv_port, srv_port);
    CHECK_STR(str_c(saved_for), str_c(want));
    page_free(p);
    browser_free(B);
}

#define STORE                                                                                      \
    "localStorage.k = V; sessionStorage.k = V; await caches.open('c' + V);"                        \
    "const o = indexedDB.open('d' + V); await new Promise(r => { o.onsuccess = r }); "             \
    "o.result.close(); window.ch = new BroadcastChannel('c'); ch.onmessage = e => { window.heard " \
    "= e.data }; return 1"
#define SEEN                                                                                       \
    "return [localStorage.k, sessionStorage.k, await caches.keys(), "                              \
    "(await indexedDB.databases()).map(d => d.name)].join()"

/**
 * Show a URL in a new frame of a page and return the text of that.
 * @param p (Page*)
 * @param url (const char*)
 * @return (Str)
 */
static Str framed(Page* p, const char* url) {
    char js[512];
    snprintf(js, sizeof js,
             "{ const f = document.createElement('iframe'); f.src = '%s'; document.body.append(f) "
             "} 1",
             url);
    int n = page_nframes(p);
    ev(p, js);
    page_run(p, 8000);
    CHECK(page_nframes(p) == n + 1);
    return ev(page_frame(p, n), TEXT);
}

/**
 * Check localStorage, sessionStorage, caches, databases and channels of an embedded site.
 * @return (void)
 */
static void t_storage(void) {
    start(NULL);
    Page *a = go(NULL, "a.localhost", "/plain"), *b = go(NULL, "b.localhost", "/plain"),
         *own = go(NULL, "t.localhost", "/plain");
    Page *ta = frame(a, "t.localhost", "/plain"), *tb = frame(b, "t.localhost", "/plain");
    CHECK_STR(later(own, "const V = 'own';" STORE), S("1"));
    CHECK_STR(later(ta, SEEN), S(",,,"));
    CHECK_STR(later(ta, "const V = 'a';" STORE), S("1"));
    CHECK_STR(later(tb, SEEN), S(",,,"));
    CHECK_STR(later(tb, "const V = 'b';" STORE), S("1"));
    CHECK_STR(later(own, SEEN), S("own,own,cown,down"));
    CHECK_STR(later(ta, SEEN), S("a,a,ca,da"));
    ev(ta, "ch.postMessage('from a'); 1");
    page_run(b, 300);
    page_run(own, 300);
    CHECK_STR(ev(tb, "typeof heard"), S("undefined"));
    CHECK_STR(ev(own, "typeof heard"), S("undefined"));
    char js[512];
    ev(ta, "window.u = URL.createObjectURL(new Blob(['x'])); 1");
    CHECK_STR(later(ta, "return (await fetch(u)).text()"), S("x"));
    snprintf(js, sizeof js, "return (await fetch('" STR_FMT "')).text()", STR_ARG(ev(ta, "u")));
    CHECK_STR(later(tb, js), S("TypeError"));
    CHECK_STR(later(own, js), S("TypeError"));
    CHECK_STR(later(ta, js), S("x"));
    snprintf(js, sizeof js,
             "return new Promise(r => { const s = document.createElement('script'); s.onload = () "
             "=> r('in'); s.onerror = () => r('no'); s.src = '" STR_FMT
             "'; document.body.append(s) })",
             STR_ARG(ev(ta, "u")));
    CHECK_STR(later(tb, js), S("no"));
    snprintf(js, sizeof js, STR_FMT,
             STR_ARG(ev(ta, "URL.createObjectURL(new Blob(['shown'], {type: 'text/html'}))")));
    CHECK_STR(framed(a, js), S("shown"));
    CHECK(!str_eq(framed(b, js), S("shown")) && !str_eq(framed(own, js), S("shown")));
    Page* a2 = go(NULL, "www.a.localhost", "/plain");
    CHECK_STR(ev(frame(a2, "t.localhost", "/plain"), "localStorage.k"), S("a"));
    page_free(a);
    page_free(a2);
    page_free(b);
    page_free(own);
    browser_free(B);
}

/**
 * Check that the protection can be turned off for one site, and that this is remembered.
 * @param dir (const char*)
 * @return (void)
 */
static void t_exception(const char* dir) {
    char site[64];
    snprintf(site, sizeof site, "http://www.a.localhost:%d/x", srv_port);
    start(dir);
    Net* n = browser_net(B);
    CHECK(net_protection(n, str_c(site)));
    net_set_protection(n, str_c(site), false);
    net_set_protection(n, S("about:blank"), false);
    net_set_protection(n, S("not an address"), false);
    browser_free(B);
    start(dir);
    n = browser_net(B);
    CHECK(!net_protection(n, S("https://a.localhost/")) &&
          net_protection(n, S("http://b.localhost/")));
    Page* p = go(NULL, "t.localhost", "/log");
    ev(p, "localStorage.k = 'own'; 1");
    go(p, "a.localhost", "/plain");
    Page* t = frame(p, "t.localhost", "/cookies");
    CHECK_STR(ev(t, TEXT), S("n=1"));
    CHECK_STR(ev(t, "localStorage.k"), S("own"));
    CHECK_STR(later(t, "return document.hasStorageAccess()"), S("true"));
    go(p, "b.localhost", "/plain");
    t = frame(p, "t.localhost", "/cookies");
    CHECK_STR(ev(t, TEXT), S(""));
    CHECK_STR(ev(t, "String(localStorage.k)"), S("undefined"));
    net_set_protection(n, str_c(site), true);
    go(p, "a.localhost", "/plain");
    CHECK_STR(ev(frame(p, "t.localhost", "/cookies"), TEXT), S(""));
    net_set_protection_all(n, false);
    CHECK(!net_protection(n, S("https://any.localhost/")));
    go(p, "b.localhost", "/plain");
    CHECK_STR(ev(frame(p, "t.localhost", "/cookies"), TEXT), S("n=1"));
    net_set_protection_all(n, true);
    go(p, "b.localhost", "/plain");
    CHECK_STR(ev(frame(p, "t.localhost", "/cookies"), TEXT), S(""));
    page_free(p);
    browser_free(B);
}

#define HAS "return document.hasStorageAccess()"
#define ASK "await document.requestStorageAccess(); return 'yes'"
#define STATE "return (await navigator.permissions.query({name: 'storage-access'})).state"

static _Atomic int sockets, sockets_with_cookies;

/**
 * Count the WebSocket handshakes, and those that carry a cookie (srv_seen).
 * @param head (const char*)
 * @return (void)
 */
static void count_sockets(const char* head) {
    if (!strstr(head, "GET /socket"))
        return;
    sockets_with_cookies += srv_cookies(head).n > 0;
    sockets++;
}

#define SOCKET                                                                                     \
    "const s = new WebSocket('ws://' + location.host + '/socket'); "                               \
    "await new Promise(r => s.onclose = r); return 'closed'"
#define WORKER(kind, before, after)                                                                \
    "const js = `" before                                                                          \
    "fetch('${location.origin}/cookies').then(r => r.text()).then(t => " after                     \
    "`; const w = new " kind "(URL.createObjectURL(new Blob([js], {type: "                         \
    "'text/javascript'}))); return await new Promise(r => (w.port || w).onmessage = e => "         \
    "r(e.data))"
#define DEDICATED WORKER("Worker", "", "postMessage('got ' + t))")
#define WORKER_SOCKET                                                                              \
    "const js = `const s = new WebSocket('ws://${location.host}/socket'); "                        \
    "s.onclose = () => postMessage('closed')`; const w = new Worker(URL.createObjectURL(new "      \
    "Blob([js], {type: 'text/javascript'}))); return await new Promise(r => w.onmessage = e => "   \
    "r(e.data))"
#define SHARED_SOCKET                                                                              \
    "const js = `onconnect = c => { const s = new WebSocket('ws://${location.host}/socket'); "     \
    "s.onclose = () => c.ports[0].postMessage('closed') }`; const w = new SharedWorker("           \
    "URL.createObjectURL(new Blob([js], {type: 'text/javascript'}))); "                            \
    "return await new Promise(r => w.port.onmessage = e => r(e.data))"
#define SHARED WORKER("SharedWorker", "onconnect = c => ", "c.ports[0].postMessage('got ' + t))")

/**
 * Check what a frame of a site with storage access sends of its cookies by each way there is.
 * @param t (Page*) the frame
 * @param may (bool) no policy and no sandbox bars it
 * @return (void)
 */
static void sends(Page* t, bool may) {
    const char* own = may ? "n=1" : "";
    CHECK_STR(later(t, HAS), may ? S("true") : S("false"));
    CHECK_STR(ev(t, "document.cookie"), str_c(own));
    CHECK_STR(later(t, SENT), str_c(own));
    CHECK_STR(later(t, DEDICATED), may ? S("got n=1") : S("got "));
    srv_seen = count_sockets;
    sockets = sockets_with_cookies = 0;
    CHECK_STR(later(t, SOCKET), S("closed"));
    CHECK(sockets == 1 && sockets_with_cookies == may);
    CHECK_STR(later(t, WORKER_SOCKET), S("closed"));
    CHECK(sockets == 2 && sockets_with_cookies == 2 * may);
    srv_seen = NULL;
    ev(t, "location.href = '/cookies?again'");
    CHECK(page_run(page_top(t), 8000));
    CHECK_STR(ev(t, TEXT), str_c(own));
}

/**
 * Check that workers which serve more than one document never use a storage access grant.
 * @param t (Page*) a frame that may
 * @return (void)
 */
static void shared_send_none(Page* t) {
    CHECK_STR(later(t, SHARED), S("got "));
    srv_seen = count_sockets;
    sockets = sockets_with_cookies = 0;
    CHECK_STR(later(t, SHARED_SOCKET), S("closed"));
    CHECK(sockets == 1 && !sockets_with_cookies);
    srv_seen = NULL;
    CHECK_STR(later(t, "await navigator.serviceWorker.register('/sw.js'); "
                       "const r = await navigator.serviceWorker.ready; "
                       "const got = new Promise(y => navigator.serviceWorker.onmessage = y); "
                       "navigator.serviceWorker.startMessages(); r.active.postMessage(1); "
                       "return (await got).data"),
              S("got "));
}

/**
 * Check the Storage Access API: no question without a click, one question, and what a yes gives.
 * @return (void)
 */
static void t_storage_access(void) {
    start(NULL);
    Page* p = go(NULL, "t.localhost", "/log");
    CHECK_STR(later(p, HAS), S("true"));
    CHECK_STR(later(p, ASK), S("yes"));
    go(p, "a.localhost", "/plain");
    CHECK_STR(later(frame(p, "www.a.localhost", "/plain"), HAS), S("true"));
    Page* t = frame(p, "t.localhost", "/plain");
    CHECK_STR(later(t, HAS), S("false"));
    CHECK_STR(later(t, STATE), S("prompt"));
    CHECK_STR(later(t, ASK), S("NotAllowedError"));
    CHECK(asked == 0);
    answer = true;
    click(p);
    CHECK_STR(later(t, ASK), S("yes"));
    CHECK(asked == 1);
    char want[128];
    snprintf(want, sizeof want, "http://t.localhost:%d/ http://a.localhost:%d", srv_port, srv_port);
    CHECK_STR(str_c(asked_for), str_c(want));
    CHECK_STR(later(t, HAS), S("true"));
    CHECK_STR(later(t, STATE), S("granted"));
    CHECK_STR(ev(t, "document.cookie"), S("n=1"));
    CHECK_STR(later(t, SENT), S("n=1"));
    CHECK_STR(ev(frame(p, "t.localhost", "/cookies"), TEXT), S(""));
    static const char* const barred[] = {"f.allow = \"storage-access 'none'\"",
                                         "f.sandbox = 'allow-scripts allow-same-origin'"};
    go(p, "a.localhost", "/plain");
    for (size_t i = 0; i < ARRAY_LEN(barred); i++) {
        t = frame_as(p, "t.localhost", "/plain", barred[i]);
        CHECK_STR(later(t, STATE), S("denied"));
        CHECK_STR(later(t, ASK), S("NotAllowedError"));
        CHECK_STR(later(frame_as(p, "www.a.localhost", "/plain", barred[i]), ASK), S("yes"));
        sends(frame_as(p, "t.localhost", "/cookies", barred[i]), false);
    }
    t = frame_as(p, "t.localhost", "/cookies", "f.allow = 'storage-access'");
    sends(t, true);
    shared_send_none(t);
    CHECK(asked == 1);
    go(p, "b.localhost", "/plain");
    t      = frame(p, "t.localhost", "/plain");
    answer = false;
    click(p);
    CHECK_STR(later(t, ASK), S("NotAllowedError"));
    click(p);
    CHECK_STR(later(t, ASK), S("NotAllowedError"));
    CHECK(asked == 2);
    CHECK_STR(ev(t, "document.cookie"), S(""));
    page_free(p);
    browser_free(B);
}

static const char* self;

/**
 * Run a part of this test with a browser on the profile in a process of its own, as when the user
 * starts it anew.
 * @param dir (const char*)
 * @param part (const char*) of `parts`
 * @param arg (const char*)
 * @return (void)
 */
static void session(const char* dir, const char* part, const char* arg) {
    char port[16];
    snprintf(port, sizeof port, "%d", srv_port);
    const char* args[] = {self, part, dir, arg, port, NULL};
    OsChild c;
    int code = -1;
    CHECK(os_spawn(args, false, &c) && os_child_done(&c, INFINITY, &code) && code == 0);
}

/**
 * Have a page of a.localhost, which has cookies of its own, send its tab to a path of the tracker.
 * @param path (const char*)
 * @return (Page*)
 */
static Page* sent_to(const char* path) {
    char js[128];
    Page* p = go(NULL, "a.localhost", "/log");
    snprintf(js, sizeof js, "location = 'http://t.localhost:%d%s'; 1", srv_port, path);
    ev(p, js);
    CHECK(page_run(p, 8000));
    return p;
}

/**
 * Session: pass through the tracker, which leaves something behind, and end up where we were.
 * @param path (const char*)
 * @return (void)
 */
static void pass_through(const char* path) {
    Page* p = sent_to(path);
    CHECK_STR(ev(p, "location.host.split(':')[0] + location.pathname"), S("a.localhost/plain"));
    page_free(p);
}

/**
 * Session: open a link to the tracker in a tab of its own with the Command key; it passes on.
 * @param path (const char*)
 * @return (void)
 */
static void pass_in_tab(const char* path) {
    Page* p = go(NULL, "a.localhost", "/log");
    command_click(p, path);
    CHECK_STR(ev(tab, "location.pathname"), S("/plain"));
    page_free(tab);
    page_free(p);
}

/**
 * Session: the tracker sends the user back, or closes the tab that a page sent to it.
 * @param path (const char*)
 * @return (void)
 */
static void back_or_closed(const char* path) {
    page_free(sent_to(path));
    char js[128];
    Page* p = go(NULL, "a.localhost", "/log");
    snprintf(js, sizeof js, "location.replace('http://t.localhost:%d/cookies'); 1", srv_port);
    ev(p, js);
    CHECK(page_run(p, 8000));
    ev(p, "document.cookie = 'js=1; max-age=99999'; localStorage.id = 1; close(); 1");
    CHECK(page_closed(p));
    page_free(p);
}

/**
 * Session: use the tracker's site after a link to it, and have the browser crash.
 * @param path (const char*)
 * @return (void)
 */
static void use_and_crash(const char* path) {
    Page* p = sent_to(path);
    CHECK_STR(later(p, "const V = 'x'; localStorage.id = 7;" STORE), S("1"));
    click(p);
    _exit(t_fail_ != 0);
}

/**
 * Session: follow a link to the tracker's site and read there, without a click.
 * @param path (const char*)
 * @return (void)
 */
static void stay_there(const char* path) {
    Page* p = sent_to(path);
    CHECK_STR(later(p, "const V = 'x'; localStorage.id = 7;" STORE), S("1"));
    page_free(p);
}

/**
 * Session: look what the tracker has of its own, its cookies and stored items, and whether the
 * other site still has its cookies.
 * @param want (const char*)
 * @return (void)
 */
static void look(const char* want) {
    Page* p = go(NULL, "t.localhost", "/cookies");
    CHECK_STR(later(p, "return [document.body.textContent, localStorage.id, "
                       "(await indexedDB.databases()).length].join('|')"),
              str_c(want));
    go(p, "a.localhost", "/plain");
    CHECK_STR(ev(p, "document.cookie"), S("n=1; p=1"));
    page_free(p);
}

/**
 * Check that a site which passes the user on, by redirect or script, is new again after a restart,
 * and one the user stays on is not.
 * @param dir (const char*)
 * @return (void)
 */
static void t_passing_through(const char* dir) {
    session(dir, "pass_through", "/through");
    session(dir, "look", "||0");
    session(dir, "pass_through", "/script");
    session(dir, "look", "||0");
    session(dir, "pass_through", "/sandboxed");
    session(dir, "look", "||0");
    session(dir, "pass_through", "/again");
    session(dir, "look", "||0");
    session(dir, "pass_in_tab", "/through");
    session(dir, "look", "||0");
    session(dir, "back_or_closed", "/back");
    session(dir, "look", "||0");
    session(dir, "stay_there", "/log");
    session(dir, "look", "n=1; p=1|7|1");
    session(dir, "pass_through", "/script");
    session(dir, "look", "n=1; p=1; js=1|42|2");
}

/**
 * Session: look what the tracker has stored without cookies.
 * @param want (const char*)
 * @return (void)
 */
static void look_stored(const char* want) {
    Page* p = go(NULL, "t.localhost", "/plain");
    CHECK_STR(later(p, "return localStorage.id + '|' + (await indexedDB.databases()).length"),
              str_c(want));
    page_free(p);
}

/**
 * Check that what a site stored is written once the user clicks there, not when all goes well.
 * @param dir (const char*)
 * @return (void)
 */
static void t_crash(const char* dir) {
    session(dir, "use_and_crash", "/plain");
    session(dir, "look_stored", "7|1");
}

#define CACHE_IN                                                                                   \
    "const c = await caches.open('c'); await caches.open('empty'); "                               \
    "const put = (u, t) => c.put(u, new Response(t, {status: 201, headers: {'X-A': t}})); "        \
    "await put('/1', 'one'); await put('/2', 'two'); await put('/3', 'x'.repeat(3e5)); "           \
    "await put('/1', 'uno'); await c.delete('/2'); await put('/2', ''); return 'in'"
#define CACHE_OUT                                                                                  \
    "const out = await caches.keys(), c = await caches.open('c'); "                                \
    "for (const q of await c.keys()) { const r = await c.match(q); out.push(new URL(q.url)."       \
    "pathname + r.status + r.headers.get('x-a').slice(0, 3) + (await r.text()).length) } "         \
    "return out.join()"

/**
 * Session: fill a cache and, if asked to, use the page, which is what lets it be written; crash.
 * @param how (const char*)
 * @return (void)
 */
static void fill_cache(const char* how) {
    Page* p = sent_to("/plain");
    CHECK_STR(later(p, CACHE_IN), S("in"));
    if (!strcmp(how, "use"))
        click(p);
    CHECK_STR(later(p, CACHE_OUT), S("c,empty,/1201uno3,/3201xxx300000,/22010"));
    _exit(t_fail_ != 0);
}

/**
 * Session: look what is in the cache.
 * @param want (const char*)
 * @return (void)
 */
static void look_cache(const char* want) {
    Page* p = go(NULL, "t.localhost", "/plain");
    CHECK_STR(later(p, CACHE_OUT), str_c(want));
    page_free(p);
}

/**
 * Session: clear the data of all sites, or of one, while its page is open.
 * @param site (const char*)
 * @return (void)
 */
static void clear_cache(const char* site) {
    Page* p = go(NULL, "t.localhost", "/plain");
    CHECK_STR(later(p, "window.c = await caches.open('c'); return (await c.keys()).length"),
              S("3"));
    Net* n = browser_net(B);
    CHECK(web_site_size(net_profile_dir(n), 0, S("other.localhost")) == 0);
    CHECK(web_site_size(net_profile_dir(n), 0, S("t.localhost")) > 300000);
    web_site_data(browser_runtime(B), n, str_c(site), true);
    CHECK(web_site_size(net_profile_dir(n), 0, S("")) == 0);
    CHECK_STR(later(p, "return [await caches.has('c'), await c.match('/1')].join()"), S("false,"));
    page_free(p);
}

/**
 * Find the largest file below a folder.
 * @param dir (const char*)
 * @param out (char*) a ScratchPath, gets its path
 * @return (u64) its size, 0 when there is none
 */
static u64 largest(const char* dir, char* out) {
    u64 most = 0;
    OsDir* d = os_dir_open(dir);
    for (const char* name; (name = os_dir_next(d));) {
        ScratchPath path, inner = "";
        OsStat st;
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!os_stat(path, &st))
            continue;
        const u64 size = st.dir ? largest(path, inner) : st.size;
        if (size > most) {
            most = size;
            snprintf(out, sizeof(ScratchPath), "%s", st.dir ? inner : path);
        }
    }
    os_dir_close(d);
    return most;
}

/**
 * Cut the largest file below a folder in half, as a crash may do.
 * @param dir (const char*)
 * @return (void)
 */
static void damage(const char* dir) {
    ScratchPath caches, path = "";
    snprintf(caches, sizeof caches, "%s/caches", dir);
    CHECK(largest(caches, path) > 200 << 10 && file_write(path, S("junk")));
}

/**
 * Check that caches outlive the browser once the user has been to the site, that a damaged file
 * costs its record only, and that clearing leaves nothing.
 * @param dir (const char*)
 * @return (void)
 */
static void t_cache_files(const char* dir) {
    session(dir, "fill_cache", "pass");
    session(dir, "look_cache", "");
    session(dir, "fill_cache", "use");
    session(dir, "look_cache", "c,empty,/1201uno3,/3201xxx300000,/22010");
    session(dir, "clear_cache", "t.localhost");
    session(dir, "look_cache", "");
    session(dir, "fill_cache", "use");
    damage(dir);
    session(dir, "look_cache", "c,empty,/1201uno3,/22010");
}

/**
 * Check that a profile of before all this keeps its logins, and data without cookies.
 * @param dir (const char*)
 * @return (void)
 */
static void t_old_profile(const char* dir) {
    char path[700];
    snprintf(path, sizeof path, "%s/cookies", dir);
    Buf b = {0};
    buf_printf(&b, "browser-cookies 1\nold.localhost\t/\t\tlogin\tme\t1\t1\t%.0f\t1112\n",
               wall_ms() + 1e9);
    CHECK(file_write(path, buf_str(&b)));
    buf_free(&b);
    for (int i = 0; i < 2; i++) {
        start(dir);
        Page* p = go(NULL, "old.localhost", "/cookies");
        CHECK_STR(ev(p, TEXT), S("login=me"));
        page_free(p);
        browser_free(B);
    }
}

static const struct {
    const char* name;
    void (*run)(const char* arg);
} parts[] = {{"pass_through", pass_through},     {"look", look},
             {"back_or_closed", back_or_closed}, {"stay_there", stay_there},
             {"use_and_crash", use_and_crash},   {"look_stored", look_stored},
             {"pass_in_tab", pass_in_tab},       {"fill_cache", fill_cache},
             {"look_cache", look_cache},         {"clear_cache", clear_cache}};

/**
 * Be the process of a session: what `session` gave, and the port of its server.
 * @param argv (char**)
 * @return (int)
 */
static int be_session(char** argv) {
    srv_port = atoi(argv[4]);
    for (size_t i = 0; i < ARRAY_LEN(parts); i++)
        if (!strcmp(parts[i].name, argv[1])) {
            start(argv[2]);
            parts[i].run(argv[3]);
            browser_free(B);
            return t_fail_ != 0;
        }
    return 2;
}

/**
 * Test that third parties are kept apart, on a local server with several hosts.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    os_args(&argc, &argv);
    log_level = LOG_ERROR;
    child_limit(120000, argc == 5 ? 60000 : 300000);
    if (argc == 5)
        return be_session(argv);
    self = argv[0];
    ScratchPath dir;
    CHECK(scratch_new(dir, "partition"));
    srv_start(routes);
    snprintf(to_plain, sizeof to_plain,
             "Set-Cookie: id=42; Max-Age=9999999\r\nLocation: http://a.localhost:%d/plain\r\n",
             srv_port);
    snprintf(over_there, sizeof over_there,
             "<script>document.cookie = 'js=1; max-age=99999'; localStorage.id = 42; "
             "indexedDB.open('d').onsuccess = () => { location.replace('http://a.localhost:%d/"
             "plain') }</script>",
             srv_port);
    snprintf(over_sandboxed, sizeof over_sandboxed,
             "<script>location = 'http://a.localhost:%d/plain'</script>", srv_port);
    snprintf(over_again, sizeof over_again,
             "<script>if (document.cookie) location = 'http://a.localhost:%d/plain'; else { "
             "document.cookie = 'js=1; max-age=99999'; location.reload() }</script>",
             srv_port);
    snprintf(embeds, sizeof embeds, "<script src=http://t.localhost:%d/kept.js></script>",
             srv_port);
    snprintf(nested, sizeof nested, "<iframe src=http://t.localhost:%d/cookies></iframe>",
             srv_port);
    t_passing_through(dir);
    CHECK(scratch_free(dir) && os_make_dir(dir));
    t_crash(dir);
    t_cookies();
    t_link_in_tab();
    t_opaque();
    t_download();
    t_storage();
    t_storage_access();
    CHECK(scratch_free(dir) && os_make_dir(dir));
    t_cache_files(dir);
    CHECK(scratch_free(dir) && os_make_dir(dir));
    t_old_profile(dir);
    t_exception(dir);
    CHECK(scratch_free(dir));
    TEST_DONE();
}
