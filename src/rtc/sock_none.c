#include "relay.h"
#include "net.h"
#include "os.h"

/**
 * Write an IP address without its port.
 * @param a (const RtcAddr*)
 * @param out (char[48])
 * @return (void)
 */
void rtc_addr_text(const RtcAddr* a, char out[48]) {
    UNUSED(a);
    out[0] = 0;
}

/**
 * Look a name up.
 * @param host (const char*)
 * @param family (int)
 * @param out (RtcAddr*)
 * @param max (int)
 * @return (int) 0
 */
int rtc_lookup(const char* host, int family, RtcAddr* out, int max) {
    UNUSED(host);
    UNUSED(family);
    UNUSED(out);
    UNUSED(max);
    return 0;
}

/**
 * Find the address that packets to a place leave from.
 * @param to (const RtcAddr*)
 * @param own (RtcAddr*)
 * @return (bool) false
 */
bool rtc_route(const RtcAddr* to, RtcAddr* own) {
    UNUSED(to);
    UNUSED(own);
    return false;
}

/**
 * Tell whether calls are not made, and why.
 * @param gate (struct NetGate*) of this process; NULL where the sockets are opened elsewhere
 * @return (RtcShut)
 */
RtcShut rtc_blocked(struct NetGate* gate) {
    return net_gate_shut(gate) ? RTC_SHUT_PROXY : RTC_SHUT_NOT;
}

/**
 * Open a socket for datagrams.
 * @param own (RtcAddr*)
 * @return (int) -1
 */
int rtc_udp_new(RtcAddr* own) {
    UNUSED(own);
    return -1;
}

/**
 * Send a datagram.
 * @param fd (int)
 * @param to (const RtcAddr*)
 * @param packet (Str)
 * @return (bool) false
 */
bool rtc_udp_send(int fd, const RtcAddr* to, Str packet) {
    UNUSED(fd);
    UNUSED(to);
    UNUSED(packet);
    return false;
}

/**
 * Take a datagram that has come.
 * @param fd (int)
 * @param b (char*)
 * @param cap (size_t)
 * @param from (RtcAddr*)
 * @param ago (f64*)
 * @return (ptrdiff_t) RTC_BROKEN
 */
ptrdiff_t rtc_udp_get(int fd, char* b, size_t cap, RtcAddr* from, f64* ago) {
    UNUSED(fd);
    UNUSED(b);
    UNUSED(cap);
    UNUSED(from);
    UNUSED(ago);
    return RTC_BROKEN;
}

/**
 * Begin a connection by TCP.
 * @param own (const RtcAddr*)
 * @param server (const RtcAddr*)
 * @return (int) -1
 */
int rtc_tcp_new(const RtcAddr* own, const RtcAddr* server) {
    UNUSED(own);
    UNUSED(server);
    return -1;
}

/**
 * Tell how a connection that was begun stands.
 * @param fd (int)
 * @return (int) -1
 */
int rtc_tcp_state(int fd) {
    UNUSED(fd);
    return -1;
}

/**
 * Wait until the thread is woken: there is nothing else.
 * @param w (RtcWait*)
 * @param n (int)
 * @param ms (f64)
 * @return (void)
 */
void rtc_wait(RtcWait* w, int n, f64 ms) {
    for (int i = 0; i < n; i++)
        w[i].ready = false;
    w[0].ready = os_bell_wait(w[0].fd, CLAMP(ms, 0, 60000));
}

const RtcElsewhere* rtc_else;

/**
 * Not possible here: a renderer has no calls.
 * @param out (IpcHandle*)
 * @param gate (struct NetGate*)
 * @return (bool) false
 */
bool rtc_relay(IpcHandle* out, struct NetGate* gate) {
    UNUSED(out);
    UNUSED(gate);
    return false;
}

/**
 * Not possible here.
 * @param open (IpcHandle (*)(void))
 * @return (void)
 */
void rtc_elsewhere(IpcHandle (*open)(void)) { UNUSED(open); }
