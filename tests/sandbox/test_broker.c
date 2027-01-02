#include "children.h"
#include "net.h"
#include "../test.h"

static const SbIdentity shop = {.site     = {"https://shop.example", 20},
                                .top_site = {"https://shop.example", 20}};

/**
 * Ask the broker about a message of a renderer.
 * @param who (const SbIdentity*)
 * @param id (u32)
 * @param body (const void*)
 * @return (SbVerdict)
 */
static SbVerdict ask(const SbIdentity* who, u32 id, const void* body) {
    return broker_check(
        who, &(IpcIncoming){.id = id, .type = &renderer_protocol.messages[id], .body = body});
}

/**
 * Compare the site of an address, "" for none.
 * @param url (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void check_site(const char* url, const char* want) {
    Buf site        = {0};
    const bool some = sandbox_site(str_c(url), &site);
    CHECK_STR(some ? buf_str(&site) : S(""), str_c(want));
    buf_free(&site);
}

/**
 * Names of sites.
 * @return (void)
 */
static void test_sites(void) {
    check_site("https://a.b.example.co.uk:8443/x?y#z", "https://example.co.uk");
    check_site("http://example.com/", "http://example.com");
    check_site("https://EXAMPLE.com./", "https://example.com.");
    check_site("https://alice.github.io/", "https://alice.github.io");
    check_site("https://127.0.0.1:81/", "https://127.0.0.1");
    check_site("https://[::1]/", "https://[::1]");
    check_site("https://b\xC3\xBC\xC3\xBC.example/", "https://xn--b-ehaa.example");
    check_site("https://user:password@shop.example/", "https://shop.example");
    check_site("file:///etc/passwd", "file://");
    check_site("data:text/html,x", "");
    check_site("about:blank", "");
    check_site("blob:https://shop.example/1", "");
    check_site("javascript:1", "");
    check_site("", "");
    check_site("null", "");
}

/**
 * Return a request for a picture that this shop could make, with another address and origin.
 * @param url (const char*)
 * @param origin (const char*)
 * @return (RmFetch)
 */
static RmFetch picture(const char* url, const char* origin) {
    return (RmFetch){.url    = str_c(url),
                     .origin = str_c(origin),
                     .method = S("GET"),
                     .dest   = S("image"),
                     .mode   = MODE_NO_CORS,
                     .cred   = CRED_INCLUDE};
}

/**
 * Requests to the network.
 * @return (void)
 */
static void test_fetch(void) {
    static const struct {
        const char *url, *origin;
        SbVerdict want;
    } rows[] = {
        {"https://cdn.example/a.png", "https://shop.example", SB_ALLOW},
        {"https://cdn.example/a.png", "https://www.shop.example:444", SB_ALLOW},
        {"https://cdn.example/a.png", "null", SB_ALLOW},
        {"https://bank.example/", "https://bank.example", SB_END},
        {"https://bank.example/", "http://shop.example", SB_END},
        {"https://bank.example/", "https://shop.example.evil.example", SB_END},
        {"https://bank.example/", "", SB_END},
        {"file:///etc/passwd", "https://shop.example", SB_REFUSE},
        {"about:settings", "https://shop.example", SB_REFUSE},
        {"ftp://shop.example/", "https://shop.example", SB_REFUSE},
        {"not an address", "https://shop.example", SB_REFUSE},
        {"blob:https://www.shop.example/1", "https://shop.example", SB_ALLOW},
        {"blob:null/1", "null", SB_ALLOW},
        {"blob:https://bank.example/1", "https://shop.example", SB_REFUSE},
        {" BLOB:https://bank.example/1", "https://shop.example", SB_REFUSE},
        {"FILE:/etc/passwd", "https://shop.example", SB_REFUSE},
    };

    for (size_t i = 0; i < ARRAY_LEN(rows); i++) {
        const RmFetch f = picture(rows[i].url, rows[i].origin);
        CHECK(ask(&shop, RM_FETCH, &f) == rows[i].want);
    }
    RmFetch f = picture("https://bank.example/account", "https://shop.example");
    f.dest    = S("document");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_END);
    f.dest = S("iframe");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_END);
    f.dest = S("image\r\nCookie: a=b");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_END);
    f.dest = S("text");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_ALLOW);
    f.dest = S("");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_ALLOW);
    f.mode = MODE_NAVIGATE;
    CHECK(ask(&shop, RM_FETCH, &f) == SB_END);
    f.mode   = MODE_CORS;
    f.method = S("TRACE");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_END);
    f.method = S("GET / HTTP/1.1\r\nHost: x");
    CHECK(ask(&shop, RM_FETCH, &f) == SB_END);

    static const struct {
        const char* lines;
        SbVerdict want;
    } headers[] = {{"X-Mine: 1\nAccept: text/plain\n", SB_ALLOW},
                   {"Cookie: session=1\n", SB_END},
                   {"Origin: https://bank.example\n", SB_END},
                   {"Sec-Fetch-Site: same-origin\n", SB_END},
                   {"Host: bank.example\n", SB_END},
                   {"X: a\rb\n", SB_END},
                   {"no colon\n", SB_END}};

    f.method = S("POST");
    for (size_t i = 0; i < ARRAY_LEN(headers); i++) {
        f.headers = str_c(headers[i].lines);
        CHECK(ask(&shop, RM_FETCH, &f) == headers[i].want);
    }
    const SbIdentity file = {.site = S("file://"), .top_site = S("file://")};
    f                     = picture("file:///tmp/a.png", "null");
    CHECK(ask(&file, RM_FETCH, &f) == SB_ALLOW);
}

/**
 * Cookies, storage, messages between windows and what only a user may cause.
 * @return (void)
 */
static void test_rest(void) {
    static const char* const others[] = {"https://bank.example/",
                                         "http://shop.example/",
                                         "https://shop.example.evil.example/",
                                         "https://shop.example@bank.example/",
                                         "file:///",
                                         "data:,",
                                         "",
                                         "null"};
    for (size_t i = 0; i < ARRAY_LEN(others); i++) {
        const Str url = str_c(others[i]);
        CHECK(ask(&shop, RM_COOKIES_GET, &(RmUrl){url}) == SB_END);
        CHECK(ask(&shop, RM_COOKIES_SET, &(RmCookie){url, S("a=b")}) == SB_END);
        CHECK(ask(&shop, RM_STORE_GET, &(RmStore){url, S("k"), S("")}) == SB_END);
        CHECK(ask(&shop, RM_STORE_SET, &(RmStore){url, S("k"), S("v")}) == SB_END);
        CHECK(ask(&shop, RM_POST_MESSAGE, &(RmPostMessage){1, url, S("*"), S("x")}) ==
              (str_eq(url, S("null")) ? SB_ALLOW : SB_END));
    }
    CHECK(ask(&shop, RM_COOKIES_GET, &(RmUrl){S("https://www.shop.example/a")}) == SB_ALLOW);
    CHECK(ask(&shop, RM_STORE_GET, &(RmStore){S("https://shop.example"), S("k"), S("")}) ==
          SB_ALLOW);
    static const char* const names[] = {"../../f", "..\\f", "..", ".profile", "a:b", "a\nb"};
    SbIdentity user                  = shop;
    for (int acted = 0; acted < 2; acted++) {
        const SbVerdict want = acted ? SB_ALLOW : SB_REFUSE;
        user.user_acted      = acted;
        CHECK(ask(&user, RM_CLIPBOARD_WRITE, &(RmText){S("x")}) == want);
        CHECK(ask(&user, RM_DOWNLOAD, &(RmDownload){S("https://a.example/f"), S("f")}) == want);
        for (size_t i = 0; i < ARRAY_LEN(names); i++)
            CHECK(ask(&user, RM_DOWNLOAD,
                      &(RmDownload){S("https://a.example/f"), str_c(names[i])}) == SB_REFUSE);
        CHECK(ask(&user, RM_DOWNLOAD, &(RmDownload){S("file:///f"), S("f")}) == SB_REFUSE);
    }
    CHECK(ask(&shop, RM_FRAME, &(RmFrame){0, 100, 50, 10, 10, 90, 40}) == SB_ALLOW);
    CHECK(ask(&shop, RM_FRAME, &(RmFrame){0, 100, 50, 11, 10, 90, 40}) == SB_END);
    CHECK(ask(&shop, RM_FRAME, &(RmFrame){0, 0, 0, 0, 0, 0, 0}) == SB_END);
    CHECK(ask(&shop, RM_ANSWER, &(RmAnswer){.ok = true}) == SB_END);
}

/**
 * Where a page may go by itself, whichever way it writes the address.
 * @return (void)
 */
static void test_navigate(void) {
    static const struct {
        const char* url;
        SbVerdict want;
    } rows[] = {{"https://bank.example/", SB_ALLOW},
                {"about:blank", SB_ALLOW},
                {"about:blank#a", SB_ALLOW},
                {"mailto:a@shop.example", SB_ALLOW},
                {"blob:https://shop.example/1", SB_ALLOW},
                {"blob:https://bank.example/1", SB_REFUSE},
                {"file:///etc/passwd", SB_REFUSE},
                {"about:settings", SB_REFUSE},
                {"ABOUT:settings", SB_REFUSE},
                {" about:settings", SB_REFUSE},
                {"abo\tut:settings", SB_REFUSE},
                {"about:blankets", SB_REFUSE},
                {"javascript:alert(1)", SB_REFUSE},
                {"data:text/html,x", SB_REFUSE}};

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        CHECK(ask(&shop, RM_NAVIGATE, &(RmUrl){str_c(rows[i].url)}) == rows[i].want);
    const SbIdentity file = {.site = S("file://"), .top_site = S("file://")};
    CHECK(ask(&file, RM_NAVIGATE, &(RmUrl){S("file:///tmp/b.html")}) == SB_ALLOW);
    CHECK(ask(&file, RM_NAVIGATE, &(RmUrl){S("data:text/html,x")}) == SB_REFUSE);
}

/**
 * Which bytes of other sites may enter a renderer.
 * @return (void)
 */
static void test_responses(void) {
    static const struct {
        const char *mime, *sniff, *bytes;
        bool want;
    } rows[] = {{"image/png", "", "\x89PNG", true},
                {"image/svg+xml", "", "<svg", true},
                {"text/javascript", "", "var a", true},
                {"text/css", "nosniff", "a{}", true},
                {"text/html", "", "<!doctype html><title>Your account", false},
                {"application/json", "", "{\"balance\": 5}", false},
                {"application/json", "nosniff", "x", false},
                {"text/plain", "", ")]}'\n[1]", false},
                {"text/plain", "", "  [1,2]", false},
                {"application/pdf", "", "%PDF-1.7", false},
                {"text/csv", "", "date,amount", false},
                {"application/x-protobuf", "", "\x08\x05", false},
                {"", "", "{ \"a\": 1}", false},
                {"text/plain", "", "function f() {}", true},
                {"application/octet-stream", "", "\x1A\x45\xDF\xA3", true}};

    for (int theirs = 0; theirs < 2; theirs++)
        for (size_t i = 0; i < ARRAY_LEN(rows); i++) {
            NetResponse r = {.type = RESP_OPAQUE};
            CHECK(url_parse(theirs ? S("https://bank.example/x") : S("https://img.shop.example/x"),
                            NULL, &r.raw_url));
            if (*rows[i].mime)
                headers_add(&r.raw_headers, S("content-type"), str_c(rows[i].mime));
            if (*rows[i].sniff)
                headers_add(&r.raw_headers, S("x-content-type-options"), str_c(rows[i].sniff));
            CHECK(broker_response_allowed(&shop, &r, str_c(rows[i].bytes)) ==
                  (!theirs || rows[i].want));
            r.type = RESP_CORS;
            CHECK(broker_response_allowed(&shop, &r, str_c(rows[i].bytes)));
            headers_free(&r.raw_headers);
            url_free(&r.raw_url);
        }
}

/**
 * Which documents share a process.
 * @return (void)
 */
static void test_table(void) {
    const Str a = S("https://a.example"), b = S("https://b.example");
    SbTable* t      = sandbox_table_new();
    SbProcess* same = sandbox_table_get(t, a, a, 1, false);
    CHECK(same && sandbox_table_get(t, a, a, 1, false) == same);
    CHECK_STR(sandbox_table_identity(t, same)->site, a);
    SbProcess* const rest[] = {
        sandbox_table_get(t, b, a, 1, false),     sandbox_table_get(t, b, b, 1, false),
        sandbox_table_get(t, a, b, 1, false),     sandbox_table_get(t, a, a, 2, false),
        sandbox_table_get(t, a, a, 1, true),      sandbox_table_get(t, S(""), a, 1, false),
        sandbox_table_get(t, S(""), a, 1, false),
    };
    for (size_t i = 0; i < ARRAY_LEN(rest); i++) {
        CHECK(rest[i] && rest[i] != same);
        for (size_t k = 0; k < i; k++)
            CHECK(rest[i] != rest[k] && sandbox_pid(rest[i]) != sandbox_pid(rest[k]));
    }
    CHECK(!str_eq(sandbox_table_identity(t, rest[5])->site,
                  sandbox_table_identity(t, rest[6])->site));
    sandbox_table_drop(t, same);
    CHECK(!sandbox_table_identity(t, same));
    CHECK(sandbox_table_get(t, a, a, 1, false) != NULL);
    sandbox_table_free(t);
    sandbox_cool();
}

/**
 * Run the tests.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    use_program(argv[0], "sandbox-probe-child");
    test_sites();
    test_fetch();
    test_rest();
    test_navigate();
    test_responses();
    test_table();
    TEST_DONE();
}
