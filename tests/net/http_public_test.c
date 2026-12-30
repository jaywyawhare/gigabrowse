#include "http_server.h"

/**
 * The document's own end arrived.
 * @param b (Str)
 * @return (bool)
 */
static bool ends_with_html(Str b) {
    b = str_trim(b);
    if (b.n > 3 && str_eq(str_sub(b, b.n - 3, b.n), S("-->"))) {
        size_t i = b.n;
        while (i-- > 0 && !str_starts(str_sub(b, i, b.n), S("<!--"))) {
        }
        b = str_trim(str_sub(b, 0, i == SIZE_MAX ? 0 : i));
    }
    return b.n > 7 && str_ieq(str_sub(b, b.n - 7, b.n), S("</html>"));
}

/**
 * Describe a navigation with cookies that bypasses the cache.
 * @param url (Str)
 * @return (NetFetch)
 */
static NetFetch nav(Str url) {
    return (NetFetch){.url   = url,
                      .mode  = MODE_NAVIGATE,
                      .cred  = CRED_INCLUDE,
                      .dest  = S("document"),
                      .cache = CACHE_NO_STORE};
}

/**
 * Fetch public pages when GIGABROWSE_ONLINE is set; otherwise, or without a network, it only says
 * so.
 * @return (int)
 */
int main(void) {
    if (!getenv("GIGABROWSE_ONLINE")) {
        printf("%s: skipped, set GIGABROWSE_ONLINE=1 to visit public sites\n", __FILE__);
        return 0;
    }
    Net* n = net_new(&(NetConfig){0});
    Res r  = get(n, nav(S("https://example.com/")));
    if (r.err[0]) {
        printf("%s: skipped, no network (%s)\n", __FILE__, r.err);
        res_free(&r);
        net_free(n);
        return 0;
    }
    CHECK(r.status == 200 && r.type == RESP_BASIC);
    CHECK(str_find(buf_str(&r.body), S("Example Domain")) > 0);
    CHECK(ends_with_html(buf_str(&r.body)));
    res_free(&r);

    static const struct {
        const char* url;
        size_t least;
    } pages[] = {{"http://example.com/", 300},
                 {"https://en.wikipedia.org/wiki/HTTP/2", 100000},
                 {"https://en.wikipedia.org/wiki/World_War_II", 1000000},
                 {"https://github.com/", 100000},
                 {"https://www.cloudflare.com/", 100000}};

    Res all[ARRAY_LEN(pages)] = {0};
    for (size_t i = 0; i < ARRAY_LEN(pages); i++)
        res_start(n, nav(str_c(pages[i].url)), &all[i]);
    for (size_t i = 0; i < ARRAY_LEN(pages); i++) {
        Res* x = &all[i];
        if (!res_spin(n, &x->done, 30000)) {
            net_cancel(x->r);
            snprintf(x->err, sizeof x->err, "no end after 30 s");
        }
        Str enc = headers_get(&x->h, S("content-encoding"));
        printf("  %s: %d, %zu bytes, " STR_FMT " %s\n", pages[i].url, x->status, x->body.n,
               STR_ARG(enc), x->err);
        CHECK(!x->err[0] && x->status == 200 && x->body.n >= pages[i].least);
        CHECK(ends_with_html(buf_str(&x->body)));
        CHECK(utf8_valid(buf_str(&x->body)));
        res_free(x);
    }
    net_free(n);
    TEST_DONE();
}
