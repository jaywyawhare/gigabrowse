#pragma clang diagnostic ignored "-Wunused-function"
#ifdef __APPLE__
#include "../../src/shell/cocoa.c"
#include "hidden.h"
#else
#include "../../src/shell/plat_null.c"
#include "hidden_null.h"
#endif
#include "../../src/shell/danger.h"
#include "../../src/shell/release.h"
#include "../engine/server.h"
#include "../scratch.h"
#include "../test.h"
#include <math.h>
#include <stdatomic.h>

static u32 seed = 9;

/**
 * Return a pseudo-random number below n.
 * @param n (u32)
 * @return (u32)
 */
static u32 rnd(u32 n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 9) % n;
}

/**
 * Put the table made of a text in the place of the first list.
 * @param text (const char*)
 * @param kind (DangerKind)
 * @return (size_t) lines that make no sense
 */
static size_t use(const char* text, DangerKind kind) {
    size_t bad;
    danger_use(0, danger_compile(str_c(text), kind, 1, &bad, NULL));
    return bad;
}

/**
 * Check what the guard says about an address; want NULL: nothing.
 * @param url (const char*)
 * @param top (bool)
 * @param want (const char*)
 * @return (void)
 */
static void says(const char* url, bool top, const char* want) {
    Buf why  = {0};
    bool bad = danger_guard(str_c(url), top, &why);
    CHECK(bad == (want != NULL));
    CHECK_STR(buf_str(&why), str_c(want));
    buf_free(&why);
}

/**
 * Check which lines of a list count and which addresses they cover.
 * @return (void)
 */
static void lists(void) {
    size_t bad =
        use("# a comment\n! another\n[Adblock]\r\n\nevil.example\nHTTPS://WWW.Bank.Example/"
            "Login/?a=1&amp;b=2\n||rule.example^$all\n||path.example/kit^\n10.0.0.7\n"
            "http://10.0.0.8:8080/x.exe\ngithub.io\npaypal.com\nbadstranger.github.io\n"
            "www.google.com\nnot a line\nnodot\nxn--bcher-kva.example\n",
            DANGER_PHISHING);
    f64 when;
    CHECK(bad == 2 && danger_size(0, &when) == 8 && when == 1);
    says("https://evil.example/", true, "phishing evil.example");
    says("http://a.b.evil.example:81/x?y", false, "phishing evil.example");
    says("https://evil.example./", true, "phishing evil.example");
    says("https://path.example./kit", true, "phishing path.example/kit");
    says("https://notevil.example/", true, NULL);
    says("https://evil.example.org/", true, NULL);
    says("https://bank.example/", true, NULL);
    says("https://bank.example/login/?a=1&b=2", true, "phishing bank.example/login/?a=1&b=2");
    says("https://www.bank.example/login/?a=1&b=2&c=3", true,
         "phishing bank.example/login/?a=1&b=2");
    says("https://bank.example/login/?a=1&b=23", true, NULL);
    says("https://rule.example/anything", true, "phishing rule.example");
    says("https://path.example/kit/a/b", true, "phishing path.example/kit");
    says("https://path.example/kitten", true, NULL);
    says("http://10.0.0.7/", true, "phishing 10.0.0.7");
    says("http://110.0.0.7/", true, NULL);
    says("http://10.0.0.8:8080/x.exe", true, "phishing 10.0.0.8:8080/x.exe");
    says("http://10.0.0.8/x.exe", true, NULL);
    says("https://paypal.com/", true, NULL);
    says("https://www.google.com/", true, NULL);
    says("https://somebody.github.io/", true, NULL);
    says("https://badstranger.github.io/a", true, "phishing badstranger.github.io");
    says("https://b\xC3\xBC"
         "cher.example/",
         true, "phishing xn--bcher-kva.example");
    says("about:blank", true, NULL);
    says("", true, NULL);
    use("evil.example", DANGER_MALWARE);
    says("https://evil.example/", true, "malware evil.example");
    use("evil.example", DANGER_MIXED);
    says("https://evil.example/", true, "threat evil.example");
    danger_pass(S("evil.example"), true);
    says("https://evil.example/", true, NULL);
    danger_pass(S("evil.example"), false);
    danger_switch(false);
    says("https://evil.example/", true, NULL);
    danger_switch(true);
    says("https://evil.example/", true, "threat evil.example");
    danger_forget();
    says("https://evil.example/", true, NULL);
}

/**
 * Check that a table survives being stored, and that no damaged file does harm.
 * @param dir (const char*)
 * @return (void)
 */
static void files(const char* dir) {
    char path[200];
    size_t bad;
    Buf good = {0}, text = {0};
    snprintf(path, sizeof path, "%s/table", dir);
    for (int i = 0; i < 3000; i++)
        buf_printf(&text, "bad%d.example\n", i);
    DangerTable* t = danger_compile(buf_str(&text), DANGER_MIXED, 5, &bad, NULL);
    size_t n       = danger_count(t);
    CHECK(n == 3000 && danger_store(t, path));
    CHECK(!danger_store(t, "/nowhere/table"));
    danger_free(t);
    t = danger_load(path);
    CHECK(danger_count(t) == n);
    danger_free(t);
    CHECK(file_read(path, &good));
    for (int i = 0; i < 300; i++) {
        Buf b = {0};
        buf_puts(&b, buf_str(&good));
        if (i % 3 == 0)
            b.n = rnd((u32)b.n);
        else if (i % 3 == 1)
            b.p[rnd(48)] ^= (char)(1 + rnd(255));
        else
            b.p[rnd((u32)b.n)] ^= (char)(1 + rnd(255));
        file_write(path, buf_str(&b));
        danger_open(0, path);
        says("https://nothing.example/a/b?c&d", true, NULL);
        buf_free(&b);
    }
    danger_forget();
    for (size_t at = 0; at < 48; at++) {
        good.p[at] ^= 64;
        file_write(path, buf_str(&good));
        CHECK(!danger_load(path));
        good.p[at] ^= 64;
    }
    CHECK(!danger_load("/nowhere/table") && !danger_load(dir));
    Str noise[] = {
        S("\xff\xfe\n\0\0\n||\n||^\n||/^\nhttp://\nhttps://[::1\n%%%\n://\n.\n..\n-.-\n"),
        S("||||||^^^^"), S("\n\n\r\r"), S("http://a.example:99999/")};
    for (size_t i = 0; i < ARRAY_LEN(noise); i++)
        danger_free(danger_compile(noise[i], DANGER_MIXED, 1, &bad, NULL));
    atomic_bool stop = true;
    t                = danger_compile(buf_str(&text), DANGER_MIXED, 1, &bad, &stop);
    CHECK(danger_count(t) == 0);
    danger_free(t);
    os_remove(path);
    buf_free(&good);
    buf_free(&text);
}

/**
 * Check which new lists are taken: a bad download never empties or halves what is there.
 * @return (void)
 */
static void updates(void) {
    size_t bad;
    f64 when;
    Buf text = {0};
    for (int i = 0; i < 100000; i++)
        buf_printf(&text, "bad%d.example\n", i);
    Str all = buf_str(&text), half = str_sub(all, 0, all.n / 3 - all.n / 30);
    f64 t0         = cpu_ms();
    DangerTable* t = danger_compile(all, DANGER_MIXED, wall_ms(), &bad, NULL);
    printf("100,000 lines in %.0f ms of processor time\n", cpu_ms() - t0);
    size_t n = danger_count(t);
    CHECK(n == 100000 && danger_accept(0, t, bad) && danger_size(0, &when) == n);
    CHECK(!danger_accept(0, danger_compile(S(""), DANGER_MIXED, wall_ms(), &bad, NULL), bad));
    CHECK(!danger_accept(
        0, danger_compile(S("<html>\n<p>log in\n</html>\n"), DANGER_MIXED, wall_ms(), &bad, NULL),
        bad));
    t = danger_compile(half, DANGER_MIXED, wall_ms(), &bad, NULL);
    CHECK(danger_count(t) > 30000 && !danger_accept(0, t, bad));
    CHECK(danger_size(0, &when) == n);
    says("https://bad99999.example/", true, "threat bad99999.example");
    const int times = 200000;
    t0              = cpu_ms();
    for (int i = 0; i < times; i++) {
        Buf why = {0};
        danger_guard(S("https://www.some-site.example/a/path/of/three?and=a&query=too"), true,
                     &why);
        buf_free(&why);
    }
    f64 each = (cpu_ms() - t0) * 1000 / times;
    printf("a lookup takes %.2f us of processor time\n", each);
    for (int i = 100000; i < 310000; i++)
        buf_printf(&text, "bad%d.example\n", i);
    CHECK(!danger_accept(0, danger_compile(buf_str(&text), DANGER_MIXED, wall_ms(), &bad, NULL),
                         bad));
    CHECK(danger_size(0, &when) == n);
    all  = str_sub(buf_str(&text), 0, all.n);
    half = str_sub(all, 0, half.n);
    danger_use(0, danger_compile(all, DANGER_MIXED, 1e12, &bad, NULL));
    CHECK(danger_accept(0, danger_compile(half, DANGER_MIXED, wall_ms(), &bad, NULL), 0));
    CHECK(danger_size(0, &when) < n && when > 1.7e12);
    danger_forget();
    char path[300];
    snprintf(path, sizeof path, "%s/danger/threats", app.prof.dir);
    danger_open(0, path);
    says("https://bad7.example/", false, "threat bad7.example");
    danger_forget();
    buf_free(&text);
}

/**
 * Sign two lists of the names bad and worse with a number behind them.
 * @param serial (u64)
 * @param days (int) from now until they are too old
 * @param secret (const u8*)
 * @param out (Buf*) both, empty
 * @return (void)
 */
static void sign_both(u64 serial, int days, const u8* secret, Buf* out) {
    static const char* const names[] = {"threats", "phishing"};
    for (int k = 0; k < 2; k++) {
        Buf text   = {0};
        ListHead h = {.serial = serial, .until = (i64)(wall_ms() / 1e3) + 86400 * days};
        snprintf(h.name, sizeof h.name, "%s", names[k]);
        for (int i = 0; i < 60000; i++)
            buf_printf(&text, "%s%d-%llu.example\n", k ? "worse" : "bad", i,
                       (unsigned long long)serial);
        out[k].n = 0;
        CHECK(list_write(&h, buf_str(&text), secret, &out[k]));
        buf_free(&text);
    }
}

/**
 * Fetch the lists, as the button does.
 * @return (Str) what went wrong
 */
static Str fetch_both(void) {
    bool busy     = true;
    const f64 end = now_ms() + 20000;
    danger_update();
    while (now_ms() < end) {
        app_pump(2);
        os_sleep(2);
        const Str s = danger_state(&busy);
        if (!busy)
            return s;
    }
    CHECK(false);
    return S("");
}

/**
 * Fetch lists that are signed, and such that are not, not by us, old, or in the place of another.
 * @return (void)
 */
static void signed_lists(void) {
    static const u8 secret[32] = {5}, other[32] = {6};
    Buf box[2] = {0};
    static char* bodies[2];
    static Route routes[3] = {{.path = "/lists/threats", .type = "text/plain"},
                              {.path = "/lists/phishing", .type = "text/plain"}};
    f64 when;
    ListHead h;
    Str list;
    const char* why;
    u8 open[32];
    danger_forget();
    CHECK(update_open_key(secret, release_info.key));
    release_info.has_key = true;

    struct {
        u64 serial;
        int days;
        const u8* secret;
        bool taken;
    } const tries[] = {{4, 30, secret, true},
                       {5, 30, other, false},
                       {3, 30, secret, false},
                       {6, -1, secret, false},
                       {7, 30, secret, true}};

    u64 here = 0;
    for (size_t i = 0; i < ARRAY_LEN(tries); i++) {
        sign_both(tries[i].serial, tries[i].days, tries[i].secret, box);
        for (int k = 0; k < 2; k++) {
            free(bodies[k]);
            bodies[k]      = str_dupz(buf_str(&box[k]));
            routes[k].body = bodies[k];
        }
        if (!i) {
            srv_start(routes);
            snprintf(release_info.lists_url, sizeof release_info.lists_url,
                     "http://127.0.0.1:%d/lists", srv_port);
        }
        CHECK(!fetch_both().n == tries[i].taken);
        here = tries[i].taken ? tries[i].serial : here;
        char want[60], key[80];
        snprintf(want, sizeof want, "https://bad77-%llu.example/", (unsigned long long)here);
        snprintf(key, sizeof key, "threat bad77-%llu.example", (unsigned long long)here);
        says(want, true, key);
        CHECK(danger_size(1, &when) == 60000);
    }
    CHECK_STR(str_c(danger_source(0)->host), S("127.0.0.1"));
    routes[0].body = bodies[1];
    CHECK(fetch_both().n > 0);
    danger_stop();
    danger_start();
    sign_both(6, 30, secret, box);
    free(bodies[0]);
    routes[0].body = bodies[0] = str_dupz(buf_str(&box[0]));
    CHECK(fetch_both().n > 0);
    says("https://bad77-7.example/", true, "threat bad77-7.example");

    char table[300];
    snprintf(table, sizeof table, "%s/danger/threats", app.prof.dir);
    danger_stop();
    CHECK(!remove(table));
    danger_start();
    CHECK(fetch_both().n > 0 && !danger_size(0, &when));

    release_info.has_key = false;
    CHECK_STR(str_c(danger_source(0)->host), S("127.0.0.1"));
    if (str_eq(str_c(danger_source(0)->host), S("127.0.0.1"))) {
        sign_both(9, 30, secret, box);
        free(bodies[0]);
        routes[0].body = bodies[0] = str_dupz(buf_str(&box[0]));
        CHECK(fetch_both().n > 0 && !danger_size(0, &when));
    }
    release_info.has_key = true;

    CHECK(update_open_key(secret, open));
    for (size_t i = 0; i < 400; i++) {
        box[0].p[i] ^= 4;
        CHECK(!list_read(buf_str(&box[0]), open, &h, &list, &why) && why);
        box[0].p[i] ^= 4;
        CHECK(!list_read(str_n(box[0].p, i), open, &h, &list, &why) && why);
    }
    CHECK(!list_read(str_n(box[0].p, box[0].n - 1), open, &h, &list, &why) && why);
    CHECK(list_read(buf_str(&box[0]), open, &h, &list, &why) && h.serial && !why);
    CHECK(str_starts(list, S("bad0-")));
    release_info.lists_url[0] = 0;
    release_info.has_key      = false;
    danger_forget();
    buf_free(&box[0]);
    buf_free(&box[1]);
}

/**
 * Check names that look like those of well-known sites, and such that do not.
 * @return (void)
 */
static void names(void) {
    static const char* const fake[][2] = {
        {"paypa1.com", "paypal.com"},        {"www.paypa1.com", "paypal.com"},
        {"rnicrosoft.com", "microsoft.com"}, {"g00gle.com", "google.com"},
        {"gooogle.com", "google.com"},       {"faecbook.com", "facebook.com"},
        {"paypall.net", "paypal.com"},       {"xn--pple-43d.com", "apple.com"},
        {"xn--80ak6aa92e.com", "apple.com"}, {"xn--pypal-4ve.com", "paypal.com"},
        {"login.arnazon.com", "amazon.com"}, {"coinbasse.com", "coinbase.com"},
        {"xn--googl-fsa.com", "google.com"},
    };
    static const char* const fine[] = {"paypal.com",
                                       "www.paypal.co.uk",
                                       "google.de",
                                       "apple.com",
                                       "apples.com",
                                       "appel.nl",
                                       "example.org",
                                       "localhost",
                                       "10.0.0.1",
                                       "[::1]",
                                       "com",
                                       "co.uk",
                                       "",
                                       "chess.com",
                                       "ample.com",
                                       "xn--bcher-kva.de",
                                       "xn--e1afmkfd.com",
                                       "wikimedia.org",
                                       "goggles.com",
                                       "stripes.com",
                                       "xn--fiqs8s",
                                       "a.b.c.d.e.f",
                                       "xn--",
                                       "xn--zzzzzz.com"};
    for (size_t i = 0; i < ARRAY_LEN(fake); i++) {
        const char* as = lookalike(str_c(fake[i][0]));
        CHECK_STR(str_c(as), str_c(fake[i][1]));
    }
    for (size_t i = 0; i < ARRAY_LEN(fine); i++)
        CHECK_STR(str_c(lookalike(str_c(fine[i]))), S(""));
    says("https://paypa1.com/", true, "lookalike paypa1.com paypal.com");
    says("https://paypa1.com./", true, "lookalike paypa1.com paypal.com");
    says("https://paypa1.com/", false, NULL);
    danger_trust(S("paypa1.com"), true);
    says("https://login.paypa1.com/", true, NULL);
    danger_trust(S("paypa1.com"), false);
    says("https://paypa1.com/", true, "lookalike paypa1.com paypal.com");
}

/**
 * Check who is asked about before a page opens without encryption.
 * @return (void)
 */
static void encrypted(void) {
    says("http://news.example/a", true, NULL);
    danger_only_encrypted(true);
    says("http://news.example/a", true, "plain news.example");
    says("http://news.example:8080/", true, "plain news.example");
    says("http://203.0.113.7/", true, "plain 203.0.113.7");
    says("http://news.example/a", false, NULL);
    says("https://news.example/a", true, NULL);
    static const char* const near[] = {"http://localhost/",   "http://127.0.0.1:81/",
                                       "http://192.168.1.1/", "http://printer/",
                                       "http://nas.local/",   "http://[::1]/"};
    for (size_t i = 0; i < ARRAY_LEN(near); i++)
        says(near[i], true, NULL);
    danger_pass(S("plain news.example"), true);
    says("http://news.example/b", true, NULL);
    says("http://www.news.example/", true, "plain www.news.example");
    Buf why = {0};
    CHECK(danger_guard_private(S("http://news.example/"), true, &why));
    why.n = 0;
    use("evil.example", DANGER_PHISHING);
    says("http://evil.example/", true, "phishing evil.example");
    danger_switch(false);
    says("http://evil.example/", true, "plain evil.example");
    danger_forget();
    says("http://news.example/", true, NULL);
    buf_free(&why);
}

static atomic_int g_asked;
static atomic_int g_host;

/**
 * Server: count the requests for the page that is on the list, and to its host.
 * @param head (const char*)
 * @return (void)
 */
static void count_bad(const char* head) {
    if (!strncmp(head, "GET /bad", 8))
        atomic_fetch_add(&g_asked, 1);
    if (strstr(head, "Host: 127.0.0.1"))
        atomic_fetch_add(&g_host, 1);
}

/**
 * Wait until a tab has loaded a page with a title, and check how often /bad was asked for so far.
 * @param t (Tab*)
 * @param title (const char*)
 * @param asked (int)
 * @return (void)
 */
static void shows(Tab* t, const char* title, int asked) {
    f64 end = now_ms() + 20000;
    do
        hid_run(20);
    while (now_ms() < end &&
           (!t->page || t->loading || t->pending || !str_eq(str_c(t->title), str_c(title))));
    CHECK_STR(str_c(t->title), str_c(title));
    CHECK(atomic_load(&g_asked) == asked);
}

/**
 * Return a JavaScript expression's value in the page of a tab.
 * @param t (Tab*)
 * @param js (const char*)
 * @return (Str) good until the next call
 */
static Str value(Tab* t, const char* js) {
    static Buf out;
    out.n = 0;
    page_eval(t->page, str_c(js), &out);
    return buf_str(&out);
}

/**
 * Click the first element of a class in the page of a tab.
 * @param t (Tab*)
 * @param cls (const char*)
 * @return (void)
 */
static void press(Tab* t, const char* cls) {
    Element* e  = NULL;
    Document* d = page_document(t->page);
    for (Node* n = &d->n; n && !e; n = node_next(n, &d->n))
        if (is_el(n) && el_has_class((Element*)n, atom(str_c(cls))))
            e = (Element*)n;
    CHECK(e != NULL);
    if (e)
        page_activate(t->page, e, NULL);
}

/**
 * Check what tabs and frames show in place of listed pages, and the ways back and on.
 * @return (void)
 */
static void pages(void) {
    static char body[300], go[80];
    static Route routes[] = {
        {"/good", "text/html", body, 0, 0, NULL, 0},
        {"/bad", "text/html", "<title>Kit</title><p>your password", 0, 0, NULL, 0},
        {"/go", "text/html", "", 0, 302, go, 0},
        {0}};
    srv_start(routes);
    char bad[60], good[60], list[60];
    snprintf(bad, sizeof bad, "http://127.0.0.1:%d/bad", srv_port);
    snprintf(good, sizeof good, "http://localhost:%d/good", srv_port);
    snprintf(list, sizeof list, "127.0.0.1:%d/bad\n", srv_port);
    snprintf(go, sizeof go, "Location: %s\r\n", bad);
    snprintf(body, sizeof body, "<title>Good</title><iframe src=%s></iframe>", bad);
    use(list, DANGER_PHISHING);
    static const char known[] = "This address is known for stealing passwords";
    srv_seen                  = count_bad;
    app_open_initial((Str[]){str_c(good)}, 1);
    Win* w = app.wins.p[0];
    Tab* t = win_tab(w);
    shows(t, "Good", 0);
    Page* frame = page_nframes(t->page) ? page_frame(t->page, 0) : NULL;
    CHECK(frame && str_eq(page_title(frame), S("Blocked")) && !t->failed);
    win_navigate(w, str_c(bad));
    shows(t, known, 0);
    CHECK(t->failed && str_starts(str_c(t->danger), S("phishing 127.0.0.1:")));
    CHECK(!map_has(&app.prof.hist_ix, str_c(bad)));
    press(t, "btn");
    shows(t, "Good", 0);
    value(t, "location.href='about:danger?on'");
    hid_run(200);
    shows(t, "Good", 0);
    CHECK(!danger_follow(t, S("about:danger?on")));
    char url[60];
    snprintf(url, sizeof url, "http://localhost:%d/go", srv_port);
    win_navigate(w, str_c(url));
    shows(t, known, 0);
    hid_run(300);
    CHECK(atomic_load(&g_host) == 0);
    press(t, "on");
    shows(t, "Kit", 1);
    CHECK(!t->failed);
    win_navigate(w, S("http://paypa1.com/"));
    shows(t, "Did you mean paypal.com?", 1);
    danger_only_encrypted(true);
    win_navigate(w, S("http://203.0.113.7:8081/"));
    shows(t, "Open without encryption?", 1);
    CHECK(t->failed && str_eq(str_c(t->danger), S("plain 203.0.113.7")));
    danger_only_encrypted(false);
    danger_page(t->page, page_document(t->page), S("x"), S(""));
}

/**
 * Check that nothing is fetched unless the user has agreed, and what the settings keep.
 * @return (void)
 */
static void consent(void) {
    CHECK(app.prof.set.danger && !app.prof.set.danger_fresh);
    CHECK(isinf(danger_pump()));
    danger_stop();
    danger_start();
    app.prof.set.danger_fresh = true;
    f64 wait                  = danger_pump() - now_ms();
    CHECK(wait > 5000 && wait < 21000);
    app.prof.set.danger = false;
    CHECK(isinf(danger_pump()));
    app.prof.set.danger = true;
    danger_trust(S("paypa1.com"), true);
}

/**
 * Run all checks with a profile of their own.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    bool busy;
    if (!scratch_new(dir, "cbdanger"))
        return 1;
    CHECK(app_init(dir, false, &busy));
    lists();
    files(dir);
    updates();
    signed_lists();
    names();
    encrypted();
    hid_start();
    pages();
    consent();
    hid_stop();
    app_free();
    CHECK(app_init(dir, false, &busy));
    CHECK(app.prof.set.danger && app.prof.set.danger_fresh);
    CHECK(app.prof.set.trusted.n == 1 && map_has(&app.prof.set.trusted, S("paypa1.com")));
    says("https://paypa1.com/", true, NULL);
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
