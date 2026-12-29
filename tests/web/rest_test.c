#include "web_test.h"

/**
 * Return a page whose document, an empty one, is loaded.
 * @param rt (JSRuntime*)
 * @return (Page*)
 */
static Page* loaded(JSRuntime* rt) {
    Page* p    = fake_page(rt, "/nonexistent", NULL, NULL);
    p->setup   = wt_setup;
    p->console = wt_console;
    fake_load_html(p, S("<body>"), S("https://example.test/"));
    fake_run(p, 8000, NULL);
    return p;
}

/**
 * Run a script in a page until it calls done().
 * @param p (Page*)
 * @param js (const char*)
 * @return (void)
 */
static void run(Page* p, const char* js) {
    wt_done = false;
    wt_eval(p, js);
    fake_run(p, 8000, &wt_done);
    CHECK(wt_done);
    if (!wt_done)
        fprintf(stderr, "never done: %s\n", js);
}

/**
 * Check which things that a page started keep it from resting.
 * @return (void)
 */
static void t_who(void) {
    static const struct {
        const char* js;
        bool may;
    } cases[] = {
        {"", true},
        {"onpagehide = () => 1; addEventListener('beforeunload', () => 1)", true},
        {"onunload = () => 1", false},
        {"addEventListener('unload', () => 1)", false},
        {"new BroadcastChannel('x').onmessage = () => 1", true},
        {"const c = new MessageChannel(); c.port1.onmessage = () => 1", true},
        {"fetch('/x')", false},
        {"navigator.locks.request('l', () => new Promise(() => 1))", false},
        {"new WebSocket('ws://localhost:9/')", false},
        {"indexedDB.open('w')", false},
    };

    JSRuntime* rt = js_runtime_new();
    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        Page* p = loaded(rt);
        wt_eval(p, cases[i].js);
        const bool may = web_can_rest(p->web);
        if (may != cases[i].may)
            fprintf(stderr, "%s: %d\n", cases[i].js, may);
        CHECK(may == cases[i].may);
        fake_free(p);
    }
    js_runtime_free(rt);
}

/**
 * Check that a resting page holds up neither messages nor databases, and knows that it missed them.
 * @return (void)
 */
static void t_missed(void) {
    static const char open[] =
        "var db, asked = 0; indexedDB.open('rest', 1).onsuccess = e => { db = e.target.result; "
        "db.onversionchange = () => { asked++; db.close(); }; done(); }; "
        "var heard = 0; new BroadcastChannel('rest').onmessage = () => heard++;";
    static const char upgrade[] =
        "var how = ''; const r = indexedDB.open('rest', 2); r.onblocked = () => how += 'blocked'; "
        "r.onsuccess = () => { eq(how, '', 'not blocked'); r.result.close(); done(); };";
    JSRuntime* rt = js_runtime_new();
    Page *a = loaded(rt), *b = loaded(rt);
    run(a, open);
    CHECK(web_can_rest(a->web));
    web_rest(a->web, true);
    CHECK(!web_missed(a->web));
    web_rest(a->web, false);
    run(a, "db.createObjectStore; eq(db.version, 1, 'still open'); eq(asked, 0, 'not asked'); "
           "try { db.transaction('none') } catch (e) { eq(e.name, 'NotFoundError', 'open') } "
           "done();");

    web_rest(a->web, true);
    run(b, upgrade);
    CHECK(web_missed(a->web));
    fake_free(a);

    a = loaded(rt);
    run(a, "indexedDB.deleteDatabase('rest').onsuccess = () => done()");
    run(a, open);
    web_rest(a->web, true);
    run(b, "new BroadcastChannel('rest').postMessage(1); setTimeout(done, 20)");
    CHECK(web_missed(a->web));
    web_rest(a->web, false);
    run(a, "setTimeout(() => { eq(heard, 0, 'heard nothing'); db.close(); done(); }, 20)");
    run(b, "indexedDB.deleteDatabase('rest').onsuccess = () => done()");
    fake_free(a);
    fake_free(b);
    js_runtime_free(rt);
}

/**
 * Check that databases and caches take from one quota, whichever was written first.
 * @return (void)
 */
static void t_shared_quota(void) {
    JSRuntime* rt = js_runtime_new();
    Page* a       = loaded(rt);
    web_use_quota(100000);
    run(a, "const big = 'x'.repeat(60000), kept = () => caches.open('c').then(c => "
           "c.put('/big', new Response(big))).then(() => 'kept', e => e.name);"
           "const wrote = () => new Promise(r => { const q = indexedDB.open('room', 1);"
           "q.onupgradeneeded = () => q.result.createObjectStore('s'); q.onsuccess = () => {"
           "const t = q.result.transaction('s', 'readwrite'); t.objectStore('s').put(big, 1);"
           "t.oncomplete = () => { q.result.close(); r('kept') };"
           "t.onabort = () => { q.result.close(); r(t.error.name) } } });"
           "const gone = () => new Promise(r => indexedDB.deleteDatabase('room').onsuccess = r);"
           "var how; kept().then(async x => { how = [x, await wrote()]; await caches.delete('c');"
           "await gone(); how.push(await wrote(), await kept());"
           "eq(how.join(), 'kept,QuotaExceededError,kept,QuotaExceededError', 'one quota'); "
           "done(); })");
    web_use_quota(1073741824.0);
    fake_free(a);
    js_runtime_free(rt);
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    t_who();
    t_missed();
    t_shared_quota();
    TEST_DONE();
}
