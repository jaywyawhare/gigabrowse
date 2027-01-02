#pragma clang diagnostic ignored "-Wunused-function"
#ifdef __APPLE__
#include <math.h>
#include "../../src/shell/cocoa.c"
#include "hidden.h"
#else
#include "../../src/shell/plat_null.c"
#include "hidden_null.h"
#endif
#include "../../src/shell/pages_priv.h"
#include "../../src/shell/trouble.h"
#include "../engine/server.h"
#include "../scratch.h"
#include "../test.h"
#include <stdatomic.h>

#define DAY 864e5

/**
 * Check the cause that is named for an error over https in a working network.
 * @param error (const char*)
 * @param plain (bool) the site answers over http
 * @param want (Cause)
 * @return (void)
 */
static void means(const char* error, bool plain, Cause want) {
    Findings f = {.up = true, .secure = true, .name = NAME_FOUND, .plain = plain, .now = 10 * DAY};
    snprintf(f.error, sizeof f.error, "%s", error);
    CHECK(trouble_cause(&f) == want);
}

/**
 * Every cause is told from the others.
 * @return (void)
 */
static void causes(void) {
    means("connect: connection refused", false, CAUSE_REFUSED);
    means("connect: connection refused", true, CAUSE_PLAIN_ONLY);
    means("timeout: could not connect", false, CAUSE_SILENT);
    means("connect: address unreachable", false, CAUSE_SILENT);
    means("timeout: name lookup", false, CAUSE_NAME_SERVER);
    means("dns: name server did not answer", false, CAUSE_NAME_SERVER);
    means("proxy: it did not answer in time", false, CAUSE_PROXY);
    means("connect: the proxy could not reach the server", false, CAUSE_PROXY_LOST);
    means("dns: the encrypted name server did not answer", false, CAUSE_NAME_SERVER);
    means("dns: host not found", false, CAUSE_NO_NAME);
    means("tls: certificate not trusted: certificate has expired", false, CAUSE_CERT_TIME);
    means("tls: certificate not trusted: hostname mismatch", true, CAUSE_CERT_NAME);
    means("tls: certificate not trusted: self-signed certificate", false, CAUSE_CERT_UNKNOWN);
    means("tls: handshake failed: wrong version number", false, CAUSE_NO_CIPHER);
    means("tls: handshake failed", true, CAUSE_PLAIN_ONLY);
    means("http: connection closed by the server", false, CAUSE_OTHER);
    Findings f = {.now = 10 * DAY, .secure = true};
    CHECK(trouble_cause(&f) == CAUSE_OFFLINE);
    f.inside = true;
    CHECK(trouble_cause(&f) == CAUSE_OTHER);
    f.up   = true;
    f.name = NAME_NOWHERE;
    CHECK(trouble_cause(&f) == CAUSE_FILTER);
    f.answered = true;
    CHECK(trouble_cause(&f) == CAUSE_FINE);
    f = (Findings){.up = true, .secure = true, .plain = true, .now = 10 * DAY, .theirs = 13 * DAY};
    strcpy(f.error, "tls: certificate not trusted: certificate is not yet valid");
    CHECK(trouble_cause(&f) == CAUSE_CLOCK);
    f.theirs = 10.1 * DAY;
    CHECK(trouble_cause(&f) == CAUSE_CERT_TIME);
    f.theirs = 0;
    f.built  = 11 * DAY;
    CHECK(trouble_cause(&f) == CAUSE_CLOCK);
    strcpy(f.away, "login.hotel.example");
    strcpy(f.error, "tls: certificate not trusted: hostname mismatch");
    CHECK(trouble_cause(&f) == CAUSE_AWAY);
}

/**
 * Check what is behind an address.
 * @param url (const char*)
 * @param want (const char*) or NULL
 * @return (void)
 */
static void behind(const char* url, const char* want) {
    Buf out       = {0};
    const bool is = trouble_beyond(str_c(url), false, &out);
    CHECK(is == (want != NULL));
    CHECK_STR(buf_str(&out), str_c(want));
    buf_free(&out);
}

/**
 * The page behind an ad is read out of its address; other addresses are left alone.
 * @return (void)
 */
static void ads(void) {
    behind("https://ad.doubleclick.net/ddm/clk/1;2;3?https://shop.example/a?b=1&c=2",
           "https://shop.example/a?b=1&c=2");
    behind("https://www.googleadservices.com/pagead/aclk?sa=L&adurl=https%3A%2F%2Fshop.example"
           "%2Fx%3Fgclid%3D1%26size%3D2",
           "https://shop.example/x?size=2");
    behind("https://ad.doubleclick.net/r?u=https%253A%252F%252Fshop.example%252Fy",
           "https://shop.example/y");
    behind("https://ad.doubleclick.net/go/https%3A%2F%2Fshop.example%2Fz",
           "https://shop.example/z");
    behind("https://ad.doubleclick.net/r?u=https%3A%2F%2Fclick.adnxs.com%2F%3Ft%3Dhttps%253A%252F"
           "%252Fshop.example%252Fw",
           "https://shop.example/w");
    behind("https://ad.doubleclick.net/r?id=5", NULL);
    behind("https://ad.doubleclick.net/r?u=javascript:alert(1)", NULL);
    behind("https://ad.doubleclick.net/r?u=https%3A%2F%2Fbank.example%40evil.example%2F", NULL);
    behind("https://ad.doubleclick.net/r?u=https%3A%2F%2Fg.doubleclick.net%2F", NULL);
    behind("https://shop.example/login?next=https%3A%2F%2Fother.example%2F", NULL);
    behind("nonsense", NULL);
    Buf out = {0};
    CHECK(trouble_beyond(S("https://pop.example/?u=https%3A%2F%2Fshop.example%2F"), true, &out));
    CHECK_STR(buf_str(&out), S("https://shop.example/"));
    out.n = 0;
    for (int i = 0; i < 2000; i++)
        buf_puts(&out, S("https://ad.doubleclick.net/?u="));
    Buf none = {0};
    trouble_beyond(buf_str(&out), true, &none);
    buf_free(&none);
    buf_free(&out);
}

/**
 * Wait until a tab has loaded a page and shows, or no longer shows, a text.
 * @param t (Tab*)
 * @param words (const char*)
 * @return (bool)
 */
static bool says(Tab* t, const char* words) {
    const f64 end = now_ms() + 20000;
    Buf out       = {0};
    bool is       = false;
    while (!is && now_ms() < end) {
        hid_run(20);
        if (!t->page || t->loading || t->pending)
            continue;
        out.n = 0;
        page_eval(t->page, S("document.body.textContent"), &out);
        is = str_find(buf_str(&out), str_c(words)) >= 0;
    }
    if (!is)
        printf("no \"%s\" in: " STR_FMT "\n", words, STR_ARG(buf_str(&out)));
    buf_free(&out);
    return is;
}

/**
 * Press the link of the error page that has a label.
 * @param t (Tab*)
 * @param label (const char*)
 * @return (void)
 */
static void press(Tab* t, const char* label) {
    Document* d = page_document(t->page);
    Element* e  = NULL;
    for (Node* n = &d->n; n && !e; n = node_next(n, &d->n))
        if (el_is(n, T_a) && n->first && is_text(n->first) &&
            str_eq(buf_str(&as_text(n->first)->data), str_c(label)))
            e = (Element*)n;
    CHECK(e != NULL);
    if (e)
        page_activate(t->page, e, NULL);
}

static atomic_int g_heads;
static atomic_int g_wrong;

/**
 * Server: look at what the checks ask for.
 * @param head (const char*)
 * @return (void)
 */
static void look_at(const char* head) {
    if (strncmp(head, "HEAD ", 5))
        return;
    atomic_fetch_add(&g_heads, 1);
    if (strncmp(head, "HEAD / ", 7) || strstr(head, "Cookie:") || strstr(head, "Referer:"))
        atomic_fetch_add(&g_wrong, 1);
}

/**
 * The button finds the cause, and asks nobody before it is pressed.
 * @return (void)
 */
static void pages(void) {
    static char go[80];
    static Route routes[] = {
        {"/good", "text/html", "<title>Good</title>fine", 0, 0, "Set-Cookie: a=b\r\n", 0},
        {"/go", "text/html", "", 0, 302, go, 0},
        {"/", "text/html", "home", 0, 0, NULL, 0},
        {0}};
    OsAddr none = {.ip = {127, 0, 0, 1}};
    const int s = os_listen(&none);
    os_sock_close(s);
    srv_start(routes);
    srv_seen = look_at;
    char good[80], closed[80], url[80];
    snprintf(good, sizeof good, "http://localhost:%d/good", srv_port);
    snprintf(closed, sizeof closed, "http://127.0.0.1:%d/x", none.port);
    snprintf(go, sizeof go, "Location: %s\r\n", closed);
    app_open_initial((Str[]){str_c(closed)}, 1);
    Win* w = app.wins.p[0];
    Tab* t = win_tab(w);
    CHECK(says(t, "Connection refused"));
    press(t, "Find the Cause");
    CHECK(says(t, "No web server runs there"));
    press(t, "Check Again");
    CHECK(says(t, "No web server runs there"));
    snprintf(url, sizeof url, "http://localhost:%d/go", srv_port);
    win_navigate(w, str_c(url));
    CHECK(says(t, "leads on to 127.0.0.1"));
    atomic_store(&srv_down, true);
    snprintf(url, sizeof url, "https://localhost:%d/good", srv_port);
    win_navigate(w, str_c(url));
    CHECK(says(t, "No secure connection") && atomic_load(&g_heads) == 0);
    press(t, "Find the Cause");
    CHECK(says(t, "The encryption of the site does not work"));
    atomic_store(&srv_down, false);
    win_navigate(w, str_c(good));
    CHECK(says(t, "fine"));
    atomic_store(&srv_down, true);
    page_reload(t->page, true);
    CHECK(says(t, "Find the Cause"));
    atomic_store(&srv_down, false);
    CHECK(atomic_load(&g_heads) == 0);
    press(t, "Find the Cause");
    CHECK(says(t, "The site answers now"));
    CHECK(atomic_load(&g_heads) == 1 && atomic_load(&g_wrong) == 0);
    CHECK(!trouble_follow(t, S("about:trouble?other")));
    win_navigate(w, str_c(closed));
    CHECK(says(t, "Find the Cause"));
    press(t, "Find the Cause");
    win_navigate(w, str_c(good));
    CHECK(says(t, "fine") && !trouble_follow(t, S("about:trouble?check")));
}

/**
 * Test that a name server out of reach can be set aside for a network's sign-in, when asked.
 * @return (void)
 */
static void sign_in(void) {
    Win* w = app.wins.p[0];
    Tab* t = win_tab(w);
    snprintf(app.prof.set.dns, sizeof app.prof.set.dns, "https://127.0.0.1:1/dns-query");
    dns_apply();
    win_navigate(w, S("http://portal.invalid/"));
    CHECK(says(t, "the network can then read which sites you open"));
    CHECK(!app.dns_until);
    press(t, "Sign In to This Network");
    CHECK(says(t, "Server not found"));
    CHECK(app.dns_until > now_ms());
    CHECK(dns_turn(app.dns_until) == INFINITY && !app.dns_until);
    app.prof.set.dns[0] = 0;
    dns_apply();
}

#ifdef __APPLE__
static atomic_int g_unknown;

/**
 * Answer in the place of the system.
 * @param tls (bool)
 * @param host (const char*)
 * @param out (OsProxy*)
 * @return (void)
 */
void os_proxy(bool tls, const char* host, OsProxy* out) {
    const int how = atomic_load(&g_unknown);
    *out          = (OsProxy){.script = how > 0, .pending = how == 2};
}

/**
 * Tell of a change, in the same way.
 * @return (u32)
 */
u32 os_proxy_round(void) { return (u32)atomic_load(&g_unknown); }

/**
 * Test that an unknown proxy stops everything until the user goes without.
 * @return (void)
 */
static void unknown_proxy(void) {
    Win* w = app.wins.p[0];
    Tab* t = win_tab(w);
    atomic_store(&g_unknown, true);
    win_navigate(w, S("about:settings#proxy"));
    CHECK(says(t, "so it connects to no site"));
    CHECK(!trouble_follow(t, S("about:trouble?direct")) && !app.prof.set.proxy[0]);
    win_navigate(w, S("http://nobody.invalid/"));
    CHECK(says(t, "The proxy of your system is not known"));
    CHECK(!app.prof.set.proxy[0]);
    press(t, "Connect Without a Proxy");
    CHECK(says(t, "Server not found"));
    CHECK_STR(str_c(app.prof.set.proxy), S("direct"));
    win_navigate(w, S("about:settings#proxy"));
    CHECK(says(t, "whatever your system says"));
    atomic_store(&g_unknown, 0);
}

/**
 * Test that a page waits while the system is finding out its proxy.
 * @return (void)
 */
static void pending_proxy(void) {
    Win* w = app.wins.p[0];
    Tab* t = win_tab(w);
    proxy_choose(&app.prof.set, 0, S(""));
    proxies_apply();
    atomic_store(&g_unknown, 2);
    page_reload(t->page, true);
    CHECK(says(t, "asking your system whether it has a proxy"));
    for (int known = 1; known >= 0; known--) {
        atomic_store(&g_unknown, 2);
        win_navigate(w, S("http://nobody.invalid/"));
        const f64 end = now_ms() + 400;
        while (now_ms() < end)
            hid_run(20);
        CHECK(t->loading);
        atomic_store(&g_unknown, known);
        CHECK(says(t, known ? "The proxy of your system is not known" : "Server not found"));
    }
}
#endif

/**
 * Run all checks.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    bool busy;
    causes();
    if (!scratch_new(dir, "cbtrouble"))
        return 1;
    CHECK(app_init(dir, false, &busy));
    ads();
    hid_start();
    pages();
    sign_in();
#ifdef __APPLE__
    unknown_proxy();
    pending_proxy();
#endif
    hid_stop();
    app_free();
    scratch_free(dir);
    TEST_DONE();
}
