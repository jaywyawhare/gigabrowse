#include "http_server.h"
#include "apart.h"

static Srv four, six;

/**
 * Listen on a loopback address, at the port of the other server if there is one.
 * @param s (Srv*)
 * @param v6 (bool)
 * @param port (int) 0 for any
 * @return (bool)
 */
static bool listen_on(Srv* s, bool v6, int port) {
    OsAddr a = {.ip = {127, 0, 0, 1}, .v6 = v6, .port = (u16)port};
    if (v6) {
        memset(a.ip, 0, sizeof a.ip);
        a.ip[15] = 1;
    }
    *s = (Srv){.serve = serve_http};
    pthread_mutex_init(&s->mu, NULL);
    s->fd   = os_listen(&a);
    s->port = a.port;
    return s->fd >= 0 && !pthread_create(&s->t, NULL, srv_main, s);
}

/**
 * Ask for a page on a new connection, below a site.
 * @param n (Net*)
 * @param site (const char*)
 * @return (void)
 */
static void visit(Net* n, const char* site) {
    Res x = get(n, (NetFetch){.url        = U("http://localhost:%d/r?h=Connection:close", six.port),
                              .origin     = str_c(site),
                              .top_origin = str_c(site),
                              .mode       = MODE_NO_CORS,
                              .cache      = CACHE_NO_STORE,
                              .cred       = CRED_INCLUDE});
    CHECK(x.raw == 200);
    res_free(&x);
}

/**
 * Check that a server is asked over the kind of address that worked before, that this is not known
 * below another site, and is over when the user clears what sites know.
 * @return (int)
 */
int main(void) {
    apart_begin();
    if (!listen_on(&six, true, 0)) {
        printf("no IPv6 on this machine\n");
        return 0;
    }
    Net* n = net_new(&(NetConfig){.insecure_test_mode = true});
    visit(n, "http://a.test");
    CHECK(listen_on(&four, false, six.port));
    for (int i = 0; i < 3; i++)
        visit(n, "http://a.test");
    CHECK(srv_count(&six, "/r") == 4 && srv_count(&four, "/r") == 0);
    visit(n, "http://b.test");
    CHECK(srv_count(&four, "/r") == 1);
    shutdown(six.fd, SHUT_RDWR);
    os_sock_close(six.fd);
    for (int i = 0; i < 2; i++)
        visit(n, "http://a.test");
    CHECK(srv_count(&four, "/r") == 3);
    net_free(n);
    TEST_DONE();
}
