#include "engine.h"
#include "../../src/web/sw_push.h"
#include "../scratch.h"
#include "../test.h"
#include "sandbox.h"
#if defined(__APPLE__)
#define SANDBOXES true
#else
#define SANDBOXES false
#endif
#include "authn.h"
#include "server.h"
#include <stdlib.h>

static const char worker[] =
    "oninstall = () => skipWaiting(); onactivate = e => e.waitUntil(clients.claim());\n"
    "onpush = e => { if (e.data && e.data.text() == 'quiet') return; e.waitUntil((async () => { "
    "let j = ''; try { j = e.data.json().a } catch {} const t = e.data ? [e.data.text(), "
    "e.data.bytes().length, e.data.arrayBuffer().byteLength, (await e.data.blob().text()).length, "
    "j].join() : 'nothing'; await registration.showNotification(t); for (const c of await "
    "clients.matchAll()) c.postMessage(t) })()) };\n"
    "onmessage = async e => { const m = registration.pushManager; const s = await "
    "m.getSubscription(); e.source.postMessage([await m.permissionState(), s && s.endpoint, new "
    "PushEvent('x', { data: 'made' }).data.text(), new PushEvent('x').data].join()) };\n";

static const char home[] =
    "<title>push</title><script>\n"
    "const B = s => new TextEncoder().encode(s), cat = (...a) => new Uint8Array(a.flatMap(x => "
    "[...new Uint8Array(x)]));\n"
    "const kdf = async (salt, key, info, n) => crypto.subtle.deriveBits({ name: 'HKDF', hash: "
    "'SHA-256', salt, info }, await crypto.subtle.importKey('raw', key, 'HKDF', false, "
    "['deriveBits']), n * 8);\n"
    "async function send(s, text, bad) { const ua = s.getKey('p256dh'), ec = { name: 'ECDH', "
    "namedCurve: 'P-256' }; const k = await crypto.subtle.generateKey(ec, true, ['deriveBits']); "
    "const mine = await crypto.subtle.exportKey('raw', k.publicKey); const z = await "
    "crypto.subtle.deriveBits({ name: 'ECDH', public: await crypto.subtle.importKey('raw', ua, ec, "
    "true, []) }, k.privateKey, 256); const salt = crypto.getRandomValues(new Uint8Array(16)); "
    "const ikm = await kdf(s.getKey('auth'), z, cat(B('WebPush: info\\0'), ua, mine), 32); const "
    "key = await kdf(salt, ikm, B('Content-Encoding: aes128gcm\\0'), 16), iv = await kdf(salt, "
    "ikm, B('Content-Encoding: nonce\\0'), 12); const c = await crypto.subtle.encrypt({ name: "
    "'AES-GCM', iv }, await crypto.subtle.importKey('raw', key, 'AES-GCM', false, ['encrypt']), "
    "cat(B(text), [2])); const body = cat(salt, [0, 0, Math.max(16, (text.length >> 8) + 1), 0, "
    "65], mine, c); if (bad) body[90] ^= "
    "1; return post(s, body) }\n"
    "const post = async (s, body) => (await fetch(s.endpoint, { method: 'POST', headers: { TTL: "
    "60, 'Content-Encoding': 'aes128gcm' }, body })).status;\n"
    "const heard = () => new Promise(r => navigator.serviceWorker.onmessage = e => r(e.data));\n"
    "const reg = async () => { await navigator.serviceWorker.register('/sw.js'); return "
    "navigator.serviceWorker.ready };</script>";

static Route routes[] = {
    {"/", "text/html", home, 0, 0, NULL, 0},
    {"/sw.js", "text/javascript", worker, 0, 0, NULL, 0},
    {.path = NULL},
};

static struct {
    int fd, port, opened, listening;
    char topics[400], query[400], agent[300], head[2000];
    int posts, ids;
    bool deaf;
    pthread_mutex_t mu;
} svc = {.listening = -1, .mu = PTHREAD_MUTEX_INITIALIZER};

static char kept[1 << 16];
static char filed[8192];
static size_t filed_n;

/**
 * Read a request with its body.
 * @param fd (int)
 * @param b (Buf*)
 * @return (Str) the body
 */
static Str request(int fd, Buf* b) {
    char part[4096];
    for (ptrdiff_t n; (n = os_recv(fd, part, sizeof part)) > 0;) {
        buf_put(b, part, (size_t)n);
        ptrdiff_t end = str_find(buf_str(b), S("\r\n\r\n"));
        ptrdiff_t len = str_find(buf_str(b), S("\r\nContent-Length: "));
        if (end < 0)
            continue;
        size_t want = len < 0 ? 0 : (size_t)atoi(b->p + len + 18);
        if (b->n >= (size_t)end + 4 + want)
            return str_sub(buf_str(b), (size_t)end + 4, b->n);
    }
    return S("");
}

/**
 * Put a message on the wire, and keep it.
 * @param topic (Str)
 * @param body (Str)
 * @return (void)
 */
static void publish(Str topic, Str body) {
    Buf line = {0}, text = {0};
    if (body.n > 4096 && body.n <= sizeof filed) {
        memcpy(filed, body.p, body.n);
        filed_n = body.n;
        buf_printf(&line,
                   "{\"id\":\"m%d\",\"time\":%d,\"event\":\"message\",\"topic\":\"" STR_FMT
                   "\",\"message\":\"You received a file\",\"attachment\":{\"name\":\"a.bin\","
                   "\"url\":\"http://127.0.0.1:%d/file/a.bin\"}}\n",
                   ++svc.ids, 1700000000 + svc.ids, STR_ARG(topic), svc.port);
        snprintf(kept + strlen(kept), sizeof kept - strlen(kept), STR_FMT, STR_ARG(buf_str(&line)));
        if (svc.listening >= 0)
            os_send(svc.listening, line.p, line.n);
        buf_free(&line);
        return;
    }
    base64url_put(body, &text);
    for (size_t i = 0; i < text.n; i++)
        text.p[i] = (char)(text.p[i] == '-' ? '+' : text.p[i] == '_' ? '/' : text.p[i]);
    while (text.n % 4)
        buf_putc(&text, '=');
    buf_printf(&line,
               "{\"id\":\"m%d\",\"time\":%d,\"event\":\"message\",\"topic\":\"" STR_FMT
               "\",\"message\":\"" STR_FMT "\"%s}\n",
               ++svc.ids, 1700000000 + svc.ids, STR_ARG(topic),
               STR_ARG(body.n ? buf_str(&text) : S("triggered")),
               body.n ? ",\"encoding\":\"base64\"" : "");
    snprintf(kept + strlen(kept), sizeof kept - strlen(kept), STR_FMT, STR_ARG(buf_str(&line)));
    if (svc.listening >= 0)
        os_send(svc.listening, line.p, line.n);
    buf_free(&line);
    buf_free(&text);
}

/**
 * Answer one request: a post is passed on to who listens, a GET listens.
 * @param arg (void*) the socket
 * @return (void*)
 */
static void* svc_conn(void* arg) {
    int fd   = (int)(intptr_t)arg;
    Buf b    = {0};
    Str body = request(fd, &b);
    buf_putc(&b, 0);
    static const char ok[] = "HTTP/1.1 200 OK\r\nAccess-Control-Allow-Origin: *\r\n"
                             "Access-Control-Allow-Headers: ttl, content-encoding\r\n"
                             "Content-Length: 0\r\nConnection: close\r\n\r\n";
    pthread_mutex_lock(&svc.mu);
    bool get = b.n > 5 && !strncmp(b.p, "GET /", 5);
    if (b.n > 10 && !strncmp(b.p, "GET /file/", 10)) {
        char head[200];
        const int n = snprintf(
            head, sizeof head,
            "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", filed_n);
        os_send(fd, head, (size_t)n);
        os_send(fd, filed, filed_n);
        os_sock_close(fd);
    } else if (get && !svc.deaf) {
        snprintf(svc.head, sizeof svc.head, "%s", b.p);
        sscanf(b.p, "GET /%399[^/]/json?%399[^ ]", svc.topics, svc.query);
        static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\n"
                                   "Connection: close\r\n\r\n{\"id\":\"o\",\"time\":1700000000,"
                                   "\"event\":\"open\",\"topic\":\"x\"}\n";
        if (svc.listening >= 0)
            os_sock_close(svc.listening);
        svc.listening = fd;
        svc.opened++;
        os_send(fd, head, sizeof head - 1);
        if (strstr(svc.query, "since="))
            os_send(fd, kept, strlen(kept));
    } else {
        if (b.n > 6 && !strncmp(b.p, "POST /", 6)) {
            char topic[80] = "";
            sscanf(b.p, "POST /%79[^? ]", topic);
            svc.posts++;
            publish(str_c(topic), body);
        }
        os_send(fd, ok, sizeof ok - 1);
        os_sock_close(fd);
    }
    pthread_mutex_unlock(&svc.mu);
    buf_free(&b);
    return NULL;
}

/**
 * Accept connections for the service.
 * @param arg (void*)
 * @return (void*)
 */
static void* svc_main(void* arg) {
    for (int c; (c = os_accept(svc.fd)) >= 0;) {
        pthread_t t;
        pthread_create(&t, NULL, svc_conn, (void*)(intptr_t)c);
        pthread_detach(t);
    }
    return arg;
}

/**
 * Start the service on a free port.
 * @return (void)
 */
static void svc_start(void) {
    OsAddr a = {.ip = {127, 0, 0, 1}};
    pthread_t t;
    svc.fd = os_listen(&a);
    CHECK(svc.fd >= 0);
    svc.port = a.port;
    pthread_create(&t, NULL, svc_main, NULL);
    pthread_detach(t);
}

static Browser* b;
static PermState shows, pushes;
static int notices, asked;
static char title[200];
static bool told;

/**
 * PageHost.permission and ServiceHooks.permission.
 * @param ud (void*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
static PermState permission(void* ud, Str origin, Permission what) {
    return what == PERM_NOTIFY ? shows : what == PERM_PUSH ? pushes : PERM_BLOCK;
}

/**
 * PageHost.ask: count, and leave it open.
 * @param ud (void*)
 * @param a (const PageAsk*)
 * @return (bool)
 */
static bool ask(void* ud, const PageAsk* a) {
    asked = (int)a->what;
    return false;
}

/**
 * ServiceHooks.notify: note the title.
 * @param ud (void*)
 * @param n (const WebNotice*)
 * @return (bool)
 */
static bool notify(void* ud, const WebNotice* n) {
    notices++;
    snprintf(title, sizeof title, STR_FMT, STR_ARG(n->title));
    return true;
}

/**
 * PageHost.console: print it when a check has failed.
 * @param ud (void*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
static void say(void* ud, int level, Str text, Str file, int line) {
    if (told)
        fprintf(stderr, "  console: " STR_FMT "\n", STR_ARG(text));
}

static bool apart_now;

/**
 * Have pages live in processes of their own from the next browser on.
 * @param self (const char*) the path of this program: the one for the processes is above the tests
 * @return (bool) false: there is none on this system
 */
static bool go_apart(const char* self) {
    char path[700];
    snprintf(path, sizeof path, "%s", self);
    char* end = strstr(path, "tests/");
    if (!end || !SANDBOXES)
        return false;
    snprintf(end, sizeof path - (size_t)(end - path), "browser-child");
    sandbox_set_program(path);
    return apart_now = true;
}

/**
 * Start a browser.
 * @param dir (const char*) the profile, or NULL
 * @return (void)
 */
static void start(const char* dir) {
    static char at[64];
    snprintf(at, sizeof at, "http://127.0.0.1:%d", svc.port);
    b = browser_new(&(BrowserConfig){
        .profile_dir = dir, .insecure_test_mode = true, .apart = !dir, .push_service = at});
    browser_set_service_hooks(b, &(ServiceHooks){.permission = permission, .notify = notify});
    browser_use_processes(b, apart_now);
}

/**
 * Open the page of the site.
 * @param path (const char*)
 * @return (Page*)
 */
static Page* open_tab(const char* path) {
    char url[100];
    Page* p =
        page_new(b, &(PageHost){.console = say, .permission = permission, .ask = ask}, 800, 600, 1);
    snprintf(url, sizeof url, "http://localhost:%d%s", srv_port, path);
    page_navigate(p, str_c(url));
    CHECK(page_run(p, 8000));
    return p;
}

/**
 * Run an async function body and compare what it returns, as text.
 * @param p (Page*)
 * @param line (int)
 * @param body (const char*)
 * @param want (const char*) NULL: anything
 * @return (void)
 */
static void gives(Page* p, int line, const char* body, const char* want) {
    Buf run = {0}, got = {0};
    static int turn;
    turn++;
    buf_printf(&run,
               "window.out%d = undefined; (async () => { %s })().then(v => out%d = String(v), e => "
               "out%d = e.name); 0",
               turn, body, turn, turn);
    page_eval(p, buf_str(&run), &got);
    f64 end = now_ms() + 15000;
    do {
        page_step(p, 20);
        os_sleep(1);
        run.n = got.n = 0;
        buf_printf(&run, "window.out%d === undefined ? '...' : out%d", turn, turn);
        page_eval(p, buf_str(&run), &got);
    } while (str_eq(buf_str(&got), S("...")) && now_ms() < end);
    bool same = !want || str_eq(buf_str(&got), str_c(want));
    CHECK(same);
    if (!same)
        fprintf(stderr, "  line %d: got '" STR_FMT "', want '%s'\n", line, STR_ARG(buf_str(&got)),
                want);
    buf_free(&run);
    buf_free(&got);
}

#define GIVES(p, body, want) gives(p, __LINE__, body, want)

/**
 * Let the service workers go on without a page until so many notifications have been shown.
 * @param n (int)
 * @param ms (f64) the longest wait
 * @return (void)
 */
static void until(int n, f64 ms) {
    for (f64 end = now_ms() + ms; notices < n && now_ms() < end; os_sleep(1))
        browser_service_step(b);
}

/**
 * Decode base64url; the caller frees it.
 * @param s (const char*)
 * @return (Buf)
 */
static Buf un64(const char* s) {
    Buf out = {0};
    CHECK(base64url_get(str_c(s), &out));
    return out;
}

/**
 * The example of RFC 8291, and every one of its bytes changed.
 * @return (void)
 */
static void example(void) {
    Buf body = un64("DGv6ra1nlYgDCS1FRnbzlwAAEABBBP4z9KsN6nGRTbVYI_c7VJSPQTBtkgcy27mlmlMoZIIgDll6e3"
                    "vCYLocInmYWAmS6TlzAC8wEqKK6PBru3jl7A_yl95bQpu6cVPTpK4Mqgkf1CXztLVBSt2Ks3oZwbuw"
                    "XPXLWyouBWLVWGNWQexSgSxsj_Qulcy4a-fN");
    Buf secret = un64("q1dXpw3UpT5VOmu_cf_v6ih07Aems3njxI-JWgLcM94");
    Buf point  = un64("BCVxsr7N_eNgVRqvHtD0zTZsEc6-VV-JvLexhqUzORcxaOzi6-AYWXvTBHm4bjyPjs7Vd8pZGH6S"
                      "RpkNtoIAiw4");
    Buf auth = un64("BTBZMqHH6r4Tts7J_aSIgg"), out = {0};
    SwKeys k = {0};
    CHECK(secret.n == PUSH_SECRET && point.n == PUSH_POINT && auth.n == PUSH_AUTH);
    memcpy(k.secret, secret.p, PUSH_SECRET);
    memcpy(k.point, point.p, PUSH_POINT);
    memcpy(k.auth, auth.p, PUSH_AUTH);
    CHECK(sw_push_open(&k, buf_str(&body), &out));
    CHECK_STR(buf_str(&out), S("When I grow up, I want to be a watermelon"));
    out.n = 0;
    for (size_t i = 0; i < body.n; i++) {
        body.p[i] ^= 4;
        CHECK(!sw_push_open(&k, buf_str(&body), &out) || (i >= 16 && i < 20));
        body.p[i] ^= 4;
        CHECK(!sw_push_open(&k, str_n(body.p, i), &out));
    }
    CHECK(!sw_push_app_ok(S("abc")) && sw_push_app_ok(buf_str(&point)));
    point.p[64] ^= 1;
    CHECK(!sw_push_app_ok(buf_str(&point)));
    buf_free(&body);
    buf_free(&secret);
    buf_free(&point);
    buf_free(&auth);
    buf_free(&out);
}

/**
 * Lines of the service, whole and damaged.
 * @return (void)
 */
static void lines(void) {
    static const char good[] =
        " {\"id\":\"a1\",\"time\":1735689600,\"event\":\"message\",\"x\":{\"id\":\"no\",\"y\":[1,"
        "{\"z\":\"}\\\"\"}]},\"topic\":\"up1\",\"message\":\"a\\\"b\", \"encoding\" :1}";
    SwPushLine l;
    CHECK(sw_push_line(str_c(good), &l) && l.time == 1735689600);
    CHECK_STR(l.event, S("message"));
    CHECK(sw_push_line(S("{\"id\":\"a1\",\"time\":1735689600,\"event\":\"message\",\"x\":{\"id\":"
                         "\"no\",\"y\":[1,{\"z\":\"}\\\"\"}]},\"topic\":\"up1\",\"message\":"
                         "\"a\\\"b\"}\r"),
                       &l));
    CHECK_STR(l.id, S("a1"));
    CHECK_STR(l.topic, S("up1"));
    CHECK_STR(l.message, S("a\\\"b"));
    CHECK(l.time == 1735689600 && !l.encoding.n);
    CHECK(!sw_push_line(S(""), &l) && !sw_push_line(S("{"), &l) && !sw_push_line(S("[1]"), &l));
    CHECK(!sw_push_line(S("{\"a\":1}x"), &l) && !sw_push_line(S("{\"a\":\"\\"), &l));
    srand(7);
    for (int i = 0; i < 200000; i++) {
        size_t n = sizeof good - 1;
        char* s  = xmalloc(n);
        memcpy(s, good, n);
        for (int k = rand() % 6; k >= 0; k--)
            s[(size_t)rand() % n] = "{}[]\",:\\ 19ax"[rand() % 13];
        n = (size_t)rand() % (n + 1);
        s = xrealloc(s, MAX(n, 1u));
        sw_push_line(str_n(s, n), &l);
        CHECK(!l.id.p || (l.id.p > s && l.id.p + l.id.n < s + n));
        free(s);
    }
}

#define SUB "const r = await reg(), s = await r.pushManager.subscribe({ userVisibleOnly: true }); "

/**
 * What a page may ask, and what it gets.
 * @param dir (const char*) the profile
 * @return (void)
 */
static void subscribing(const char* dir) {
    start(dir);
    Page* p = open_tab("/");
    GIVES(p, SUB, "NotAllowedError");
    CHECK(asked == (int)(PERM_BIT(PERM_NOTIFY) | PERM_BIT(PERM_PUSH)) && !svc.opened);
    GIVES(p,
          "return (await (await reg()).pushManager.permissionState()) + (await "
          "navigator.permissions.query({ name: 'push' })).state",
          "promptprompt");
    shows = PERM_ALLOW;
    GIVES(p, SUB, "NotAllowedError");
    CHECK(!svc.opened);
    pushes = PERM_ALLOW;
    GIVES(p,
          "return (await reg()).pushManager.subscribe({ applicationServerKey: new "
          "Uint8Array(65) })",
          "InvalidAccessError");
    GIVES(p, "return (await reg()).pushManager.subscribe({ applicationServerKey: '*' })",
          "InvalidCharacterError");
    GIVES(p, "return (await reg()).pushManager.getSubscription()", "null");
    CHECK(!svc.opened);
    GIVES(p,
          SUB "window.s = s; const j = s.toJSON(), k = await r.pushManager.subscribe({ "
              "userVisibleOnly: true }); return [j.keys.p256dh.length, j.keys.auth.length, "
              "s.getKey('p256dh').byteLength, new URL(s.endpoint).pathname.length, "
              "s.options.userVisibleOnly, s.options.applicationServerKey, k.endpoint == "
              "s.endpoint, (await r.pushManager.getSubscription()).endpoint == s.endpoint, "
              "PushManager.supportedContentEncodings].join()",
          "87,22,65,15,true,,true,true,aes128gcm");
    for (f64 end = now_ms() + 5000; !svc.opened && now_ms() < end;)
        page_step(p, 5);
    CHECK(svc.opened == 1);
    CHECK(!strstr(svc.head, "Cookie") && !strstr(svc.head, "Referer") &&
          !strstr(svc.head, "localhost"));
    GIVES(p,
          "return (await reg()).pushManager.subscribe({ applicationServerKey: s.getKey("
          "'p256dh') })",
          "InvalidStateError");
    GIVES(p, "const h = heard(); await send(s, '{\"a\":7}'); return h", "{\"a\":7},7,7,7,7");
    GIVES(p, "const h = heard(); await post(s, new Uint8Array); return h", "nothing");
    GIVES(p, "const h = heard(); await send(s, 'damaged', true); await send(s, ''); return h",
          ",0,0,0,");
    CHECK(notices == 3);
    GIVES(p,
          "const h = heard(); await send(s, 'x'.repeat(5000)); const got = await h; return "
          "got.split(',')[0].length + ' ' + got.split(',')[0].slice(-3)",
          "5000 xxx");
    notices--;
    svc.posts--;
    GIVES(p,
          "const h = heard(); (await reg()).active.postMessage(1); return (await h).replace("
          "s.endpoint, 'E')",
          "granted,E,made,");
    page_free(p);
}

/**
 * Messages without a page, also those that came while the browser was not there; and how it ends.
 * @param dir (const char*) the profile
 * @return (void)
 */
static void alone(const char* dir) {
    Page* p = open_tab("/");
    GIVES(p,
          "const s = await (await reg()).pushManager.getSubscription(); setTimeout(() => "
          "send(s, 'later'), 300); return 1",
          "1");
    until(4, 300);
    for (f64 end = now_ms() + 5000; svc.posts < 5 && now_ms() < end; os_sleep(1))
        page_step(p, 5);
    page_free(p);
    until(4, 5000);
    CHECK_STR(str_c(title), S("later,5,5,5,"));
    browser_free(b);
    pthread_mutex_lock(&svc.mu);
    char again[2000];
    char* last = strrchr(kept, '{');
    snprintf(again, sizeof again, "%s", last);
    char* id = strstr(again, "\"id\":\"m") + 7;
    *id      = 'n';
    snprintf(kept + strlen(kept), sizeof kept - strlen(kept), "%s", again);
    pthread_mutex_unlock(&svc.mu);
    int opened = svc.opened;
    start(dir);
    until(5, 8000);
    CHECK(svc.opened == opened + 1 && strstr(svc.query, "since="));
    until(6, 500);
    CHECK(notices == 5);
    os_sock_close(svc.listening);
    svc.listening = -1;
    for (f64 end = now_ms() + 6000; svc.opened < opened + 2 && now_ms() < end; os_sleep(1))
        browser_service_step(b);
    CHECK(svc.opened == opened + 2);
}

/**
 * How a subscription ends: by the site, by a no of the user, by silence, with the site's data, and
 * what a private window gets.
 * @param dir (const char*) the profile
 * @return (void)
 */
static void ends(const char* dir) {
    char pushed[700];
    snprintf(pushed, sizeof pushed, "%s/pushed", dir);
    Page* p = open_tab("/");
    CHECK(os_exists(pushed));
    GIVES(p,
          SUB "return [await s.unsubscribe(), await s.unsubscribe(), await "
              "r.pushManager.getSubscription()].join()",
          "true,false,");
    CHECK(!os_exists(pushed));
    GIVES(p, SUB "window.s = s; return 1", "1");
    pushes = PERM_BLOCK;
    browser_service_permits(b);
    CHECK(!os_exists(pushed));
    GIVES(p,
          "return [await (await reg()).pushManager.getSubscription(), await (await "
          "reg()).pushManager.permissionState()].join()",
          ",denied");
    pushes = PERM_ALLOW;
    GIVES(p, "window.old = window.s; " SUB "window.s = s; return s.endpoint != old.endpoint",
          "true");
    svc.deaf = true;
    page_free(p);
    svc.deaf = false;
    p        = open_tab("/");
    web_site_data(browser_runtime(b), browser_net(b), S("localhost"), true);
    CHECK(!os_exists(pushed));
    page_free(p);
    browser_free(b);

    start(NULL);
    int opened = svc.opened;
    p          = open_tab("/");
    GIVES(p, SUB, "AbortError");
    CHECK(svc.opened == opened);
    page_free(p);
    browser_free(b);
}

/**
 * Test push messages.
 * @param argc (int)
 * @param argv (char**) an argument: print what the console gets
 * @return (int)
 */
int main(int argc, char** argv) {
    ScratchPath dir;
    told = argc > 1;
    CHECK(scratch_new(dir, "push_"));
    example();
    lines();
    srv_start(routes);
    svc_start();
    do {
        shows = pushes = PERM_ASK;
        asked = notices = svc.opened = svc.posts = 0;
        kept[0]                                  = 0;
        subscribing(dir);
        alone(dir);
        ends(dir);
        CHECK(file_remove_all(dir));
    } while (!apart_now && go_apart(argv[0]) && scratch_new(dir, "push_"));
    TEST_DONE();
}
