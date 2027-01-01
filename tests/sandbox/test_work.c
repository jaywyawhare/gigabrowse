#include "children.h"
#include "js.h"
#include "net.h"
#include "../test.h"
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct Job {
    Str text, store;
} Job;

typedef struct Result {
    bool ok;
    u32 status;
    Str text;
} Result;

enum { MSG_JOB, MSG_RESULT, TEXT_MOST = 64 << 10 };

static const IpcMessage messages[] = {
    IPC_MESSAGE(Job, IPC_BROKER, IPC_STR(Job, text, TEXT_MOST), IPC_STR(Job, store, 4096)),
    IPC_MESSAGE(Result, IPC_CHILD, IPC_NUM(Result, ok, 1), IPC_NUM(Result, status, 999),
                IPC_BLOB(Result, text, TEXT_MOST)),
};
static const IpcProtocol protocol = {"work", messages, ARRAY_LEN(messages)};

/**
 * Have the engine read the time zone of this machine, which it keeps.
 * @return (void)
 */
static void before_scripts(void) {
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    js_eval(cx, S("new Date(0).getHours()"), S("before"), 1, JS_EVAL_SCRIPT);
    js_context_free(cx);
    js_runtime_free(rt);
}

/**
 * A thread that ends at once.
 * @param arg (void*)
 * @return (void*)
 */
static void* brief(void* arg) { return arg; }

/**
 * Run the scripts that come, all in one realm; "thread" starts one and lets it end.
 * @param c (IpcChannel*)
 * @return (void)
 */
static void run_scripts(IpcChannel* c) {
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    IpcIncoming in;
    while (ipc_recv(c, &in, -1) == IPC_GOT) {
        const Job* j = in.body;
        if (str_eq(j->text, S("thread")) && os_thread(brief, NULL, 0)) {
            usleep(200000);
            ipc_send(c, MSG_RESULT, 0, &(Result){.ok = true, .text = S("started")});
            continue;
        }
        Arena a       = {0};
        JSValue v     = js_eval(cx, j->text, S("test"), 1, JS_EVAL_SCRIPT);
        const bool ok = !js_is_exception(v);
        const Str out = js_to_str(cx, ok ? v : js_take_exception(cx), &a);
        ipc_send(c, MSG_RESULT, 0, &(Result){.ok = ok, .text = str_sub(out, 0, TEXT_MOST)});
        arena_free(&a);
    }
    js_context_free(cx);
    js_runtime_free(rt);
}

typedef struct Load {
    Buf body;
    int status;
    bool done, ok;
} Load;

/**
 * Note the status of a response.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) { ((Load*)ud)->status = r->raw_status; }

/**
 * Keep the beginning of the body.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void on_data(void* ud, Str s) {
    Load* l = ud;
    buf_puts(&l->body, str_sub(s, 0, TEXT_MOST - MIN(l->body.n, (size_t)TEXT_MOST)));
}

/**
 * Note the end, and why when it is not a good one.
 * @param ud (void*)
 * @param error (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* error) {
    Load* l = ud;
    l->done = true;
    l->ok   = !error;
    if (error)
        buf_puts(&l->body, str_c(error));
}

/**
 * Load the addresses that come; an empty one is the wish to put everything on disk.
 * @param c (IpcChannel*)
 * @return (void)
 */
static void run_network(IpcChannel* c) {
    Net* n = NULL;
    IpcIncoming in;
    while (ipc_recv(c, &in, -1) == IPC_GOT) {
        const Job* j = in.body;
        Load l       = {0};
        if (!j->text.n) {
            net_free(n);
            n = NULL;
            ipc_send(c, MSG_RESULT, 0, &(Result){.ok = true});
            continue;
        }
        if (!n) {
            char* dir = str_dupz(j->store);
            net_proxy_start(S("direct"), S(""));
            n = net_new(&(NetConfig){.profile_dir = dir, .cache_bytes = 1 << 20});
            free(dir);
        }
        net_fetch(
            n,
            &(NetFetch){.method = S("GET"),
                        .url    = j->text,
                        .mode   = MODE_NAVIGATE,
                        .cred   = CRED_INCLUDE,
                        .dest   = S("document")},
            &(NetCallbacks){.ud = &l, .headers = on_headers, .data = on_data, .done = on_done});
        while (!l.done) {
            struct pollfd p = {.fd = net_fd(n), .events = POLLIN};
            poll(&p, 1, 1000);
            net_poll(n);
        }
        Url u;
        if (url_parse(j->text, NULL, &u)) {
            net_keep_site(n, &u);
            url_free(&u);
        }
        ipc_send(c, MSG_RESULT, 0,
                 &(Result){.ok = l.ok, .status = (u32)l.status, .text = buf_str(&l.body)});
        buf_free(&l.body);
    }
    net_free(n);
}

/**
 * Give a child something to do and wait for what comes of it, "?" when it does not answer.
 * @param p (SbProcess*)
 * @param text (Str)
 * @param store (Str)
 * @param status (u32*)
 * @param out (Buf*)
 * @return (Str)
 */
static Str work(SbProcess* p, Str text, Str store, u32* status, Buf* out) {
    IpcIncoming in;
    out->n = 0;
    if (!ipc_send(sandbox_channel(p), MSG_JOB, 0, &(Job){text, store}) ||
        ipc_recv(sandbox_channel(p), &in, 30000) != IPC_GOT)
        return S("?");
    const Result* r = in.body;
    *status         = r->status;
    buf_puts(out, r->ok ? S("") : S("error: "));
    buf_puts(out, r->text);
    return buf_str(out);
}

/**
 * Start a child of this program that is ready for work.
 * @param kind (SbKind)
 * @param store (Str)
 * @return (SbProcess*)
 */
static SbProcess* start(SbKind kind, Str store) {
    SbProcess* p = sandbox_start(kind, store);
    if (!p || !sandbox_ready(p, SANDBOX_START_MS)) {
        sandbox_end(p);
        return NULL;
    }
    ipc_set_protocol(sandbox_channel(p), &protocol);
    return p;
}

/**
 * Run scripts in renderers.
 * @return (void)
 */
static void test_scripts(void) {
    static const char* const rows[][2] = {
        {"thread", "started"},
        {"1 + 2 * 3", "7"},
        {"var a = []; for (let i = 0; i < 300000; i++) a.push({i}); a.length", "300000"},
        {"a.reduce((s, o) => s + o.i, 0)", "44999850000"},
        {"/(\\p{L}+) (?<w>\\w+)/u.exec('gr\u00FC\u00DFe world').groups.w", "world"},
        {"new Date(0).toISOString()", "1970-01-01T00:00:00.000Z"},
        {"(1234.5).toLocaleString('de')", "1.234,5"},
        {"function f() { f() } f()", "error: RangeError: Maximum call stack size exceeded"},
        {"typeof new Date(0).getHours()", "number"},
        {"typeof process + typeof require", "undefinedundefined"}};
    SbProcess* p = start(SB_RENDERER, S(""));
    Buf b        = {0};
    u32 status;
    CHECK(p);
    for (size_t i = 0; p && i < ARRAY_LEN(rows); i++)
        CHECK_STR(work(p, str_c(rows[i][0]), S(""), &status, &b), str_c(rows[i][1]));
    sandbox_end(p);
    buf_free(&b);
}

/**
 * A renderer sees the time zone named by TZ.
 * @return (void)
 */
static void test_zone(void) {
    SbProcess* p;
    Buf b = {0};
    u32 status;
    setenv("TZ", "UTC", 1);
    p = start(SB_RENDERER_JIT, S(""));
    CHECK(p);
    CHECK_STR(
        work(p, S("new Intl.DateTimeFormat('en').resolvedOptions().timeZone"), S(""), &status, &b),
        S("UTC"));
    sandbox_end(p);
    buf_free(&b);
}

/**
 * WebAssembly in a renderer that may compile and in one that may not: a bad memory access, which
 * is a signal in compiled code, and a module that is large enough for several threads.
 * @param kind (SbKind)
 * @return (void)
 */
static void test_wasm(SbKind kind) {
    static const char* const rows[][2] = {
        {"var make = b => new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([0, 97, "
         "115, 109, 1, 0, 0, 0, ...b]))).exports, e = make([1, 6, 1, 96, 1, 127, 1, 127, 3, 2, 1, "
         "0, 5, 3, 1, 0, 1, 7, 5, 1, 1, 108, 0, 0, 10, 9, 1, 7, 0, 32, 0, 40, 2, 0, 11]); e.l(8)",
         "0"},
        {"try { e.l(65533) } catch (x) { x.message }", "memory access out of bounds"},
        {"try { e.l(-1) } catch (x) { x.message }", "memory access out of bounds"},
        {"var n = 300, leb = v => [v & 127 | 128, v >> 7 & 127 | 128, v >> 14], f = [...leb(405), "
         "0, 32, 0]; for (let i = 0; i < 133; i++) f.push(65, 1, 106); f.push(11, 1); f.pop(); "
         "f[0] = 403 & 127 | 128; f[1] = 403 >> 7 & 127 | 128; e = make([1, 6, 1, 96, 1, 127, 1, "
         "127, 3, ...leb(n + 2), ...leb(n).slice(0, 2).map((v, i) => i ? v & 127 : v), "
         "...Array(n).fill(0), 7, 5, 1, 1, 108, 0, 0, 10, ...leb(n * 406 + 2), 172, 2, "
         "...Array(n).fill(f).flat()]); e.l(5)",
         "138"}};
    SbProcess* p = start(kind, S(""));
    Buf b        = {0};
    u32 status;
    CHECK(p);
    for (size_t i = 0; p && i < ARRAY_LEN(rows); i++)
        CHECK_STR(work(p, str_c(rows[i][0]), S(""), &status, &b), str_c(rows[i][1]));
    sandbox_end(p);
    buf_free(&b);
}

/**
 * Answer every connection with what the browser sent as its cookie, and set one.
 * @param arg (void*)
 * @return (void*)
 */
static void* serve(void* arg) {
    const int listener = *(const int*)arg;
    for (int s; (s = accept(listener, NULL, NULL)) >= 0; close(s)) {
        char in[4096], out[512];
        const ssize_t n = read(s, in, sizeof in - 1);
        in[MAX(n, 0)]   = 0;
        const char* had = strstr(in, "a=1") ? "again" : "first";
        const int len   = snprintf(out, sizeof out,
                                   "HTTP/1.1 200 OK\r\nSet-Cookie: a=1; Max-Age=1000\r\n"
                                   "Content-Length: 5\r\nConnection: close\r\n\r\n%s",
                                   had);
        if (write(s, out, (size_t)len) != len)
            break;
    }
    return NULL;
}

/**
 * Load from a server here, with a cookie that outlives the process.
 * @param store (Str)
 * @return (void)
 */
static void test_network(Str store) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n          = sizeof a;
    int s                = socket(AF_INET, SOCK_STREAM, 0);
    pthread_t t;
    char url[64];
    Buf b = {0};
    u32 status;
    CHECK(!bind(s, (struct sockaddr*)&a, sizeof a) && !listen(s, 8) &&
          !getsockname(s, (struct sockaddr*)&a, &n) && !pthread_create(&t, NULL, serve, &s));
    snprintf(url, sizeof url, "http://localhost:%d/", ntohs(a.sin_port));
    for (int i = 0; i < 2; i++) {
        SbProcess* p = start(SB_NETWORK, store);
        CHECK(p);
        if (!p)
            continue;
        CHECK_STR(work(p, str_c(url), store, &status, &b), i ? S("again") : S("first"));
        CHECK(status == 200);
        CHECK_STR(work(p, str_c(url), store, &status, &b), S("again"));
        CHECK(str_starts(work(p, S("file:///etc/passwd"), store, &status, &b), S("error: ")));
        CHECK_STR(work(p, S(""), store, &status, &b), S(""));
        sandbox_end(p);
    }
    buf_free(&b);
}

/**
 * Load addresses given by hand and print how that went.
 * @param urls (char**)
 * @param n (int)
 * @param store (Str)
 * @return (int)
 */
static int load(char** urls, int n, Str store) {
    SbProcess* p = start(SB_NETWORK, store);
    Buf b        = {0};
    u32 status   = 0;
    for (int i = 0; p && i < n; i++) {
        const Str s = work(p, str_c(urls[i]), store, &status, &b);
        printf("%u, %zu bytes: " STR_FMT "\n", status, s.n, STR_ARG(str_sub(s, 0, 60)));
    }
    buf_free(&b);
    sandbox_end(p);
    return !p;
}

/**
 * Be the child, or test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbWork works[] = {{SB_RENDERER, &protocol, run_scripts, before_scripts},
                                   {SB_RENDERER_JIT, &protocol, run_scripts, before_scripts},
                                   {SB_NETWORK, &protocol, run_network, NULL}};
    if (argc == 2 && !strncmp(argv[1], "--sandbox", 9))
        return sandbox_child_main(argc, argv, works, ARRAY_LEN(works));
    char line[2100], folder[] = "/tmp/test_work.XXXXXX", store[PATH_MAX];
    CHECK(use_own_copy(argv[0]));
    CHECK(mkdtemp(folder) && realpath(folder, store));
    if (argc > 1)
        return load(argv + 1, argc - 1, str_c(store));
    test_scripts();
    test_zone();
    test_wasm(SB_RENDERER);
    test_wasm(SB_RENDERER_JIT);
    test_network(str_c(store));
    snprintf(line, sizeof line, "rm -r \"%s\"", store);
    CHECK(system(line) == 0);
    TEST_DONE();
}
