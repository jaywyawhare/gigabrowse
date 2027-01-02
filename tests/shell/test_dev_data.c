#include "../../src/shell/inspect.h"
#include "ext_app.h"
#include "sandbox.h"

#include <dirent.h>

enum { SLOW_MS = 400 };

#define MARK "quokka"

static const char page[] =
    "<!doctype html><title>t</title><style>body{margin:0}</style><p id=p>text of the page\n"
    "<script src=/app.js></script>\n<iframe src=/frame></iframe>";

static const char script[] =
    "function ask(u){ return fetch(u).then(r=>r.text()); }\n"
    "function burn(ms){ let s = 0; const t = performance.now();\n"
    "  while (performance.now() - t < ms) for (let i = 0; i < 1000; i++) s += Math.sqrt(i);\n"
    "  return s; }\n"
    "class Leaky { constructor(i){ this.i = i; } }\nvar kept = [];\n"
    "localStorage.a = 'one'; sessionStorage.b = 'two'; document.cookie = 'c=three; path=/';\n"
    "const o = indexedDB.open('base', 3);\n"
    "o.onupgradeneeded = () => { const s = o.result.createObjectStore('things', {keyPath:'id'});\n"
    "  s.createIndex('by', 'name'); };\n"
    "o.onsuccess = () => { const t = o.result.transaction('things', 'readwrite');\n"
    "  for (let i = 0; i < 120; i++) t.objectStore('things').put({id:i, name:'n' + i});\n"
    "  t.oncomplete = async () => { const c = await caches.open('files');\n"
    "    await c.put('/x', new Response('cached text', {headers:{'X-Kind':'test'}}));\n"
    "    document.title = 'ready'; }; };\n";

static const Route routes[] = {
    {"/", "text/html", page, 0, 0, "Set-Cookie: secret=s3; HttpOnly; Path=/\r\n", 0},
    {"/app.js", "text/javascript", script, 0, 0, NULL, 0},
    {"/frame", "text/html", "<!doctype html>in a frame", 0, 0, NULL, 0},
    {"/data", "text/plain", "some data", 0, 0, NULL, 0},
    {0}};

static Win* g_w;
static Inspect* g_v;

/**
 * Wait until something is so.
 * @param is (bool (*)(void))
 * @param ms (f64)
 * @return (bool)
 */
static bool until(bool (*is)(void), f64 ms) {
    const f64 end = now_ms() + ms;
    while (!is())
        if (now_ms() > end)
            return false;
        else
            rest(4);
    return true;
}

/**
 * Find a request by a part of its address.
 * @param part (const char*)
 * @return (IReq*) the last one, or NULL
 */
static IReq* req(const char* part) {
    for (size_t i = g_v->reqs.n; i-- > 0;)
        if (strstr(g_v->reqs.p[i]->url, part))
            return g_v->reqs.p[i];
    return NULL;
}

/**
 * Tell whether a list has a line with a text in it.
 * @param l (const IList*)
 * @param part (const char*)
 * @return (int) its place, or -1
 */
static int line_with(const IList* l, const char* part) {
    for (size_t i = 0; i < l->rows.n; i++) {
        Buf b = {0};
        for (int k = 0; k < l->rows.p[i].nruns; k++)
            buf_puts(&b, l->rows.p[i].run[k].s);
        buf_puts(&b, S(" | "));
        buf_puts(&b, l->rows.p[i].end);
        const bool is = str_find(buf_str(&b), str_c(part)) >= 0;
        buf_free(&b);
        if (is)
            return (int)i;
    }
    return -1;
}

/**
 * Print a list, for a check that failed.
 * @param l (const IList*)
 * @return (void)
 */
static void print_list(const IList* l) {
    for (size_t i = 0; i < l->rows.n && i < 60; i++) {
        for (int k = 0; k < l->rows.p[i].nruns; k++)
            fprintf(stderr, STR_FMT, STR_ARG(l->rows.p[i].run[k].s));
        fprintf(stderr, "  | " STR_FMT "\n", STR_ARG(l->rows.p[i].end));
    }
}

/**
 * Check that a list has a line, and wait for it.
 * @param l (const IList*)
 * @param part (const char*)
 * @param line (int)
 * @return (int) its place
 */
static int want_at(const IList* l, const char* part, int line) {
    const f64 end = now_ms() + 5000;
    while (line_with(l, part) < 0 && now_ms() < end)
        rest(20);
    if (line_with(l, part) < 0) {
        fprintf(stderr, "line %d: no \"%s\" in:\n", line, part);
        print_list(l);
    }
    CHECK(line_with(l, part) >= 0);
    return MAX(line_with(l, part), 0);
}

#define WANT(l, part) want_at(l, part, __LINE__)

/**
 * Tell whether the object count shows the 5000 Leaky objects just made.
 * @return (bool)
 */
static bool leak_grew(void) {
    const int at = line_with(&g_v->left, "Leaky");
    if (at < 0 || at > 3)
        return false;
    const Str e = g_v->left.rows.p[at].end;
    for (size_t i = 0; i < e.n; i++) {
        if (e.p[i] < '0' || e.p[i] > '9')
            continue;
        long n = 0;
        while (i < e.n && e.p[i] >= '0' && e.p[i] <= '9')
            n = n * 10 + e.p[i++] - '0';
        if (n >= 5000)
            return true;
    }
    return false;
}

/**
 * Press a line of a list, as a click or a double click does.
 * @param l (IList*)
 * @param part (const char*)
 * @param clicks (int)
 * @return (void)
 */
static void press_line(IList* l, const char* part, int clicks) {
    const int i = want_at(l, part, 0);
    inspect_panel(g_v->pane)->row(g_w, g_v, l->rows.p[i], ION_TEXT, clicks);
    rest(20);
}

/**
 * Press a button of the panel in front.
 * @param name (const char*)
 * @param line (int)
 * @return (void)
 */
static void tool_at(const char* name, int line) {
    ITool all[ITOOLS_MAX];
    const int n = inspect_panel(g_v->pane)->tools(g_v, all);
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].name, name)) {
            inspect_panel(g_v->pane)->act(g_w, g_v, all[i].id);
            g_v->stale = true;
            rest(20);
            return;
        }
    fprintf(stderr, "line %d: no button \"%s\"\n", line, name);
    CHECK(false);
}

#define TOOL(name) tool_at(name, __LINE__)

/**
 * Enter a text into the edit field.
 * @param text (const char*)
 * @return (void)
 */
static void enter_text(const char* text) {
    CHECK(g_v->field == IF_EDIT);
    field_set(&g_v->edit, str_c(text), false);
    inspect_edit(g_w, S("insertNewline"));
    rest(20);
}

/**
 * Tell whether the page has written all it stores.
 * @return (bool)
 */
static bool is_ready(void) { return front()->title && !strcmp(front()->title, "ready"); }

/**
 * Tell whether the page says that it is about to be left.
 * @return (bool)
 */
static bool is_old(void) { return front()->title && !strcmp(front()->title, "old"); }

/**
 * Tell whether the long script of the page is over.
 * @return (bool)
 */
static bool is_burned(void) { return front()->title && !strcmp(front()->title, "burned"); }

/**
 * Tell whether the answer to the last request for /data is there.
 * @return (bool)
 */
static bool data_there(void) {
    const IReq* r = req("/data");
    return r && r->ended > 0;
}

/**
 * Run a script in the page through the console.
 * @param js (const char*)
 * @return (void)
 */
static void in_page(const char* js) {
    inspect_ask(g_v, "Runtime.evaluate", "{'expression':%z}", js);
}

/**
 * Check what a script in the page gives.
 * @param js (const char*)
 * @param want (const char*)
 * @param line (int)
 * @return (void)
 */
static void gives_at(const char* js, const char* want, int line) {
    const Json* r = inspect_ask(g_v, "Runtime.evaluate",
                                "{'expression':%z,'returnByValue':true,'awaitPromise':true}", js);
    const Str got = json_text(json_get(r, "result"), "value");
    if (!str_eq(got, str_c(want)))
        fprintf(stderr, "line %d: %s\n", line, js);
    CHECK_STR(got, str_c(want));
}

#define GIVES(js, want) gives_at(js, want, __LINE__)

/**
 * Take the title from the page that a reload is about to leave, so that is_ready waits for the
 * next.
 * @return (void)
 */
static void leave_ready(void) {
    in_page("document.title = 'old'");
    CHECK(until(is_old, 60000));
}

/**
 * Requests: who asked, blocked ones, a slow line, and what is taken along.
 * @return (void)
 */
static void requests(void) {
    inspect_pane(g_v, INSPECT_NETWORK);
    rest(20);
    CHECK(until(is_ready, 60000));
    const IReq* js = req("/app.js");
    CHECK(js && js->who && strstr(js->who, ":2") && strstr(js->stack, "HTML: "));
    in_page("ask('/data?token=abc&x=1')");
    CHECK(until(data_there, 60000));
    const IReq* r = req("/data");
    if (!r)
        return;
    CHECK(r->who && strstr(r->who, "app.js:1") && strstr(r->stack, "ask: "));
    CHECK(r->status == 200 && r->size == 9);
    CHECK(strstr(r->sent, "secret=s3") != NULL);
    Buf b = {0};
    inspect_put_curl(r, false, &b);
    CHECK(str_find(buf_str(&b), S("s3")) < 0 && str_find(buf_str(&b), S("abc")) < 0);
    CHECK(str_find(buf_str(&b), S("x=1")) > 0 && str_find(buf_str(&b), S("ookie")) < 0);
    b.n = 0;
    inspect_put_curl(r, true, &b);
    CHECK(str_find(buf_str(&b), S("secret=s3")) > 0 && str_find(buf_str(&b), S("token=abc")) > 0);
    for (int all = 0; all < 2; all++) {
        Arena a = {0};
        b.n     = 0;
        inspect_put_har(g_v->reqs.p, g_v->reqs.n, all, NULL, NULL, &b);
        const Json* l =
            json_get(json_get(json_parse_most(&a, buf_str(&b), 100000), "log"), "entries");
        int n = 0;
        for (const Json* e = l ? l->child : NULL; e; e = e->next)
            n++;
        CHECK(n == (int)g_v->reqs.n);
        CHECK((str_find(buf_str(&b), S("s3")) >= 0) == (all == 1));
        CHECK((str_find(buf_str(&b), S("token=abc")) >= 0) == (all == 1));
        arena_free(&a);
    }
    buf_free(&b);
    inspect_ask(g_v, "Network.setBlockedURLs", "{'urls':['/data']}");
    GIVES("ask('/data?2').then(()=>'got it',()=>'blocked')", "");
    rest(200);
    CHECK(req("/data?2") && req("/data?2")->error &&
          !strcmp(req("/data?2")->error, "Blocked by you"));
    inspect_ask(g_v, "Network.setBlockedURLs", "{'urls':[]}");
    inspect_ask(g_v, "Network.emulateNetworkConditions",
                "{'offline':false,'latency':%d,'downloadThroughput':0,'uploadThroughput':0}",
                SLOW_MS);
    in_page("ask('/data?3')");
    rest(50);
    CHECK(until(data_there, 60000));
    r = req("/data?3");
    CHECK(r && (r->ended - r->began) * 1000 >= SLOW_MS - 20);
    inspect_ask(g_v, "Network.emulateNetworkConditions",
                "{'offline':false,'latency':0,'downloadThroughput':0,'uploadThroughput':0}");
    in_page("ask('/data?4')");
    rest(50);
    CHECK(until(data_there, 60000));
    r = req("/data?4");
    CHECK(r && (r->ended - r->began) * 1000 < SLOW_MS);
}

/**
 * Stores of the site: seen, changed and deleted.
 * @return (void)
 */
static void stores(void) {
    inspect_pane(g_v, INSPECT_STORAGE);
    WANT(&g_v->left, "http://a.localhost");
    press_line(&g_v->left, "Local storage", 1);
    press_line(&g_v->right, "a: one", 2);
    enter_text("uno");
    WANT(&g_v->right, "a: uno");
    GIVES("localStorage.a", "uno");
    TOOL("Add");
    enter_text("new=thing=x");
    WANT(&g_v->right, "new: thing=x");
    GIVES("localStorage.getItem('new')", "thing=x");
    in_page("localStorage.late = 'yes'");
    WANT(&g_v->right, "late: yes");
    press_line(&g_v->right, "late: yes", 1);
    TOOL("Delete");
    GIVES("String(localStorage.late)", "undefined");
    press_line(&g_v->left, "Session storage", 1);
    WANT(&g_v->right, "b: two");
    TOOL("Delete all");
    GIVES("String(sessionStorage.length)", "0");
    press_line(&g_v->left, "Cookies", 1);
    WANT(&g_v->right, "secret: s3");
    press_line(&g_v->right, "c: three", 2);
    enter_text("c=four; Path=/; Max-Age=1000");
    WANT(&g_v->right, "c: four");
    GIVES("document.cookie", "c=four");
    press_line(&g_v->right, "secret: s3", 1);
    TOOL("Delete");
    rest(100);
    CHECK(line_with(&g_v->right, "secret") < 0);
    press_line(&g_v->left, "things", 1);
    WANT(&g_v->right, "name: \"n0\"");
    WANT(&g_v->right, "100 of 120");
    press_line(&g_v->right, "name: \"n0\"", 1);
    TOOL("Delete");
    WANT(&g_v->left, "things | 119");
    TOOL("Delete all");
    WANT(&g_v->left, "things | 0");
    press_line(&g_v->left, "files", 1);
    WANT(&g_v->right, "/x");
    TOOL("Delete all");
    rest(400);
    CHECK(line_with(&g_v->left, "files") < 0);
    GIVES("caches.has('files').then(String)", "false");
    press_line(&g_v->left, "base", 1);
    TOOL("Delete all");
    rest(100);
}

/**
 * A recording has the functions that ran and a long task; counting finds what grows.
 * @return (void)
 */
static void speed(void) {
    inspect_pane(g_v, INSPECT_SPEED);
    rest(20);
    TOOL("Record");
    in_page("burn(150)");
    rest(100);
    TOOL("Stop");
    WANT(&g_v->right, "burn");
    WANT(&g_v->left, "Tasks over 50 ms");
    WANT(&g_v->left, "At ");
    TOOL("Record");
    in_page("const a = 'a'.repeat(1 << 24); for (let i = 0; i < 3; i++) a.lastIndexOf('ab'); "
            "document.title = 'burned'");
    CHECK(until(is_burned, 20000));
    TOOL("Stop");
    WANT(&g_v->left, "At ");
    leave_ready();
    TOOL("Record a reload");
    CHECK(until(is_ready, 60000));
    rest(300);
    TOOL("Stop");
    WANT(&g_v->left, "Largest thing painted (LCP) | ");
    TOOL("Count objects");
    WANT(&g_v->left, "(strings)");
    in_page("for (let i = 0; i < 5000; i++) kept.push(new Leaky(i))");
    TOOL("Count again");
    CHECK(until(leak_grew, 5000));
}

/**
 * What goes to other people has nothing in it that lets somebody in.
 * @return (void)
 */
static void secrets(void) {
    static const struct {
        const char *url, *plain;
    } all[] = {{"https://me:pw@a.example/x?y=1#k", "https://a.example/x?y=1"},
               {"https://a.example/?access_token=q&b=2&sig=9", "https://a.example/?access_token="
                                                               "LEFT-OUT&b=2&sig=LEFT-OUT"},
               {"https://a.example", "https://a.example"},
               {"data:,x", "data:,x"},
               {"", ""}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        Buf b = {0};
        inspect_plain_url(str_c(all[i].url), &b);
        CHECK_STR(buf_str(&b), str_c(all[i].plain));
        buf_free(&b);
    }
    CHECK(inspect_is_secret(S("Set-Cookie")) && inspect_is_secret(S("X-CSRF-Token")));
    CHECK(!inspect_is_secret(S("Accept")) && !inspect_is_secret(S("Content-Type")));
    const IReq r = {.url    = "https://a.example/it's",
                    .method = "POST",
                    .type   = "Fetch",
                    .sent   = "Authorization: Bearer q\nX-A: b'c\n",
                    .posted = "password=1"};
    Buf b        = {0};
    inspect_put_curl(&r, false, &b);
    CHECK(str_find(buf_str(&b), S("Bearer")) < 0 && str_find(buf_str(&b), S("password")) < 0);
    CHECK(str_find(buf_str(&b), S("'https://a.example/it'\\''s'")) > 0);
    buf_free(&b);
}

/**
 * What a page has written does nothing when a command with it is pasted into a terminal: there
 * control characters are keys, whatever quotes are around them.
 * @return (void)
 */
static void pasted(void) {
    static const struct {
        const char *text, *word;
    } all[] = {{"\x03\ntouch /tmp/x\n", "$'\\x03\\x0atouch /tmp/x\\x0a'"},
               {"\x1b[201~", "$'\\x1b[201~'"},
               {"a'b\\c!\r\x7f", "$'a\\x27b\\\\c\\x21\\x0d\\x7f'"},
               {"\xc2\x9b"
                "201~",
                "$'\\xc2\\x9b201~'"},
               {"it's {\"a\":\"\xc3\xa9\"}", "'it'\\''s {\"a\":\"\xc3\xa9\"}'"}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        for (int place = 0; place < 4; place++) {
            Buf head = {0}, b = {0};
            const char* text = all[i].text;
            buf_printf(&head, "x-a: %s", place == 1 ? text : "1");
            if (place == 1 && strchr(text, '\n')) {
                buf_free(&head);
                continue;
            }
            buf_putc(&head, 0);
            const IReq r = {.url    = place == 2 ? (char*)text : "https://a.example/",
                            .method = place == 3 ? (char*)text : "POST",
                            .type   = "Fetch",
                            .sent   = head.p,
                            .posted = place == 0 ? (char*)text : NULL};
            inspect_put_curl(&r, true, &b);
            for (size_t k = 0; k < b.n; k++) {
                const u8 c     = (u8)b.p[k];
                const bool end = c == '\n' && (k + 1 == b.n || b.p[k - 1] == '\\');
                CHECK((c >= 0x20 && c != 0x7f) || end);
            }
            CHECK(str_find(buf_str(&b), S("curl --globoff ")) == 0);
            if (place != 1)
                CHECK(str_find(buf_str(&b), str_c(all[i].word)) > 0);
            buf_free(&head);
            buf_free(&b);
        }
}

/**
 * Count the files below a folder that have the mark of the private window in them.
 * @param dir (const char*)
 * @param files (int*) counts all of them
 * @return (int)
 */
static int marked(const char* dir, int* files) {
    DIR* d  = opendir(dir);
    int sum = 0;
    for (struct dirent* e; d && (e = readdir(d));) {
        char path[1100];
        struct stat st;
        Buf b = {0};
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (lstat(path, &st))
            continue;
        if (S_ISDIR(st.st_mode)) {
            sum += marked(path, files);
        } else if (S_ISREG(st.st_mode) && file_read(path, &b)) {
            const bool is = str_find(buf_str(&b), S(MARK)) >= 0 || strstr(e->d_name, MARK);
            (*files)++;
            sum += is;
            if (is)
                fprintf(stderr, "in %s\n", path);
        }
        buf_free(&b);
    }
    if (d)
        closedir(d);
    return sum;
}

/**
 * What is seen and changed with the tools in a private window leaves nothing on the disk, while
 * the same in a usual window does.
 * @param hidden (bool) in a private one
 * @return (void)
 */
static void leaves(bool hidden) {
    char u[80];
    snprintf(u, sizeof u, "http://%s.localhost:%d/", hidden ? "b" : "c", srv_port);
    if (hidden) {
        private_window(str_c(u));
        app_enter(app_private());
        g_w = app_front();
        win_resize(g_w, 1200, 800, 1);
    } else {
        visit("c.localhost", "/");
        net_keep_site(browser_net(app.b), page_url(front()->page));
    }
    const f64 end = now_ms() + 6000;
    while (now_ms() < end && !(win_tab(g_w)->title && !strcmp(win_tab(g_w)->title, "ready")))
        rest(10);
    inspect_open(g_w, INSPECT_STORAGE);
    g_v = inspect_of(g_w);
    CHECK(g_v != NULL);
    if (!g_v)
        return;
    press_line(&g_v->left, "Local storage", 1);
    TOOL("Add");
    enter_text(MARK "=" MARK);
    WANT(&g_v->right, MARK ": " MARK);
    press_line(&g_v->left, "Cookies", 1);
    TOOL("Add");
    enter_text(MARK "=" MARK "; Path=/; Max-Age=1000");
    WANT(&g_v->right, MARK ": " MARK);
    in_page("ask('/data?" MARK "'); indexedDB.open('" MARK "', 1); caches.open('" MARK "')");
    inspect_pane(g_v, INSPECT_SPEED);
    TOOL("Record");
    in_page("burn(20)");
    TOOL("Stop");
    rest(300);
    inspect_close(g_w);
    if (!hidden) {
        rest(6000);
        return;
    }
    while (app_private() && app.wins.n)
        win_command(vec_last(&app.wins), CMD_CLOSE_WINDOW);
    for (int i = 0; i < 100 && app_private(); i++)
        apps_pump(1);
    CHECK(!app_private() && app_now == app_home());
    rest(300);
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
    secrets();
    pasted();
    sandbox_set_program(path);
    fx_start(routes);
    for (int far = 1; far >= 0; far--) {
        browser_use_processes(app.b, far);
        g_w = app.wins.p[0];
        visit("a.localhost", "/");
        CHECK(page_is_far(front()->page) == far);
        inspect_open(g_w, INSPECT_NETWORK);
        g_v = inspect_of(g_w);
        CHECK(g_v != NULL);
        if (!g_v)
            return 1;
        leave_ready();
        inspect_ask(g_v, "Page.reload", "{}");
        rest(50);
        requests();
        stores();
        speed();
        inspect_close(g_w);
        rest(300);
        CHECK(!dev.on);
        win_open(g_w, S("about:blank"), true, -1);
    }
    int files = 0;
    leaves(true);
    CHECK(marked(fx_dir, &files) == 0 && files > 0);
    g_w = app.wins.p[0];
    leaves(false);
    app_free();
    CHECK(marked(fx_dir, &files) > 0);
    CHECK(scratch_free(fx_dir));
    TEST_DONE();
}
