#include "../rtc_ends.h"
#include "../test.h"
#include <unistd.h>

/**
 * Do what a page would do with the news of an end.
 * @param e (End*)
 * @return (void)
 */
static void pump(End* e) {
    RtcNews n;
    while (rtc_next(e->k, &n)) {
        const Str t = buf_str(&n.text);
        if (n.what == RTC_CANDIDATE) {
            e->hosts += str_ends(t, S("typ host"));
            CHECK(rtc_candidate(e->other->k, t));
        } else if (n.what == RTC_GATHERED) {
            e->gathered++;
            rtc_peer_done(e->other->k);
        } else if (n.what == RTC_CHANNEL_OPEN)
            e->open++;
        else if (n.what == RTC_MESSAGE)
            e->messages++;
        buf_free(&n.text);
    }
}

/**
 * Tell whether the channel is open and the message has come.
 * @param e (End*)
 * @return (bool)
 */
static bool heard(End* e) { return e[0].open && e[1].messages >= 1; }

/**
 * Check that two datagram sockets on this computer can talk.
 * @return (void)
 */
static void udp(void) {
    RtcAddr a = {0}, b = {0}, from = {0};
    f64 ago = 0;
    char got[16];
    CHECK(rtc_addr_parse(S("127.0.0.1"), 0, &a) && rtc_addr_parse(S("127.0.0.1"), 0, &b));
    const int fa = rtc_udp_new(&a), fb = rtc_udp_new(&b);
    CHECK(fa >= 0 && fb >= 0 && a.port && b.port);
    CHECK(rtc_udp_send(fa, &b, S("hello")));
    RtcWait w = {.fd = fb};
    rtc_wait(&w, 1, 500);
    CHECK(rtc_udp_get(fb, got, sizeof got, &from, &ago) == 5);
    CHECK_STR(str_n(got, 5), S("hello"));
    CHECK(from.family == 4 && from.port == a.port);
    os_sock_close(fa);
    os_sock_close(fb);
}

/**
 * Hear that a name is ready.
 * @param ud (void*)
 * @param name (Str)
 * @param ok (bool)
 * @return (void)
 */
static void named(void* ud, Str name, bool ok) {
    UNUSED(name);
    *(bool*)ud = ok;
}

/**
 * Check that a host address can be given a name of mDNS and found again.
 * @return (void)
 */
static void names(void) {
    RtcAddr own = {0}, found[4];
    bool ok     = false;
    CHECK(rtc_addr_parse(S("127.0.0.1"), 0, &own));
    RtcNames* n = names_new(&own, S("gigabrowse-test.local"), named, &ok);
    CHECK(n != NULL);
    if (!n)
        return;
    for (int i = 0; i < 50 && !ok; i++) {
        RtcWait w = {.fd = names_fd(n)};
        rtc_wait(&w, 1, 20);
        if (w.ready)
            names_run(n);
    }
    CHECK(ok);
    CHECK(rtc_lookup("gigabrowse-test.local", 4, found, 4) >= 1);
    CHECK(found[0].family == 4 && found[0].ip[0] == 127);
    names_free(n);
}

/**
 * Make two ends that know of each other what a description would say.
 * @param e (End[2])
 * @return (void)
 */
static void meet(End e[2]) {
    RtcIdentity* c[2];
    RtcGather g = {0};
    snprintf(g.toward, sizeof g.toward, "localhost");
    for (int i = 0; i < 2; i++) {
        c[i]   = rtc_identity_new();
        e[i]   = (End){.other = &e[!i]};
        e[i].k = rtc_new(c[i], nothing, NULL);
    }
    for (int i = 0; i < 2; i++) {
        Buf name = {0}, password = {0}, print = {0};
        rtc_credentials(e[!i].k, &name, &password);
        rtc_identity_print(c[!i], &print);
        rtc_lead(e[i].k, i == 0);
        rtc_gather(e[i].k, &g);
        rtc_peer(e[i].k, buf_str(&name), buf_str(&password), false);
        rtc_fingerprint(e[i].k, S("sha-256"), buf_str(&print));
        rtc_begin(e[i].k, i == 0);
        buf_free(&name);
        buf_free(&password);
        buf_free(&print);
    }
    rtc_identity_unref(c[0]);
    rtc_identity_unref(c[1]);
}

/**
 * Check that two local peers connect and pass a message.
 * @return (void)
 */
static void peers(void) {
    End e[2];
    meet(e);
    rtc_messages(e[0].k, 5000);
    rtc_messages(e[1].k, 5000);
    rtc_channel_open(e[0].k,
                     &(RtcChannel){.id = 0, .ordered = true, .lifetime = -1, .label = S("x")});
    CHECK(until(e, connected, 10000));
    CHECK(e[0].hosts >= 1 && e[1].hosts >= 1);
    rtc_channel_send(e[0].k, 0, S("hi"), false);
    CHECK(until(e, heard, 30000));
    rtc_free(e[0].k);
    rtc_free(e[1].k);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    udp();
    names();
    peers();
    TEST_DONE();
}
