#include "engine.h"
#include "paint.h"
#include "../../src/web/internal.h"
#include "../../src/base/pressure.c"
#include "../test.h"
#include "server.h"

#define KEEP                                                                                       \
    "<title>-</title><script>const p = r => new Promise((a, b) => { r.onsuccess = () => "          \
    "a(r.result); r.onerror = () => b(r.error); });\n"                                             \
    "const open = () => { const o = indexedDB.open('d'); o.onupgradeneeded = () => "               \
    "o.result.createObjectStore('s'); return p(o); };\n"                                           \
    "const air = new BroadcastChannel('air'); let heard = ''; air.onmessage = e => heard += "      \
    "e.data;\n"                                                                                    \
    "async function save(v) { localStorage.a = v; sessionStorage.b = v; document.cookie = 'c=' + " \
    "v; const d = await open(); await p(d.transaction('s', 'readwrite').objectStore('s').put(v, "  \
    "1)); d.close(); const c = await caches.open('c'); await c.put('/x', new Response(v)); "       \
    "navigator.locks.request('l', () => new Promise(() => {})); air.postMessage(v); "              \
    "document.title = 'saved'; }\n"                                                                \
    "async function show() { const d = await open(); const q = await "                             \
    "p(d.transaction('s').objectStore('s').get(1)); d.close(); const r = await "                   \
    "caches.match('/x'); const free = await navigator.locks.request('l', {ifAvailable: true}, l "  \
    "=> !!l); document.title = [localStorage.a, sessionStorage.b, document.cookie, q, r && await " \
    "r.text(), free, heard].join(); }\n"                                                           \
    "function churn() { for (let i = 0; i < 300; i++) { const e = document.createElement('p'), r " \
    "= document.createRange(); document.body.append(e); r.selectNode(e); new "                     \
    "MutationObserver(() => {}).observe(e, {attributes: true}); e.remove(); } "                    \
    "document.title = document.body instanceof HTMLBodyElement; }\n"                               \
    "function work() { heard = ''; const s = new SharedWorker('/work'); s.port.onmessage = e => "  \
    "document.title = [e.data, heard].join(); }</script><body>"                                    \
    "<svg width=9 height=9><image width=9 height=9 href='data:image/svg+xml,<svg "                 \
    "xmlns=\"http://www.w3.org/2000/svg\" width=\"9\" height=\"9\"/>'/></svg>"

#define WORK                                                                                       \
    "let n = 0; const air = new BroadcastChannel('air'); onconnect = e => { "                      \
    "air.postMessage('w'); "                                                                       \
    "const o = indexedDB.open('d'); o.onsuccess = () => { const g = "                              \
    "o.result.transaction('s').objectStore('s').get(1); g.onsuccess = () => { o.result.close(); "  \
    "setTimeout(() => e.ports[0].postMessage([++n, g.result].join()), 50); }; }; };"

#define BUSY                                                                                       \
    "let n = 0; function more() { const o = indexedDB.open('w' + n++ % 9); o.onupgradeneeded = "   \
    "() => o.result.createObjectStore('s').put('x'.repeat(9999), 1); o.onsuccess = () => { "       \
    "o.result.close(); caches.open('w' + n).then(c => c.put('/w', new Response('x'))).then(more);" \
    " if (n == 5) postMessage(0); }; } more(); more(); more();"

static const Route routes[] = {
    {"/busy", "text/javascript", BUSY, 0, 0, NULL, 0},
    {"/", "text/html", KEEP, 0, 0, NULL, 0},
    {"/picture", "text/html",
     "<title>-</title><img src='data:image/gif;base64,"
     "R0lGODlhAQABAIAAAAEAAAAAACwAAAAAAQABAAACAkQBADs='>",
     0, 0, NULL, 0},
    {"/work", "text/javascript", WORK, 0, 0, NULL, 0},
    {"/rests", "text/html", "<p>rests", 0, 0, "Cache-Control: max-age=60\r\n", 0},
    {.path = NULL},
};

/**
 * Load the test page in a browser.
 * @param b (Browser*)
 * @return (Page*)
 */
static Page* page_in(Browser* b) {
    Page* p = page_new(b, &(PageHost){0}, 800, 600, 1);
    Buf u   = {0};
    buf_printf(&u, "http://localhost:%d/", srv_port);
    page_navigate(p, buf_str(&u));
    CHECK(page_run(p, 8000));
    buf_free(&u);
    return p;
}

/**
 * Run a script and tell whether the title of the document becomes want.
 * @param p (Page*)
 * @param run (const char*)
 * @param want (const char*)
 * @return (bool)
 */
static bool shows(Page* p, const char* run, const char* want) {
    Buf t = {0};
    page_eval(p, str_c(run), &t);
    CHECK(page_run(p, 8000));
    t.n = 0;
    page_eval(p, S("document.title"), &t);
    bool same = str_eq(buf_str(&t), str_c(want));
    if (!same)
        fprintf(stderr, "%s: got " STR_FMT ", want %s\n", run, STR_ARG(buf_str(&t)), want);
    buf_free(&t);
    return same;
}

/**
 * Leave the document of a tab, say that memory is short or not, and come back.
 * @param p (Page*)
 * @param is_short (bool)
 * @return (bool) whether the same document is shown again
 */
static bool rests(Page* p, bool is_short) {
    char url[64];
    snprintf(url, sizeof url, "http://localhost:%d/rests", srv_port);
    page_navigate(p, str_c(url));
    CHECK(page_run(p, 8000));
    const u32 id = page_document_id(p);
    page_navigate(p, S("data:text/html,<p>next"));
    CHECK(page_run(p, 8000) && page_document_id(p) != id);
    if (is_short) {
        Buf out = {0};
        on_short(NULL);
        page_eval(p, S("setTimeout(() => 0)"), &out);
        page_step(p, 50);
        buf_free(&out);
    }
    CHECK(page_go(p, -1) && page_run(p, 8000));
    return page_document_id(p) == id;
}

/**
 * Test that documents rest in both browsers, that short memory drops those of both, and that the
 * word still comes when one of them has ended.
 * @param home (Browser*)
 * @param cfg (const BrowserConfig*) of the other
 * @return (void)
 */
static void test_rest(Browser* home, const BrowserConfig* cfg) {
    Browser* apart = browser_new(cfg);
    Page *a = page_in(home), *b = page_in(apart);
    CHECK(rests(a, false) && rests(b, false));
    CHECK(shows(a, "document.title = 1", "1") && shows(b, "document.title = 2", "2"));
    CHECK(!rests(a, true) && !rests(b, true));
    CHECK(rests(a, false));
    CHECK(rests(b, false));
    browser_free(apart);
    CHECK(!rests(a, true));
    CHECK(rests(a, false));
    page_free(a);
}

/**
 * Test that a worker that goes on storing while its browser ends leaves nothing behind.
 * @param cfg (const BrowserConfig*)
 * @return (void)
 */
static void test_worker(const BrowserConfig* cfg) {
    for (int i = 0; i < 5; i++) {
        Browser* b = browser_new(cfg);
        Page* p    = page_in(b);
        CHECK(shows(p, "new Worker('/busy').onmessage = () => document.title = 'busy'", "busy"));
        u32 serial = net_serial(browser_net(b));
        CHECK(web_idb_site(S(""), serial, S(""), false) > 0);
        browser_free(b);
        u64 left = 1;
        for (f64 end = now_ms() + 5000; left && now_ms() < end; os_sleep(20))
            left = web_idb_site(S(""), serial, S(""), false) +
                   web_caches_site(S(""), serial, S(""), false);
        CHECK(!left);
    }
}

static u64 owner_seen;

/**
 * Stand in for the confined decoder and note whose picture it is.
 * @param data (Str)
 * @param owner (u64)
 * @param straight (bool)
 * @return (Image*)
 */
static Image* note_owner(Str data, u64 owner, bool straight) {
    owner_seen = owner;
    return image_decode(data);
}

/**
 * Return for whom a browser has the picture of the test server decoded.
 * @param b (Browser*)
 * @return (u64)
 */
static u64 picture_of(Browser* b) {
    Page* p    = page_in(b);
    owner_seen = 0;
    CHECK(shows(p, "location.href = '/picture'", "-"));
    page_free(p);
    return owner_seen;
}

/**
 * Test that pictures of the same site in two browsers have two owners, and in one browser one: a
 * process that decodes sees the pictures of one owner only.
 * @param home (Browser*)
 * @param apart (Browser*)
 * @return (void)
 */
static void test_pictures(Browser* home, Browser* apart) {
    image_decode_elsewhere = note_owner;
    const u64 ours = picture_of(home), own = picture_of(apart);
    CHECK(ours && own && ours != own);
    CHECK(picture_of(home) == ours && picture_of(apart) == own);
    image_decode_elsewhere = NULL;
}

/**
 * Test that what two browsers keep stays apart, and that ending one empties it.
 * @return (int)
 */
int main(void) {
    srv_start(routes);
    Browser* home     = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    BrowserConfig cfg = {.insecure_test_mode = true, .apart = true};
    Browser* apart    = browser_new(&cfg);
    Page *a = page_in(home), *b = page_in(apart);
    CHECK(shows(a, "void save('home')", "saved"));
    CHECK(shows(b, "void show()", ",,,,,true,"));
    CHECK(shows(b, "void save('own')", "saved"));
    CHECK(shows(a, "void show()", "home,home,c=home,home,home,false,"));
    CHECK(shows(b, "void show()", "own,own,c=own,own,own,false,"));
    CHECK(shows(a, "work()", "1,home,w"));
    CHECK(shows(b, "work()", "1,own,w"));
    CHECK(shows(a, "document.title = heard", "w"));
    for (int i = 0; i < 4; i++) {
        CHECK(shows(a, "churn()", "true"));
        CHECK(shows(b, "churn()", "true"));
    }
    Page* c = page_in(apart);
    CHECK(shows(c, "void show()", "own,,c=own,own,own,false,"));

    Net *hn = browser_net(home), *an = browser_net(apart);
    u64 had = web_site_data(browser_runtime(home), hn, S("localhost"), false);
    CHECK(net_site_storage(hn, S("localhost"), false) > 0);
    CHECK(net_site_storage(an, S("localhost"), false) > 0);
    CHECK(had > 0 && web_site_data(browser_runtime(apart), an, S("localhost"), true) > 0);
    CHECK(web_site_data(browser_runtime(home), hn, S("localhost"), false) == had);
    CHECK(shows(b, "void save('own')", "saved"));

    page_free(c);
    test_pictures(home, apart);
    Surface* s = surface_new(800, 600);
    page_paint(b, s);
    surface_free(s);
    CHECK(svg_images_forget() == 1);
    s = surface_new(800, 600);
    page_paint(b, s);
    surface_free(s);
    page_free(b);
    browser_free(apart);
    CHECK(svg_images_forget() == 0);
    CHECK(shows(a, "void show()", "home,home,c=home,home,home,false,w"));
    apart = browser_new(&cfg);
    b     = page_in(apart);
    CHECK(shows(b, "void show()", ",,,,,true,"));
    browser_free(apart);
    test_worker(&cfg);
    test_rest(home, &cfg);
    CHECK(shows(a, "churn()", "true"));
    page_free(a);
    browser_free(home);
    TEST_DONE();
}
