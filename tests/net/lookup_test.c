#include "ech_keys.h"
#include <netdb.h>
#include <netinet/in.h>
#include <time.h>
#ifndef __APPLE__
#include <sys/syscall.h>
#include <unistd.h>
#endif

enum {
    HOSTS       = 24,
    SILENCE_MS  = 400,
    BOUND_MS    = 300,
    HOP_MS      = 100,
    STUCK_MS    = 3000,
    PAST_TTL_MS = 61000
};

enum { RECORD, SILENT, ALIAS, MOVED };

static atomic_int asked, taken, waiting, most;
static atomic_int mode, hop, given, early, shown, hidden;
static atomic_bool entered, gate, over, stuck, found;
static atomic_int moved_port, moved_to;
static atomic_long skew_ms;
static struct sockaddr_in here = {.sin_family = AF_INET};
static Buf ech_list, new_list;

struct HttpsRr {
    bool kept;
};

#ifdef __APPLE__
/**
 * Run the clock of the network ahead, in the place of the function of the system.
 * @param id (clockid_t)
 * @return (__uint64_t)
 */
__uint64_t clock_gettime_nsec_np(clockid_t id) {
    struct timespec t;
    clock_gettime(id, &t);
    return (__uint64_t)t.tv_sec * 1000000000 + (__uint64_t)t.tv_nsec +
           (__uint64_t)atomic_load(&skew_ms) * 1000000;
}
#else
/**
 * Run the clock of the network ahead, in the place of the function of the system.
 * @param id (clockid_t)
 * @param t (struct timespec*)
 * @return (int)
 */
int clock_gettime(clockid_t id, struct timespec* t) {
    int r = (int)syscall(SYS_clock_gettime, id, t);
    if (!r && id == CLOCK_MONOTONIC)
        t->tv_sec += atomic_load(&skew_ms) / 1000;
    return r;
}
#endif

/**
 * Find every name on this machine, in the place of the function of the system; the name of the
 * other endpoint takes long while stuck.
 * @param host (const char*)
 * @param service (const char*)
 * @param hints (const struct addrinfo*)
 * @param res (struct addrinfo**)
 * @return (int)
 */
int getaddrinfo(const char* host, const char* service, const struct addrinfo* hints,
                struct addrinfo** res) {
    if (str_starts(str_c(host), S("edge."))) {
        for (int i = 0; i < STUCK_MS && atomic_load(&stuck); i++)
            os_sleep(1);
        atomic_store(&found, true);
    }
    here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    *res                 = xcalloc(1, sizeof **res);
    (*res)->ai_family    = AF_INET;
    (*res)->ai_addr      = (struct sockaddr*)&here;
    (*res)->ai_addrlen   = sizeof here;
    return 0;
}

/**
 * Free what getaddrinfo made.
 * @param res (struct addrinfo*)
 * @return (void)
 */
void freeaddrinfo(struct addrinfo* res) { free(res); }

/**
 * Count a question.
 * @param host (const char*)
 * @return (HttpsRr*)
 */
HttpsRr* https_rr_ask(const char* host) {
    atomic_fetch_add(&asked, 1);
    HttpsRr* q = xcalloc(1, sizeof *q);
    q->kept    = strstr(host, "kept.example.com") != NULL;
    return q;
}

/**
 * Answer for kept.example.com as mode says: keys at the gate, never, an alias, another endpoint.
 * @param wait_ms (int)
 * @param got (HttpsRrFn)
 * @param ud (void*)
 * @return (bool)
 */
static bool take_kept(int wait_ms, HttpsRrFn got, void* ud) {
    atomic_store(&given, wait_ms);
    atomic_store(&entered, true);
    Buf rr     = {0};
    bool heard = false;
    if (atomic_load(&mode) == SILENT)
        os_sleep(wait_ms);
    else if (atomic_load(&mode) == MOVED) {
        int port = atomic_load(&moved_port);
        buf_put(&rr, "\0\1\4edge\4kept\7example\3com\0\0\3\0\2", 29);
        buf_put(&rr, (u8[]){(u8)(port >> 8), (u8)port, 0, 5}, 4);
        buf_put(&rr, (u8[]){(u8)(new_list.n >> 8), (u8)new_list.n}, 2);
        buf_puts(&rr, buf_str(&new_list));
        heard = true;
    } else if (atomic_load(&mode) == ALIAS) {
        if (!atomic_fetch_add(&hop, 1)) {
            os_sleep(HOP_MS);
            buf_put(&rr, "\0\0\5alias\4kept\7example\3com\0", 26);
            heard = true;
        }
    } else {
        while (!atomic_load(&gate))
            os_sleep(1);
        buf_put(&rr, "\0\1\0\0\5", 5);
        buf_put(&rr, (u8[]){(u8)(ech_list.n >> 8), (u8)ech_list.n}, 2);
        buf_puts(&rr, buf_str(&ech_list));
        heard = true;
    }
    if (rr.n)
        got(ud, buf_str(&rr));
    atomic_store(&over, atomic_load(&mode) != ALIAS || !rr.n);
    buf_free(&rr);
    return heard;
}

/**
 * Take the record of kept.example.com; every other question waits in vain and is counted.
 * @param q (HttpsRr*)
 * @param wait_ms (int)
 * @param got (HttpsRrFn)
 * @param ud (void*)
 * @return (bool)
 */
bool https_rr_take(HttpsRr* q, int wait_ms, HttpsRrFn got, void* ud) {
    if (!q)
        return false;
    bool heard = false;
    if (got && q->kept)
        heard = take_kept(wait_ms, got, ud);
    else if (got) {
        int k = atomic_fetch_add(&waiting, 1) + 1, old = atomic_load(&most);
        while (k > old && !atomic_compare_exchange_weak(&most, &old, k)) {
        }
        os_sleep(SILENCE_MS);
        atomic_fetch_sub(&waiting, 1);
    }
    free(q);
    atomic_fetch_add(&taken, 1);
    return heard;
}

/**
 * Note whether a hello came before the record was over, and whether it shows the name.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_peek(Peer* p) {
    char hello[8192];
    size_t n = 0;
    while (n < 5 || n < 5u + ((u8)hello[3] << 8 | (u8)hello[4])) {
        int got = peer_read(p, hello + n, sizeof hello - n);
        if (got <= 0)
            return;
        n += (size_t)got;
    }
    if (!atomic_load(&over))
        atomic_fetch_add(&early, 1);
    bool named = str_find(str_n(hello, n), S("kept.example.com")) >= 0;
    atomic_fetch_add(named ? &shown : &hidden, 1);
}

/**
 * Note a connection to the other endpoint, then look at its hello.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_moved(Peer* p) {
    atomic_fetch_add(&moved_to, 1);
    serve_peek(p);
}

/**
 * Forget what has been seen, and let the answers of the past expire.
 * @param as (int) how the record answers from now on
 * @return (void)
 */
static void next_round(int as) {
    atomic_fetch_add(&skew_ms, PAST_TTL_MS);
    atomic_store(&mode, as);
    atomic_store(&hop, 0);
    atomic_store(&given, -1);
    atomic_store(&early, 0);
    atomic_store(&shown, 0);
    atomic_store(&hidden, 0);
    atomic_store(&entered, false);
    atomic_store(&over, false);
    atomic_store(&gate, false);
    atomic_store(&found, false);
    atomic_store(&moved_to, 0);
}

/**
 * Tell whether the DNS cache of a network with one host has keys for it.
 * @param n (Net*)
 * @return (bool)
 */
static bool has_keys(Net* n) {
    for (size_t i = 0; i < n->dns.cap; i++)
        if (n->dns.ents[i].used) {
            Group g = {.dns_key = n->dns.ents[i].key};
            Conn c  = {.g = &g};
            return dns_ech(n, &c).n > 0;
        }
    return false;
}

/**
 * Tell whether connections to the origin itself would use these keys.
 * @param n (Net*) with one host
 * @param list (const Buf*)
 * @return (bool)
 */
static bool keys_are(Net* n, const Buf* list) {
    for (size_t i = 0; i < n->dns.cap; i++)
        if (n->dns.ents[i].used) {
            Group g = {.dns_key = n->dns.ents[i].key};
            Conn c  = {.g = &g};
            return str_eq(dns_ech(n, &c), str_n(list->p, list->n));
        }
    return false;
}

/**
 * Check that a connection to a site with known keys waits for its record, but not past the bound.
 * @return (void)
 */
static void test_kept(void) {
    Srv s;
    srv_start(&s, serve_peek, NULL);
    OSSL_ECHSTORE* keys = make_keys(&ech_list);
    Net* n              = net_new(&(NetConfig){0});
    const bool never    = false;
    NetFetch f          = {.url  = U("https://kept.example.com:%d/", s.port),
                           .mode = MODE_NAVIGATE,
                           .dest = S("document")};
    Res r               = {0};

    atomic_store(&gate, true);
    res_start(n, f, &r);
    CHECK(res_spin(n, &r.done, 15000));
    for (f64 end = now_ms() + 15000; !has_keys(n) && now_ms() < end;)
        res_spin(n, &never, 5);
    CHECK(has_keys(n));
    res_free(&r);

    next_round(RECORD);
    r = (Res){0};
    res_start(n, f, &r);
    for (f64 end = now_ms() + 15000; !atomic_load(&entered) && now_ms() < end;)
        res_spin(n, &never, 5);
    res_spin(n, &never, 200);
    CHECK(atomic_load(&entered) && !atomic_load(&early));
    atomic_store(&gate, true);
    CHECK(res_spin(n, &r.done, 15000));
    CHECK(atomic_load(&hidden) > 0 && !atomic_load(&shown) && !atomic_load(&early));
    CHECK(atomic_load(&given) > 0 && atomic_load(&given) <= BOUND_MS);
    res_free(&r);

    for (int as = SILENT; as <= ALIAS; as++) {
        next_round(as);
        r = (Res){0};
        res_start(n, f, &r);
        CHECK(res_spin(n, &r.done, 15000));
        CHECK(atomic_load(&hidden) > 0 && !atomic_load(&shown) && !atomic_load(&early));
        CHECK(atomic_load(&given) <= (as == ALIAS ? BOUND_MS - HOP_MS : BOUND_MS));
        res_free(&r);
    }
    CHECK(atomic_load(&hop) == 2);

    OSSL_ECHSTORE* later = make_keys(&new_list);
    Srv other;
    srv_start(&other, serve_moved, NULL);
    atomic_store(&moved_port, other.port);
    for (int turn = 0; turn < 3; turn++) {
        next_round(MOVED);
        atomic_store(&stuck, turn != 1);
        r = (Res){0};
        res_start(n, f, &r);
        CHECK(res_spin(n, &r.done, 15000));
        CHECK(atomic_load(&found) == (turn == 1));
        CHECK(atomic_load(&hidden) > 0 && !atomic_load(&shown));
        CHECK((atomic_load(&moved_to) > 0) == (turn == 1));
        if (turn != 1)
            CHECK(keys_are(n, turn ? &new_list : &ech_list));
        res_free(&r);
        atomic_store(&stuck, false);
        for (f64 end = now_ms() + 15000; !atomic_load(&found) && now_ms() < end;)
            res_spin(n, &never, 5);
    }
    srv_stop(&other);
    OSSL_ECHSTORE_free(later);
    buf_free(&new_list);
    net_free(n);
    srv_stop(&s);
    OSSL_ECHSTORE_free(keys);
    buf_free(&ech_list);
}

/**
 * Load something from many hosts, and leave while questions are open.
 * @return (int)
 */
int main(void) {
    Srv s;
    srv_start(&s, serve_http, NULL);
    Net* n       = net_new(&(NetConfig){0});
    Res r[HOSTS] = {0};
    for (int i = 0; i < HOSTS; i++)
        res_start(n,
                  (NetFetch){.url  = U("http://h%d.example.com:%d/resp?body=ok", i, s.port),
                             .mode = MODE_NAVIGATE,
                             .dest = S("document")},
                  &r[i]);
    for (int i = 0; i < HOSTS; i++) {
        CHECK(res_spin(n, &r[i].done, 15000));
        CHECK_STR(buf_str(&r[i].body), S("ok"));
        res_free(&r[i]);
    }
    CHECK(atomic_load(&asked) == HOSTS);
    CHECK(atomic_load(&most) <= 2);
    CHECK(atomic_load(&taken) < HOSTS);
    net_free(n);
    for (int i = 0; i < 100 && atomic_load(&taken) < HOSTS; i++)
        os_sleep(20);
    CHECK(atomic_load(&taken) == HOSTS);
    srv_stop(&s);
    test_kept();
    SRV_CHECKS();
    TEST_DONE();
}
