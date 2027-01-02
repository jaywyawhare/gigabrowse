#ifndef QUIC_KIT_H
#define QUIC_KIT_H
#include "../../src/net/quic.c"
#include "h3_server.h"

/**
 * Make a network without a thread, which would see what comes to the sockets and use a connection
 * that the test has freed.
 * @return (Net*)
 */
static Net* kit_net(void) {
    static const NetElsewhere nowhere;
    Net* n  = net_new(&(NetConfig){.insecure_test_mode = true, .elsewhere = &nowhere});
    n->loop = os_loop_new();
    CHECK(n->loop != NULL);
    return n;
}

/**
 * Free such a network.
 * @param n (Net*)
 * @return (void)
 */
__attribute__((unused)) static void kit_net_free(Net* n) {
    conn_tls_free(n);
    os_loop_free(n->loop);
    net_free(n);
}

/**
 * Begin a connection to a port of this machine; its first packets go out.
 * @param n (Net*) of kit_net
 * @param g (Group*)
 * @param port (int)
 * @return (Conn*)
 */
static Conn* kit_open(Net* n, Group* g, int port) {
    Conn* c        = xcalloc(1, sizeof *c);
    *c             = (Conn){.net = n, .g = g, .fd = -1, .tls = true, .quic = true, .naddrs = 1};
    c->addrs       = xcalloc(1, sizeof *c->addrs);
    c->deadline    = INFINITY;
    g->nconnecting = 1;
    CHECK(os_addr_parse("127.0.0.1", &c->addrs[0]));
    c->addrs[0].port = (u16)port;
    quic_connect(c);
    return c;
}

/**
 * Have the handshake over, with limits as a server could have set them.
 * @param c (Conn*)
 * @param limits (const QuicLimits*)
 * @return (void)
 */
static void kit_shake(Conn* c, const QuicLimits* limits) {
    static const char key[32];
    c->q->shook = c->q->heard = true;
    c->q->peer                = *limits;
    CHECK(quic_keys_set(&c->q->tx[QK_APP], 0x1301, str_n(key, sizeof key), true));
    h3_shook(c, false);
}

/**
 * Free a connection.
 * @param c (Conn*)
 * @return (void)
 */
static void kit_close(Conn* c) {
    h3_free(c->h3);
    quic_free(c->q, false);
    SSL_free(c->ssl);
    if (c->fd >= 0)
        close(c->fd);
    offer_forget(c->g);
    free(c->addrs);
    free(c);
}
#endif
