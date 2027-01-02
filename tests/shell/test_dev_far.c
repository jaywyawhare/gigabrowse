#include "../../src/shell/dev_far.h"
#include "../../src/shell/inspect.h"
#include "ext_app.h"
#include "sandbox.h"

enum { ROUNDS = 40000, HEARD_MAX = 1 << 20 };

static const Route routes[] = {
    {"/a", "text/html",
     "<!doctype html><title>a</title><style>p:hover{color:rgb(1,2,3)}p:focus{color:rgb(4,5,6)}"
     "</style><p id=p>first",
     0, 0, NULL, 0},
    {"/sw.js", "text/javascript",
     "onsync = e => e.waitUntil(self.clients.matchAll({ includeUncontrolled: true }).then(l => "
     "l.forEach(c => c.postMessage(e.tag))))",
     0, 0, NULL, 0},
    {"/b", "text/html", "<!doctype html><title>b</title><p id=p>second", 0, 0, NULL, 0},
    {0}};

typedef struct Tool {
    DevClient* c;
    Buf heard;
} Tool;

/**
 * DevClient.send: keep the message.
 * @param ud (void*) Tool
 * @param json (Str)
 * @return (void)
 */
static void hear(void* ud, Str json) {
    Tool* t = ud;
    if (t->heard.n < HEARD_MAX)
        buf_puts(&t->heard, json);
}

/**
 * Tell whether a tool has heard something, and wait for it.
 * @param t (Tool*)
 * @param part (const char*)
 * @param ms (f64)
 * @return (bool)
 */
static bool heard(Tool* t, const char* part, f64 ms) {
    const f64 end = now_ms() + ms;
    while (str_find(buf_str(&t->heard), str_c(part)) < 0) {
        if (now_ms() > end) {
            fprintf(stderr, "not heard: %s, but " STR_FMT "\n", part,
                    STR_ARG(str_cut(buf_str(&t->heard), 600)));
            return false;
        }
        rest(4);
    }
    return true;
}

/**
 * Send a call.
 * @param t (Tool*)
 * @param json (const char*)
 * @return (void)
 */
static void call(Tool* t, const char* json) {
    t->heard.n = 0;
    dev_message(t->c, str_c(json));
}

/**
 * Say something as the renderer of a tab would.
 * @param t (const Tab*)
 * @param session (int)
 * @param json (const char*)
 * @return (void)
 */
static void lie(const Tab* t, int session, const char* json) {
    Buf b    = {0};
    Pack p   = {.out = &b};
    Str text = str_c(json);
    pack_u32(&p, DEV_SAYS, UINT32_MAX);
    dev_pack_call(&p, &session, &text);
    dev_far_said(t->page, buf_str(&b), NULL);
    buf_free(&b);
}

/**
 * What is written is what is read.
 * @return (void)
 */
static void round_trip(void) {
    Arena a       = {0};
    Buf b         = {0};
    DevSession s  = {0};
    DevPart part  = {.serial = 7, .on = DEV_RUNTIME | DEV_DOM, .ours = true, .of = &s};
    DevState from = {.tab = 3, .first = 1 << 20, .place = 9, .loader = 1ull << 40, .n = 1};
    DevState to   = {0};
    DevLit lit = {.node = 5, .at = {.content = {1, 2, 3, 4}}, .label = S("p#p")}, back = {0};
    from.p = &part;
    dev_boot_add(&s, 11, S("let x"), S("apart"));
    vec_push(&s.bindings, str_dupz(S("tell")));
    vec_push(&s.sticky, str_dupz(S("{}")));
    dev_pack_state(&(Pack){.out = &b}, &from);
    dev_pack_state(&(Pack){.in = buf_str(&b), .mem = &a}, &to);
    CHECK(to.tab == 3 && to.first == 1 << 20 && to.place == 9 && to.loader == 1ull << 40);
    CHECK(to.n == 1 && to.p[0].serial == 7 && to.p[0].on == part.on && to.p[0].ours);
    DevSession* r = to.p[0].of;
    CHECK(r->boots.n == 1 && r->boots.p[0].id == 11 && !strcmp(r->boots.p[0].world, "apart"));
    CHECK(r->bindings.n == 1 && !strcmp(r->bindings.p[0], "tell") && r->sticky.n == 1);
    DevSession* const both[] = {&s, r};
    for (size_t i = 0; i < ARRAY_LEN(both); i++) {
        dev_boots_clear(both[i]);
        dev_texts_clear(&both[i]->bindings.p, &both[i]->bindings.n);
        dev_texts_clear(&both[i]->sticky.p, &both[i]->sticky.n);
        vec_free(&both[i]->boots);
        vec_free(&both[i]->bindings);
        vec_free(&both[i]->sticky);
    }
    b.n = 0;
    dev_pack_lit(&(Pack){.out = &b}, &lit);
    dev_pack_lit(&(Pack){.in = buf_str(&b), .mem = &a}, &back);
    CHECK(back.node == 5 && back.at.content.w == 3);
    CHECK_STR(back.label, S("p#p"));
    buf_free(&b);
    arena_free(&a);
}

/**
 * A renderer speaks for its own tab only, answers only what was asked, and only once, and sends
 * only events of what it has.
 * @param one (Tool*)
 * @param two (Tool*)
 * @param a (const Tab*)
 * @param b (const Tab*)
 * @return (void)
 */
static void liar(Tool* one, Tool* two, const Tab* a, const Tab* b) {
    const int s1 = one->c->sessions.p[0]->serial, s2 = two->c->sessions.p[0]->serial;
    rest(100);
    one->heard.n = two->heard.n = 0;
    lie(a, s2, "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"x\":\"other tab\"}}");
    lie(b, s1, "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"x\":\"other tab\"}}");
    lie(a, s2, "{\"id\":1,\"result\":{\"x\":\"other tab\"}}");
    lie(a, s1, "{\"id\":77,\"result\":{\"x\":\"not asked\"}}");
    lie(a, s1, "{\"method\":\"Target.targetCreated\",\"params\":{\"x\":\"no\"}}");
    lie(a, s1, "{\"method\":\"Network.responseReceived\",\"params\":{\"x\":\"no\"}}");
    lie(a, s1, "{\"method\":\"Browser.downloadProgress\",\"params\":{\"x\":\"no\"}}");
    lie(a, s1, "{\"method\":\"Runtime.x\\\",\\\"y\",\"params\":{\"x\":\"no\"}}");
    lie(a, s1, "{\"method\":\"Runtime.consoleAPICalled\",\"params\":[1]}");
    lie(a, s1, "{\"method\":\"Runtime.consoleAPICalled\"");
    CHECK_STR(buf_str(&one->heard), S(""));
    CHECK_STR(buf_str(&two->heard), S(""));
    lie(a, s1,
        "{\"method\":\"Runtime.consoleAPICalled\",\"sessionId\":\"X\",\"params\":{\"y\":1}}");
    CHECK(heard(one, "\"params\":{\"y\":1}", 0));
    CHECK(str_find(buf_str(&one->heard), S("sessionId")) < 0 && !two->heard.n);
}

/**
 * Any bytes do no harm, those that look right most of all.
 * @param t (const Tab*)
 * @param session (int)
 * @return (void)
 */
static void any_bytes(const Tab* t, int session) {
    Buf good[5] = {0};
    Str texts[] = {S("{\"method\":\"Runtime.executionContextCreated\",\"params\":{\"context\":{"
                     "\"id\":3,\"auxData\":{\"isDefault\":true,\"frameId\":\"F\"}}}}"),
                   S("{\"id\":5,\"error\":{\"code\":-1,\"message\":\"m\"}}")};
    DevLit lit  = {.node = 5, .label = S("p#p")};
    for (int i = 0; i < 2; i++) {
        Pack p = {.out = &good[i]};
        pack_u32(&p, DEV_SAYS, UINT32_MAX);
        dev_pack_call(&p, &session, &texts[i]);
    }
    pack_u32(&(Pack){.out = &good[2]}, DEV_LIT, UINT32_MAX);
    dev_pack_lit(&(Pack){.out = &good[2]}, &lit);
    pack_u32(&(Pack){.out = &good[3]}, DEV_LOADER, UINT32_MAX);
    pack_u32(&(Pack){.out = &good[3]}, 12, UINT32_MAX);
    pack_u32(&(Pack){.out = &good[3]}, 1, UINT32_MAX);
    Str url = S("http://a.localhost/x"), who = S("{\"type\":\"parser\",\"lineNumber\":3}");
    pack_u32(&(Pack){.out = &good[4]}, DEV_ASKS, UINT32_MAX);
    pack_bytes(&(Pack){.out = &good[4]}, &url);
    pack_bytes(&(Pack){.out = &good[4]}, &who);
    srand(5);
    const f64 end = now_ms() + 8000;
    for (int i = 0; i < ROUNDS && now_ms() < end; i++) {
        Buf b = {0}, out = {0};
        const Buf* from = &good[rand() % 5];
        buf_put(&b, from->p, from->n - (rand() % 4 ? 0 : (size_t)rand() % from->n));
        for (int k = rand() % 5; k > 0 && b.n; k--)
            b.p[(size_t)rand() % b.n] = (char)rand();
        dev_far_said(t->page, buf_str(&b), rand() % 2 ? &out : NULL);
        Arena a    = {0};
        DevState s = {0};
        dev_pack_state(&(Pack){.in = buf_str(&b), .mem = &a}, &s);
        for (u32 k = 0; k < s.n; k++)
            if (s.p[k].of) {
                dev_boots_clear(s.p[k].of);
                dev_texts_clear(&s.p[k].of->bindings.p, &s.p[k].of->bindings.n);
                dev_texts_clear(&s.p[k].of->sticky.p, &s.p[k].of->sticky.n);
                vec_free(&s.p[k].of->boots);
                vec_free(&s.p[k].of->bindings);
                vec_free(&s.p[k].of->sticky);
            }
        arena_free(&a);
        buf_free(&b);
        buf_free(&out);
    }
    for (int i = 0; i < 5; i++)
        buf_free(&good[i]);
}

/**
 * Return the node that the last answer named.
 * @param t (const Tool*)
 * @param key (const char*) with its quotes and colon
 * @return (int)
 */
static int named(const Tool* t, const char* key) {
    const i64 at = str_find(buf_str(&t->heard), str_c(key));
    return at < 0 ? 0 : atoi(t->heard.p + at + strlen(key));
}

/**
 * Tools that open on a page in a process of its own leave its document as it is.
 * @param t (const Tab*) in front
 * @return (void)
 */
static void attaching(const Tab* t) {
    const i64 place = page_process(t->page);
    const u32 doc   = page_document_id(t->page);
    EVAL("window.made = 7", "7");
    win_command(app.wins.p[0], CMD_INSPECT);
    rest(400);
    CHECK(inspect_of(app.wins.p[0]) != NULL);
    EVAL("window.made", "7");
    CHECK(page_process(t->page) == place && page_document_id(t->page) == doc);
    win_command(app.wins.p[0], CMD_INSPECT);
    rest(50);
}

/**
 * Wait for a line of the console that begins with a text.
 * @param v (const Inspect*)
 * @param want (const char*)
 * @return (bool)
 */
static bool logged(const Inspect* v, const char* want) {
    const f64 end = now_ms() + 8000;
    for (;;) {
        for (size_t i = 0; i < v->logs.n; i++) {
            const ILog* l = v->logs.p[i];
            if (l->mark == '<' && l->parts.n && str_starts(str_c(l->parts.p[0]->text), str_c(want)))
                return true;
        }
        if (now_ms() > end)
            return false;
        rest(20);
    }
}

#define BUSY "for (const end = Date.now() + 2500; Date.now() < end;); "

/**
 * What our console runs for longer than one waits is shown when it is ready.
 * @return (void)
 */
static void slow_console(void) {
    win_command(app.wins.p[0], CMD_INSPECT);
    rest(400);
    Inspect* v = inspect_of(app.wins.p[0]);
    CHECK(v != NULL);
    if (!v)
        return;
    f64 began = now_ms();
    inspect_run(v, S(BUSY "6 * 7"));
    CHECK(now_ms() - began < 1000);
    CHECK(logged(v, "42"));
    inspect_run(v, S(BUSY "nobody()"));
    CHECK(logged(v, "ReferenceError"));
    for (size_t i = 0; i < v->logs.n; i++) {
        const ILog* l = v->logs.p[i];
        CHECK(!l->parts.n || !str_eq(str_c(l->parts.p[0]->text), S("\xe2\x80\xa6")));
    }
    began = now_ms();
    inspect_run(v, S("'quick'"));
    CHECK(now_ms() - began < 1000 && logged(v, "\"quick\""));
    win_command(app.wins.p[0], CMD_INSPECT);
    rest(50);
}

/**
 * Draw frames until the right side of the tools has a line with a text, for some seconds.
 * @param v (Inspect*)
 * @param part (const char*)
 * @return (bool)
 */
static bool comes(Inspect* v, const char* part) {
    for (const f64 end = now_ms() + 15000; now_ms() < end;) {
        bool found = false;
        win_frame(app.wins.p[0], now_ms());
        for (size_t i = 0; i < v->right.rows.n; i++) {
            Buf b = {0};
            for (int k = 0; k < v->right.rows.p[i].nruns; k++)
                buf_puts(&b, v->right.rows.p[i].run[k].s);
            found |= str_find(buf_str(&b), str_c(part)) >= 0;
            buf_free(&b);
        }
        if (found)
            return true;
        rest(20);
    }
    return false;
}

/**
 * Type an expression to watch.
 * @param v (Inspect*)
 * @param js (Str)
 * @return (void)
 */
static void watch(Inspect* v, Str js) {
    set_z(&v->editing, S("watch"));
    inspect_panel(v->pane)->done(app.wins.p[0], v, js);
}

/**
 * What a slow page answers after the tools have stopped waiting is shown all the same.
 * @return (void)
 */
static void slow_watch(void) {
    win_command(app.wins.p[0], CMD_INSPECT);
    rest(400);
    Inspect* v = inspect_of(app.wins.p[0]);
    CHECK(v != NULL);
    if (!v)
        return;
    inspect_pane(v, INSPECT_SOURCES);
    win_frame(app.wins.p[0], now_ms());
    watch(v, S("(() => { " BUSY "return 'slow' + 'one'; })()"));
    watch(v, S("(() => { " BUSY "return {deep: 'in' + 'side'}; })()"));
    CHECK(comes(v, ": \"slowone\""));
    CHECK(comes(v, "deep: \"inside\""));
    win_command(app.wins.p[0], CMD_INSPECT);
    rest(50);
}

/**
 * While a tool says there is no network, a page in a renderer gets no sync.
 * @param one (Tool*) of the tab in front
 * @return (void)
 */
static void offline(Tool* one) {
    EVAL("window.got = ''; navigator.serviceWorker.register('/sw.js');"
         "navigator.serviceWorker.onmessage = e => { got = e.data };"
         "navigator.serviceWorker.startMessages(); navigator.serviceWorker.ready.then(r => { "
         "window.reg = r }); 1",
         "1");
    rest(1000);
    EVAL("typeof reg", "object");
    call(one, "{\"id\":20,\"method\":\"Network.emulateNetworkConditions\",\"params\":{\"offline\":"
              "true}}");
    CHECK(heard(one, "\"id\":20", 6000));
    EVAL("navigator.onLine", "false");
    EVAL("reg.sync.register('t').then(() => {}); 1", "1");
    rest(1500);
    EVAL("got", "");
    call(one, "{\"id\":21,\"method\":\"Network.emulateNetworkConditions\",\"params\":{\"offline\":"
              "false}}");
    CHECK(heard(one, "\"id\":21", 6000));
    rest(1500);
    EVAL("got", "t");
}

/**
 * :hover and :focus are forced on an element and let go again.
 * @param one (Tool*) of the tab in front
 * @return (void)
 */
static void forced(Tool* one) {
    char json[200];
    call(one, "{\"id\":10,\"method\":\"DOM.getDocument\"}");
    CHECK(heard(one, "\"id\":10", 6000));
    const int root = named(one, "\"nodeId\":");
    snprintf(json, sizeof json,
             "{\"id\":11,\"method\":\"DOM.querySelector\",\"params\":{\"nodeId\":%d,"
             "\"selector\":\"#p\"}}",
             root);
    call(one, json);
    CHECK(heard(one, "\"id\":11", 6000));
    const int node                  = named(one, "\"nodeId\":");
    static const char* const want[] = {"\"hover\"", "\"focus\"", ""};
    static const char* const gets[] = {"rgb(1, 2, 3)", "rgb(4, 5, 6)", "rgb(0, 0, 0)"};
    for (int i = 0; i < 3; i++) {
        snprintf(json, sizeof json,
                 "{\"id\":%d,\"method\":\"CSS.forcePseudoState\",\"params\":{\"nodeId\":%d,"
                 "\"forcedPseudoClasses\":[%s]}}",
                 12 + i, node, want[i]);
        call(one, json);
        CHECK(heard(one, "\"result\"", 6000));
        EVAL("getComputedStyle(p).color", gets[i]);
    }
}

/**
 * Run all checks.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    UNUSED(argc);
    char path[700];
    snprintf(path, sizeof path, "%s", argv[0]);
    char* end = strstr(path, "tests/");
    CHECK(end != NULL);
    if (!end)
        return 1;
    snprintf(end, sizeof path - (size_t)(end - path), "browser-child");
    round_trip();
    sandbox_set_program(path);
    fx_start(routes);
    browser_use_processes(app.b, true);
    visit("a.localhost", "/a");
    Tab* a = front();
    win_open(app.wins.p[0], S("about:blank"), true, -1);
    visit("b.localhost", "/b");
    Tab* b = front();
    CHECK(page_is_far(a->page) && page_is_far(b->page));
    CHECK(page_process(a->page) != page_process(b->page));
    win_select(app.wins.p[0], tabs_find(app.wins.p[0], a));
    attaching(a);
    slow_console();
    slow_watch();
    Tool one = {0}, two = {0};
    one.c = dev_client(hear, &one, DEV_TARGET, a->id, false);
    two.c = dev_client(hear, &two, DEV_TARGET, b->id, false);
    call(&one, "{\"id\":1,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":"
               "\"document.querySelector('p').textContent\"}}");
    CHECK(heard(&one, "\"value\":\"first\"", 6000));
    call(&two, "{\"id\":1,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":"
               "\"document.title\"}}");
    CHECK(heard(&two, "\"value\":\"b\"", 6000));
    forced(&one);
    offline(&one);
    liar(&one, &two, a, b);
    any_bytes(a, one.c->sessions.p[0]->serial);
    call(&one, "{\"id\":2,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"6*7\"}}");
    CHECK(heard(&one, "\"value\":42", 6000));
    call(&two, "{\"id\":3,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"6*7\"}}");
    CHECK(heard(&two, "\"value\":42", 6000));
    dev_client_free(one.c);
    dev_client_free(two.c);
    CHECK(!dev.on);
    buf_free(&one.heard);
    buf_free(&two.heard);
    fx_end();
    TEST_DONE();
}
