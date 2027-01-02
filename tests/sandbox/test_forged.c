#include "children.h"
#include "engine.h"
#include "../../src/engine/far.h"
#include "../engine/server.h"
#include "../test.h"
#include <unistd.h>

static const Route routes[] = {{"/", "text/html", "<p>text", 0, 0, NULL, 0},
                               {"/ok", "text/plain", "ok", 0, 0, NULL, 0},
                               {"/endless", "text/plain", "@endless", 0, 0, NULL, 0},
                               {.path = NULL}};

static _Atomic bool seen_forged, seen_delete, seen_ok;
static int opened, saved, cursor, launched;
static char menu_link[128], menu_image[128];

/**
 * Note what has reached the server.
 * @param head (const char*) of a request
 * @return (void)
 */
static void seen(const char* head) {
    seen_forged = seen_forged || strstr(head, "X-Forged");
    seen_delete = seen_delete || strstr(head, "DELETE /");
    seen_ok     = seen_ok || strstr(head, " /ok");
}

/**
 * Ask for an address of another site, as no page is able to.
 * @param c (IpcChannel*)
 * @param number (u32) of the page
 * @param id (u64)
 * @param tab (Str) the origin of the page
 * @param origin (Str) that it says it has
 * @param method (Str)
 * @param path (const char*)
 * @param mode (u32)
 * @return (void)
 */
static void ask(IpcChannel* c, u32 number, u64 id, Str tab, Str origin, Str method,
                const char* path, u32 mode) {
    char url[128];
    const char* port = tab.p + tab.n - 1;
    while (port[-1] != ':')
        port--;
    snprintf(url, sizeof url, "http://b.localhost:%s%s", port, path);
    ipc_send(c, FM_FETCH, number,
             &(FmFetch){.id       = id,
                        .url      = str_c(url),
                        .origin   = origin,
                        .method   = method,
                        .mode     = mode,
                        .cred     = CRED_INCLUDE,
                        .priority = 1000,
                        .top      = tab});
}

/**
 * Claim again and again to have read bytes of an answer, and read none.
 * @param c (IpcChannel*)
 * @param number (u32) of the page
 * @return (void)
 */
static void claim(IpcChannel* c, u32 number) {
    usleep(500000);
    while (ipc_send(c, FM_READ, number, &(FmRead){.id = 1, .n = 32 << 10}))
        usleep(500);
}

/**
 * Say what a renderer says that was taken over, by the path of the document it gets.
 * @param c (IpcChannel*)
 * @param number (u32) of the page
 * @param m (const FmStart*)
 * @return (void)
 */
static void forge(IpcChannel* c, u32 number, const FmStart* m) {
    char tab[64];
    const Str url = m->url;
    size_t n      = url.n;
    while (url.p[n - 1] != '/')
        n--;
    snprintf(tab, sizeof tab, STR_FMT, STR_ARG(str_sub(url, 0, n - 1)));
    char bad[128];
    snprintf(bad, sizeof bad, "%s/\r\nX-Forged: 1", tab);
    const Str path = str_sub(url, n, url.n);
    if (str_eq(path, S("?origin")))
        ask(c, number, 1, str_c(tab), str_c(bad), S("GET"), "/ok", MODE_CORS);
    else if (str_eq(path, S("?socket")))
        ipc_send(c, FM_SOCKET, 0,
                 &(FmSocket){.id     = 1,
                             .what   = NET_SOCKET_OPEN,
                             .url    = S("ws://b.localhost:1/"),
                             .origin = str_c(bad),
                             .top    = str_c(tab)});
    else if (str_eq(path, S("?delete")))
        ask(c, number, 1, str_c(tab), str_c(tab), S("DELETE"), "/ok", MODE_NO_CORS);
    else if (str_eq(path, S("?plain")))
        ask(c, number, 1, str_c(tab), str_c(tab), S("GET"), "/ok", MODE_CORS);
    else if (str_eq(path, S("?flood"))) {
        snprintf(bad, sizeof bad, "%s/endless", tab);
        ipc_send(c, FM_FETCH, number,
                 &(FmFetch){.id       = 1,
                            .url      = str_c(bad),
                            .origin   = str_c(tab),
                            .method   = S("GET"),
                            .mode     = MODE_CORS,
                            .priority = 1000,
                            .top      = str_c(tab)});
        claim(c, number);
    } else if (str_eq(path, S("?saves")))
        for (int i = 0; i < 100; i++)
            ipc_send(c, FM_TELL, number,
                     &(FmAsk){.what = FAR_SAVE, .doc = m->doc, .a = S("f"), .b = S("data:,x")});
    else if (str_eq(path, S("?cursor")))
        ipc_send(c, FM_STATE, number, &(FmState){.doc = m->doc, .cursor = 200});
}

/**
 * Be a renderer that was taken over: forge on a start, and on a click of the user.
 * @param c (IpcChannel*)
 * @return (void)
 */
static void taken_over(IpcChannel* c) {
    IpcIncoming in;
    u32 doc = 0;
    while (ipc_recv(c, &in, -1) == IPC_GOT) {
        if (in.id == FM_START) {
            doc = ((const FmStart*)in.body)->doc;
            forge(c, in.serial, in.body);
        }
        if (in.id != FM_MOUSE || ((const FmMouse*)in.body)->what != FAR_DOWN)
            continue;
        for (int i = 0; i < 100; i++)
            ipc_send(c, FM_TELL, in.serial,
                     &(FmAsk){.what = FAR_OPEN, .doc = doc, .a = S("http://a.localhost/")});
        for (int i = 0; i < 100; i++)
            ipc_send(c, FM_TELL, in.serial,
                     &(FmAsk){.what = FAR_OUTSIDE, .doc = doc, .a = S("mailto:a@b.example")});
        ipc_send(c, FM_CONTEXT, in.serial,
                 &(FmContext){.link = S("file:///etc/passwd"), .image = S("about:settings")});
    }
}

/**
 * PageHost.open.
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param front (bool)
 * @return (Page*)
 */
static Page* h_open(void* ud, Str url, Str target, bool front) {
    UNUSED(ud);
    UNUSED(url);
    UNUSED(target);
    UNUSED(front);
    opened++;
    return NULL;
}

/**
 * PageHost.download_from.
 * @param ud (void*)
 * @param url (Str)
 * @param name (Str)
 * @param origin (Str)
 * @param top (Str)
 * @return (void)
 */
static void h_save(void* ud, Str url, Str name, Str origin, Str top) {
    UNUSED(ud);
    UNUSED(url);
    UNUSED(name);
    UNUSED(origin);
    UNUSED(top);
    saved++;
}

/**
 * PageHost.outside.
 * @param ud (void*)
 * @param by (Str)
 * @param url (Str)
 * @return (void)
 */
static void h_outside(void* ud, Str by, Str url) {
    UNUSED(ud);
    UNUSED(by);
    UNUSED(url);
    launched++;
}

/**
 * PageHost.cursor.
 * @param ud (void*)
 * @param css (int)
 * @return (void)
 */
static void h_cursor(void* ud, int css) {
    UNUSED(ud);
    cursor = MAX(cursor, css);
}

/**
 * PageHost.context_menu.
 * @param ud (void*)
 * @param ci (const ContextInfo*)
 * @return (void)
 */
static void h_context(void* ud, const ContextInfo* ci) {
    UNUSED(ud);
    snprintf(menu_link, sizeof menu_link, STR_FMT, STR_ARG(ci->link));
    snprintf(menu_image, sizeof menu_image, STR_FMT, STR_ARG(ci->image));
}

static const PageHost host = {.open          = h_open,
                              .download_from = h_save,
                              .cursor        = h_cursor,
                              .context_menu  = h_context,
                              .outside       = h_outside};

/**
 * Give a page some time.
 * @param p (Page*)
 * @param ms (int)
 * @return (void)
 */
static void run_for(Page* p, int ms) {
    for (const f64 end = now_ms() + ms; now_ms() < end; usleep(500))
        page_step(p, 2);
}

/**
 * Load a document whose renderer forges something, and click on it if asked.
 * @param what (const char*) the query
 * @param click (bool)
 * @return (void)
 */
static void with(const char* what, bool click) {
    char url[64];
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_use_processes(b, true);
    Page* p = page_new(b, &host, 100, 100, 1);
    snprintf(url, sizeof url, "http://a.localhost:%d/?%s", srv_port, what);
    page_navigate(p, str_c(url));
    run_for(p, 1500);
    if (click && page_is_far(p)) {
        page_mouse_button(p, &(MouseInfo){.x = 5, .y = 5}, true);
        run_for(p, 1000);
    }
    page_free(p);
    browser_free(b);
}

/**
 * What a renderer makes up must not reach a server, nor the host beyond what a page can do.
 * @return (void)
 */
static void test_forged(void) {
    with("plain", false);
    CHECK(seen_ok);
    seen_ok = false;
    with("origin", false);
    CHECK(!seen_forged);
    with("socket", false);
    with("delete", false);
    CHECK(!seen_delete);
    with("flood", false);
    CHECK(srv_poured < 40 << 20);
    with("saves", false);
    CHECK(saved > 0 && saved <= 20);
    with("cursor", false);
    CHECK(cursor <= CUR_ZOOM_OUT);
    with("click", true);
    CHECK(opened > 0 && opened <= 20);
    CHECK(!menu_link[0] && !menu_image[0]);
    CHECK(launched == 1);
}

/**
 * Be the child, or test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const SbWork works[] = {{SB_RENDERER_JIT, &renderer_page_protocol, taken_over, NULL}};
    if (argc == 2 && !strncmp(argv[1], "--sandbox", 9))
        return sandbox_child_main(argc, argv, works, ARRAY_LEN(works));
    srv_seen = seen;
    srv_start(routes);
    CHECK(use_own_copy(argv[0]));
    log_level = LOG_ERROR;
    test_forged();
    sandbox_cool();
    TEST_DONE();
}
