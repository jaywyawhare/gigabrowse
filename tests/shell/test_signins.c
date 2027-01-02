#include "../../src/shell/pages_priv.h"
#include "../../src/shell/signins.h"
#include "../../src/shell/vault.h"
#include "../../src/shell/window_priv.h"
#include "../scratch.h"
#include "../test.h"
#include "signin_files.h"

#define SECRET "Value-That-Nobody-May-See"

static ScratchPath home;
static Page* page;

/**
 * Return the first cookie with a name.
 * @param s (const Signins*)
 * @param name (const char*)
 * @return (Signin*) NULL when there is none
 */
static Signin* named(const Signins* s, const char* name) {
    for (size_t i = 0; i < s->v.n; i++)
        if (str_eq(s->v.p[i].b.c.name, str_c(name)))
            return &s->v.p[i];
    CHECK(!"there");
    return NULL;
}

/**
 * Write a file of another browser into the home folder of the test, making its folders.
 * @param from (const char*) the browser, or NULL
 * @param name (const char*)
 * @param data (Buf) freed here
 * @return (void)
 */
static void put_file(const char* from, const char* name, Buf data) {
    char path[1400];
    snprintf(path, sizeof path, "%s/%s/%s", home, from ? os_app_folder(from) : ".", name);
    for (char* at = path + strlen(home) + 1; *at; at++)
        if (*at == '/') {
            *at = 0;
            os_make_dir(path);
            *at = '/';
        }
    CHECK(file_write(path, buf_str(&data)));
    buf_free(&data);
}

/**
 * Return the number of the browser with a name.
 * @param name (const char*)
 * @return (int)
 */
static int source(const char* name) {
    int i = 0;
    while (import_source(i) && strcmp(import_source(i), name))
        i++;
    return i;
}

/**
 * Check the cookies that a site gets in a browser.
 * @param b (Browser*)
 * @param url (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void sent(Browser* b, const char* url, const char* want) {
    Url u;
    Buf out = {0};
    CHECK(url_parse(str_c(url), NULL, &u));
    cookies_get(browser_net(b), &u, true, &out);
    CHECK_STR(buf_str(&out), str_c(want));
    buf_free(&out);
    url_free(&u);
}

/**
 * Count the files below a folder that have a text in them.
 * @param dir (const char*)
 * @param what (Str)
 * @param but (const char*) the name of files that may
 * @return (int)
 */
static int files_with(const char* dir, Str what, const char* but) {
    int n    = 0;
    OsDir* d = os_dir_open(dir);
    for (const char* name; (name = os_dir_next(d));) {
        char path[1400];
        OsStat st;
        Buf b = {0};
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!strcmp(name, ".") || !strcmp(name, "..") || !os_stat(path, &st))
            continue;
        if (st.dir)
            n += files_with(path, what, but);
        else if (strcmp(name, but) && file_read(path, &b) && str_find(buf_str(&b), what) >= 0) {
            printf("found in %s\n", path);
            n++;
        }
        buf_free(&b);
    }
    os_dir_close(d);
    return n;
}

/**
 * Cookies of Chromium: each property, the hash, and a key that does not fit.
 * @return (void)
 */
static void chromium(void) {
    static const Made m[] = {
        {.host = ".a.test", .name = "wide", .value = "one", .same = 1},
        {.host = "a.test", .name = "lax", .value = "", .same = 2},
        {.host = "a.test", .name = "strict", .value = "three", .same = 3, .path = "/x"},
        {.host = "a.test", .name = "open", .value = "4", .open = true, .script = true},
        {.host = "f.test", .name = "chip", .value = "5", .same = 1, .top = "https://a.test"},
        {.host = "a.test", .name = "session", .value = "6", .session = true},
        {.host = "a.test", .name = "plain", .value = "seven", .plain = true},
        {.host = "a.test", .name = "moved", .value = "8", .sealed_for = "b.test"}};
    const int rounds = secret_cookie_rounds() == 1 ? 1 : 1003;
    SigninKeys right = {0}, wrong = {0};
    signin_key(S(PASSWORD), rounds, rounds == 1 ? right.v11 : right.v10);
    signin_key(S("another"), rounds, rounds == 1 ? wrong.v11 : wrong.v10);
    *(rounds == 1 ? &right.has11 : &right.has10) = true;
    *(rounds == 1 ? &wrong.has11 : &wrong.has10) = true;
    for (int version = 23; version <= 24; version++) {
        const f64 set = wall_ms() - DAY;
        Buf db        = chromium_cookies(m, ARRAY_LEN(m), version, set);
        Signins s     = {0};
        CHECK(signins_chromium(&s, buf_str(&db), S("")) && s.v.n == ARRAY_LEN(m));
        CHECK(s.hashed == (version == 24));
        for (size_t i = 0; i < s.v.n; i++) {
            Signin* c     = &s.v.p[i];
            const bool ok = signin_open(c, &right, s.hashed);
            CHECK(ok == (version == 23 || strcmp(m[i].name, "moved")));
            if (ok)
                CHECK_STR(c->b.c.value, str_c(m[i].value));
            else
                CHECK(!c->b.c.value.n);
            CHECK(fabs(c->b.set - set) < 1 && c->b.c.host_only == (m[i].host[0] != '.'));
            CHECK(c->b.c.same_site == m[i].same && c->b.c.persistent == !m[i].session);
            CHECK(c->b.c.secure == !m[i].open && c->b.c.http_only == !m[i].script);
            CHECK_STR(c->b.c.partition, str_c(m[i].top ? m[i].top : ""));
        }
        CHECK_STR(named(&s, "strict")->b.c.path, S("/x"));
        CHECK_STR(named(&s, "wide")->b.c.domain, S("a.test"));
        signins_free(&s);
        CHECK(signins_chromium(&s, buf_str(&db), S("")));
        int opened = 0;
        for (size_t i = 0; i < s.v.n; i++)
            opened += s.v.p[i].sealed && signin_open(&s.v.p[i], &wrong, true);
        CHECK(!opened);
        signins_free(&s);
        buf_free(&db);
    }
    Signins s = {0};
    Buf db    = bound_sessions("https://bank.test");
    CHECK(signins_bound(&s, buf_str(&db), S("")) && s.bound.n == 1);
    CHECK(!signins_chromium(&s, buf_str(&db), S("")) && !signins_chromium(&s, S("x"), S("")));
    signins_free(&s);
    buf_free(&db);
}

/**
 * The two ways that a browser on Linux seals a value: with the key that every copy has, and with
 * the one in the keyring. Made-up values, sealed here.
 * @return (void)
 */
static void sealed_on_linux(void) {
    static const char* const marks[]     = {"v10", "v11"};
    static const char* const passwords[] = {"peanuts", PASSWORD};
    SigninKeys keys                      = {0};
    signin_key(S("peanuts"), 1, keys.v10);
    signin_key(S(PASSWORD), 1, keys.v11);
    for (int i = 0; i < 2; i++) {
        u8 key[SIGNIN_KEY];
        char value[64] = "v1x", blanks[] = "                ";
        int n = 0, last = 0;
        value[2] = marks[i][2];
        signin_key(str_c(passwords[i]), 1, key);
        EVP_CIPHER_CTX* x = EVP_CIPHER_CTX_new();
        CHECK(EVP_EncryptInit_ex(x, EVP_aes_128_cbc(), NULL, key, (const u8*)blanks) == 1 &&
              EVP_EncryptUpdate(x, (u8*)value + 3, &n, (const u8*)"sid", 3) == 1 &&
              EVP_EncryptFinal_ex(x, (u8*)value + 3 + n, &last) == 1);
        EVP_CIPHER_CTX_free(x);
        Signin s    = {.sealed = true};
        s.b.c.value = str_n(value, (size_t)(3 + n + last));
        keys.has10  = i == 1;
        keys.has11  = i == 0;
        CHECK(!signin_open(&s, &keys, false) && s.sealed);
        keys.has10 = keys.has11 = true;
        CHECK(signin_open(&s, &keys, false));
        CHECK_STR(s.b.c.value, S("sid"));
    }
}

/**
 * Cookies of Firefox: both units of time, containers, and the two kinds of partitions.
 * @return (void)
 */
static void gecko(void) {
    static const Made m[] = {
        {.host = ".a.test", .name = "wide", .value = "one", .same = 1},
        {.host = "a.test", .name = "unsaid", .value = "two"},
        {.host = "a.test", .name = "old", .value = "3", .same = 1, .open = true},
        {.host = "a.test", .name = "strict", .value = "4", .same = 3},
        {.host = "a.test", .name = "box", .value = "5", .attrs = "^userContextId=2"},
        {.host  = "f.test",
         .name  = "chip",
         .value = "6",
         .top   = "y",
         .attrs = "^partitionKey=%28https%2Ca.test%2C8443%2Cf%29"},
        {.host  = "f.test",
         .name  = "tcp",
         .value = "7",
         .attrs = "^partitionKey=%28https%2Ca.test%29"},
        {.host  = "f.test",
         .name  = "odd",
         .value = "8",
         .top   = "y",
         .attrs = "^partitionKey=a.test"}};
    static const u8 same[] = {1, 0, 0, 3},
                    fate[] = {SIGNIN_TAKEN, SIGNIN_TAKEN, SIGNIN_TAKEN, SIGNIN_TAKEN,
                              SIGNIN_APART, SIGNIN_TAKEN, SIGNIN_THIRD, SIGNIN_THIRD};
    for (int ms = 0; ms < 2; ms++) {
        Buf db    = gecko_cookies(m, ARRAY_LEN(m), ms, wall_ms() - DAY);
        Signins s = {0};
        CHECK(signins_gecko(&s, buf_str(&db), S("")) && s.v.n == ARRAY_LEN(m));
        for (size_t i = 0; i < s.v.n; i++) {
            CHECK(s.v.p[i].fate == fate[i] && !s.v.p[i].sealed);
            CHECK(fabs(s.v.p[i].b.c.expires - wall_ms() - 90 * DAY) < 60000);
            CHECK(i >= ARRAY_LEN(same) || s.v.p[i].b.c.same_site == same[i]);
            CHECK_STR(s.v.p[i].b.c.value, str_c(m[i].value));
        }
        CHECK_STR(named(&s, "chip")->b.c.partition, S("https://a.test"));
        signins_free(&s);
        buf_free(&db);
    }
}

/**
 * Cookies of Safari.
 * @return (void)
 */
static void safari(void) {
    static const Made m[] = {
        {.host = ".a.test", .name = "wide", .value = "one", .same = 1},
        {.host = "a.test", .name = "lax", .value = "two", .same = 2, .path = "/p"},
        {.host = "a.test", .name = "strict", .value = "3", .same = 3, .script = true},
        {.host = "a.test", .name = "open", .value = "4", .same = 1, .open = true},
        {.host = "a.test", .name = "session", .value = "5", .session = true}};
    static const u8 same[] = {1, 2, 3, 0, 0};
    const f64 set          = wall_ms() - DAY;
    Buf file               = safari_cookies(m, ARRAY_LEN(m), set);
    Signins s              = {0};
    CHECK(signins_safari(&s, buf_str(&file)) && s.v.n == ARRAY_LEN(m));
    for (size_t i = 0; i < s.v.n; i++) {
        const CookieInfo* c = &s.v.p[i].b.c;
        CHECK_STR(c->value, str_c(m[i].value));
        CHECK(c->same_site == same[i] && c->persistent == !m[i].session);
        CHECK(c->secure == !m[i].open && c->http_only == !m[i].script);
        CHECK(fabs(s.v.p[i].b.set - set) < 2);
    }
    CHECK_STR(named(&s, "lax")->b.c.path, S("/p"));
    signins_free(&s);
    CHECK(!signins_safari(&s, S("cook\0\0\0\1")) && !signins_safari(&s, S("")));
    buf_free(&file);
}

typedef bool ReadFn(Signins* s, Str file);

/**
 * Read cookies of Chromium and decrypt what can be.
 * @param s (Signins*)
 * @param f (Str)
 * @return (bool)
 */
static bool read_chromium(Signins* s, Str f) {
    SigninKeys keys = {.has10 = true, .has11 = true};
    const bool ok   = signins_chromium(s, f, S(""));
    signin_key(S(PASSWORD), 1003, keys.v10);
    signin_key(S(PASSWORD), 1, keys.v11);
    for (size_t i = 0; i < s->v.n; i++)
        signin_open(&s->v.p[i], &keys, s->hashed);
    return ok;
}

/**
 * Read a file of bound sessions.
 * @param s (Signins*)
 * @param f (Str)
 * @return (bool)
 */
static bool read_bound(Signins* s, Str f) { return signins_bound(s, f, S("")); }

/**
 * Read cookies of Firefox.
 * @param s (Signins*)
 * @param f (Str)
 * @return (bool)
 */
static bool read_gecko(Signins* s, Str f) { return signins_gecko(s, f, S("")); }

/**
 * Read a file many times with some bytes changed or cut off, and store what comes of it.
 * @param read (ReadFn*)
 * @param good (Buf) freed here
 * @return (void)
 */
static void fuzz(ReadFn* read, Buf good) {
    const char* times = getenv("FUZZ");
    Net* net          = net_new(&(NetConfig){0});
    f64 slowest       = 0;
    for (int i = times ? atoi(times) : 1500; i > 0; i--) {
        const size_t n = rand() % 8 ? good.n : (size_t)rand() % (good.n + 1);
        char* z        = xmalloc(n + !n);
        memcpy(z, good.p, n);
        for (int k = rand() % 12; k >= 0 && n > 8; k--) {
            const size_t at   = (size_t)rand() % (rand() % 3 ? n : MIN(n, (size_t)400));
            const size_t some = (size_t)rand() % 8;
            if (rand() % 3)
                z[at] = (char)(rand() % 2 ? rand() : (rand() % 3) * 127);
            else
                memmove(z + at, z + (size_t)rand() % (at + 1), MIN(some, n - at));
        }
        const f64 t = cpu_ms();
        Signins s   = {0};
        read(&s, str_n(z, n));
        VEC(CookieBring) v = {0};
        for (size_t k = 0; k < s.v.n; k++)
            vec_push(&v, s.v.p[k].b);
        if (v.n)
            net_bring_cookies(net, v.p, v.n);
        vec_free(&v);
        signins_free(&s);
        slowest = MAX(slowest, cpu_ms() - t);
        free(z);
    }
    CHECK(slowest < 2000);
    net_free(net);
    buf_free(&good);
}

/**
 * Feed damaged files to every reader.
 * @return (void)
 */
static void damaged(void) {
    static const Made m[] = {{.host = ".a.test", .name = "wide", .value = "one", .same = 1},
                             {.host = "a.test", .name = "lax", .value = "two", .same = 2},
                             {.host  = "f.test",
                              .name  = "chip",
                              .value = "6",
                              .same  = 1,
                              .top   = "https://a.test",
                              .attrs = "^partitionKey=%28https%2Ca.test%29"},
                             {.host = "a.test", .name = "s", .value = "5", .session = true}};
    const char* seed      = getenv("SEED");
    srand(seed ? (unsigned)atoi(seed) : 11);
    fuzz(read_chromium, chromium_cookies(m, ARRAY_LEN(m), 24, wall_ms()));
    fuzz(read_gecko, gecko_cookies(m, ARRAY_LEN(m), true, wall_ms()));
    fuzz(signins_safari, safari_cookies(m, ARRAY_LEN(m), wall_ms()));
    fuzz(read_bound, bound_sessions("https://bank.test"));
}

/**
 * Check the result of a script in the page.
 * @param js (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void eval(const char* js, const char* want) {
    Buf b = {0};
    page_eval(page, str_c(js), &b);
    CHECK_STR(buf_str(&b), str_c(want));
    buf_free(&b);
}

/**
 * Let the browser run for a moment.
 * @return (void)
 */
static void run(void) {
    for (int i = 0; i < 40; i++) {
        app_pump(1);
        os_sleep(2);
    }
}

/**
 * Click what a selector finds.
 * @param sel (const char*)
 * @return (void)
 */
static void click(const char* sel) {
    char js[300];
    snprintf(js, sizeof js, "document.querySelector('%s').click(),1", sel);
    eval(js, "1");
    run();
}

/**
 * Click the choice with a text.
 * @param act (const char*)
 * @param label (const char*)
 * @return (void)
 */
static void choose(const char* act, const char* label) {
    char js[300];
    snprintf(
        js, sizeof js,
        "[...document.querySelectorAll('[data-do=%s]')].find(e=>e.textContent=='%s').click(),1",
        act, label);
    eval(js, "1");
    run();
}

/**
 * Press the space bar or Return in the page.
 * @param key (const char*)
 * @param code (const char*)
 * @return (void)
 */
static void press(const char* key, const char* code) {
    KeyInfo k = {.key = str_c(key), .code = str_c(code)};
    page_key(page, &k, true);
    if (*key == ' ')
        page_insert_text(page, S(" "), false);
    else
        win_edit(app_front(), "insertNewline");
    page_key(page, &k, false);
    run();
}

/**
 * Show a page of ours in the front tab.
 * @param url (const char*)
 * @return (void)
 */
static void open_page(const char* url) {
    page = win_tab(app_front())->page;
    page_navigate(page, str_c(url));
    page_run(page, 3000);
    run();
}

#define HEADING "document.querySelector('h1').textContent"
#define WHY(text)                                                                                  \
    "[...document.querySelectorAll('.set')].filter(e=>e.textContent.startsWith('" text             \
    "')).map(e=>e.querySelector('.sub').textContent).join('|')"

/**
 * Make the profiles that the page finds.
 * @return (void)
 */
static void profiles(void) {
    static const Made work[] = {
        {.host = ".shop.test", .name = "sid", .value = SECRET "1"},
        {.host = "mail.test", .name = "sid", .value = SECRET "2", .session = true},
        {.host = "mail.test", .name = "cf_clearance", .value = SECRET "3"},
        {.host = "bank.test", .name = "sid", .value = SECRET "4"},
        {.host = ".doubleclick.net", .name = "id", .value = SECRET "5"},
        {.host = "over.test", .name = "sid", .value = SECRET "6", .over = true},
        {.host = "moved.test", .name = "sid", .value = SECRET "7", .sealed_for = "x.test"}};
    static const Made own[] = {{.host = "home.test", .name = "sid", .value = SECRET "8"}};
    static const Made fox[] = {
        {.host = ".shop.test", .name = "sid", .value = SECRET "9"},
        {.host = "fox.test", .name = "sid", .value = SECRET "10"},
        {.host = "box.test", .name = "sid", .value = SECRET "11", .attrs = "^userContextId=1"}};
    const f64 set = wall_ms() - DAY;
    Buf state     = {0};
    buf_puts(&state, S("{\"profile\":{\"info_cache\":{\"Default\":{\"name\":\"Own\"},"
                       "\"Profile 1\":{\"name\":\"Work\"}}}}"));
    put_file("Chrome", "Local State", state);
    put_file("Chrome", "Default/Cookies", chromium_cookies(own, ARRAY_LEN(own), 24, set));
    put_file("Chrome", "Profile 1/Network/Cookies",
             chromium_cookies(work, ARRAY_LEN(work), 24, set));
    put_file("Chrome", "Profile 1/Network/Device Bound Sessions",
             bound_sessions("https://bank.test"));
    put_file("Firefox", "Profiles/abcd1234.default-release/cookies.sqlite",
             gecko_cookies(fox, ARRAY_LEN(fox), true, set));
    if (os_app_folder("Safari")) {
        static const Made apple[] = {{.host = "apple.test", .name = "sid", .value = SECRET "12"}};
        put_file("Safari", "x", (Buf){0});
        put_file(NULL, "Library/Cookies/Cookies.binarycookies",
                 safari_cookies(apple, ARRAY_LEN(apple), set));
    }
}

/**
 * From the import page to the sign-ins: off at first, and nothing is asked on the way.
 * @return (void)
 */
static void from_import(void) {
    open_page("about:import");
    eval("[...document.querySelectorAll('.set')].find(e=>e.textContent.startsWith('Sign-ins'))"
         ".querySelector('b').textContent",
         "Leave Out");
    eval("document.querySelectorAll('a[href*=\"about:signins\"]').length", "0");
    click("a[href*=\"show=1\"][href*=\"signins=1\"]");
    eval("document.querySelectorAll('a[href*=\"about:signins\"]').length", "1");
    click("[aria-label=\"Import from Firefox\"]");
    click("a[href*=\"about:signins\"]");
    eval(HEADING, "Sign-ins From Another Browser");
    eval("document.querySelector('[data-do=from].on').textContent", "Firefox");
    open_page("about:signins?from=0");
    eval("document.querySelectorAll('.on').length", "0");
    CHECK(!secret_stand_in.asked);
}

/**
 * Chrome: the profile, what is left out and why, and the key that is asked for once.
 * @return (void)
 */
static void from_chrome(void) {
    open_page("about:signins");
    choose("from", "Chrome");
    if (!secret_shares()) {
        eval("document.querySelectorAll('[data-do=bring]').length", "0");
        return;
    }
    eval("[...document.querySelectorAll('[data-do=profile]')].map(e=>e.textContent).join()",
         "Own,Work");
    choose("profile", "Work");
    eval("document.body.textContent.includes('\"Chrome Safe Storage\"')", "true");
    CHECK(!secret_stand_in.asked);
    secret_stand_in.state = SECRET_DENIED;
    click("[data-do=bring]");
    eval(HEADING, "No Sign-ins Were Brought Over");
    eval("document.querySelector('.bad').textContent.startsWith('The key was not given out')",
         "true");
    CHECK(secret_stand_in.asked == 1 && !strcmp(secret_stand_in.why, "Chrome Safe Storage"));
    secret_stand_in.state = SECRET_OK;
    buf_puts(&secret_stand_in.others, S("wrong"));
    click("[data-do=back]");
    click("[data-do=bring]");
    eval("document.querySelector('.bad').textContent.startsWith('The key for these')", "true");
    sent(app.b, "https://shop.test/", "");
    secret_free(&secret_stand_in.others);
    buf_puts(&secret_stand_in.others, S(PASSWORD));
    click("[data-do=back]");
    click("[data-do=bring]");
    CHECK(secret_stand_in.asked == 3);
    eval(HEADING, "Sign-ins Brought Over");
    eval(WHY("2 sites are here"), "mail.test, shop.test");
    eval(WHY("Bound to"), "bank.test");
    eval(WHY("Proof of"), "mail.test");
    eval(WHY("Could not"), "moved.test");
    eval(WHY("Left out: they only"), "doubleclick.net");
    eval(WHY("Left out: they have"), "over.test");
    sent(app.b, "https://www.shop.test/", "sid=" SECRET "1");
    sent(app.b, "https://mail.test/", "sid=" SECRET "2");
    sent(app.b, "https://bank.test/", "");
    eval("document.documentElement.outerHTML.includes('" SECRET "')", "false");
}

/**
 * Firefox: only some sites, what is here already, by the keyboard, and taking back.
 * @return (void)
 */
static void from_firefox(void) {
    const int asked = secret_stand_in.asked;
    open_page("about:signins");
    choose("from", "Firefox");
    click("[data-do=some]");
    eval("[...document.querySelectorAll('.sites label')].map(e=>e.textContent).join()",
         "fox.test,shop.test");
    click("[data-do=bring]");
    eval("document.querySelector('.bad').textContent", "Tick at least one site.");
    eval("document.querySelector('.sites input').focus(),1", "1");
    press(" ", "Space");
    eval("document.querySelector('.sites input').checked", "true");
    click("[data-do=some]");
    eval("[...document.querySelectorAll('.sites input')].map(e=>e.checked).join()", "true,false");
    eval("document.querySelector('[data-do=bring]').focus(),1", "1");
    press("Enter", "Enter");
    eval(WHY("1 site is here"), "fox.test");
    eval("document.querySelector('main').textContent.includes('box.test')", "false");
    sent(app.b, "https://fox.test/", "sid=" SECRET "10");
    click("[data-do=undo]");
    eval("document.querySelector('[role=status]').textContent.startsWith('Taken back')", "true");
    sent(app.b, "https://fox.test/", "");
    CHECK(!signins_undo() && secret_stand_in.asked == asked);

    Url u;
    CHECK(url_parse(S("https://shop.test/"), NULL, &u));
    cookies_set(browser_net(app.b), &u, S("sid=ours; Domain=shop.test; Secure"), true);
    url_free(&u);
    choose("from", "Firefox");
    click("[data-do=bring]");
    eval(WHY("Left as they are"), "shop.test");
    eval(WHY("Left in containers"), "box.test");
    sent(app.b, "https://shop.test/", "sid=ours");
    click("[data-do=undo]");
    sent(app.b, "https://shop.test/", "sid=ours");
}

/**
 * Safari, where there is one: found, and refused by the system.
 * @return (void)
 */
static void from_safari(void) {
    if (!os_app_folder("Safari"))
        return;
    open_page("about:signins");
    choose("from", "Safari");
    click("[data-do=bring]");
    sent(app.b, "https://apple.test/", "sid=" SECRET "12");
    char path[1400];
    snprintf(path, sizeof path, "%s/Library/Cookies/Cookies.binarycookies", home);
    if (scratch_lock(path, true)) {
        choose("back", "Bring More");
        choose("from", "Safari");
        eval("document.querySelector('.bad').textContent.startsWith('The system protects')",
             "true");
        eval("document.querySelectorAll('[data-do=bring]').length", "0");
        eval("document.querySelectorAll('[data-do=access]').length", "1");
    }
    scratch_lock(path, false);
}

/**
 * Spaces: into one with its own sign-ins and nowhere else, not into a locked one, and not in a
 * private window.
 * @return (void)
 */
static void spaces(void) {
    SigninProfiles p = {0};
    SigninReport r   = {0};
    const int fox    = source("Firefox");
    Settings* set    = &app.prof.set;
    vec_push(&set->spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&set->spaces, (Space){.name = str_dupz(S("Work")), .jar = jar_new()});
    vec_push(&set->spaces, (Space){.name = str_dupz(S("Bank")), .jar = jar_new(), .lock = 5});
    CHECK(space_shut(2) && signins_profiles(fox, &p) && p.n == 1);
    signins_bring(fox, &p.p[0], NULL, 2, &r);
    CHECK(r.state == SIGNINS_NO_SPACE && !jar_open(space_jar(2)));
    signins_bring(fox, &p.p[0], NULL, 7, &r);
    CHECK(r.state == SIGNINS_NO_SPACE);
    open_page("about:signins");
    choose("from", "Firefox");
    eval("[...document.querySelectorAll('[data-do=space]')].map(e=>e.textContent).join()",
         "Home,Work");
    choose("space", "Work");
    click("[data-do=bring]");
    sent(app.b, "https://fox.test/", "");
    CHECK(jar_open(space_jar(1)) != NULL);
    sent(jar_browser(space_jar(1)), "https://fox.test/", "sid=" SECRET "10");
    CHECK(signins_undo());
    sent(jar_browser(space_jar(1)), "https://fox.test/", "");
    app.prof.incognito = true;
    signins_bring(fox, &p.p[0], NULL, 0, &r);
    CHECK(r.state == SIGNINS_NO_SPACE);
    CHECK(private_page_elsewhere(S("signins")));
    app.prof.incognito = false;
    sent(app.b, "https://fox.test/", "");
    signins_report_free(&r);
    signins_profiles_free(&p);
}

/**
 * Run all.
 * @return (int)
 */
int main(void) {
    bool busy;
    ScratchPath profile;
    char log[700];
    alarm(300);
    if (!scratch_new(home, "signins") || !scratch_new(profile, "signinsp"))
        return 1;
#ifdef _WIN32
    _putenv_s("HOME", home);
#else
    setenv("HOME", home, 1);
#endif
    for (int i = 0; import_source(i); i++)
        if (!str_starts(str_c(os_folder(OS_HOME)), str_c(home)) || import_installed(i)) {
            printf("not the home folder of the test\n");
            return 1;
        }
    CHECK(!secrets_live());
    chromium();
    sealed_on_linux();
    gecko();
    safari();
    damaged();
    snprintf(log, sizeof log, "%s/said", home);
    CHECK(freopen(log, "w", stderr) != NULL);
    CHECK(app_init(profile, false, &busy));
    app_open_initial((const Str[]){S("about:blank")}, 1);
    profiles();
    from_import();
    from_chrome();
    from_firefox();
    from_safari();
    spaces();
    CHECK(app_ask_quit());
    app_free();
    CHECK(files_with(profile, S(SECRET), "cookies") == 0);
    fflush(stderr);
    Buf said = {0};
    CHECK(file_read(log, &said) && str_find(buf_str(&said), S(SECRET)) < 0);
    if (t_fail_)
        printf(STR_FMT, STR_ARG(buf_str(&said)));
    buf_free(&said);
    CHECK(scratch_free(home) && scratch_free(profile));
    TEST_DONE();
}
