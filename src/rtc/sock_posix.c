#include "relay.h"
#include "net.h"
#include "os.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { MAX_WAITS = 32 };

typedef union SockAddr {
    struct sockaddr any;
    struct sockaddr_in four;
    struct sockaddr_in6 six;
} SockAddr;

/**
 * Write an address as the system wants it.
 * @param a (const RtcAddr*)
 * @param out (SockAddr*)
 * @return (socklen_t)
 */
static socklen_t sock_addr(const RtcAddr* a, SockAddr* out) {
    *out = (SockAddr){0};
    if (a->family == 4) {
        out->four = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(a->port)};
        memcpy(&out->four.sin_addr, a->ip, 4);
        return sizeof out->four;
    }
    out->six = (struct sockaddr_in6){.sin6_family = AF_INET6, .sin6_port = htons(a->port)};
    memcpy(&out->six.sin6_addr, a->ip, 16);
    return sizeof out->six;
}

/**
 * Read an address of the system.
 * @param a (const SockAddr*)
 * @return (RtcAddr)
 */
static RtcAddr rtc_addr(const SockAddr* a) {
    RtcAddr out = {.family = a->any.sa_family == AF_INET ? 4 : 6};
    out.port    = ntohs(out.family == 4 ? a->four.sin_port : a->six.sin6_port);
    if (out.family == 4)
        memcpy(out.ip, &a->four.sin_addr, 4);
    else
        memcpy(out.ip, &a->six.sin6_addr, 16);
    return out;
}

/**
 * Make a socket that never waits and that no child inherits.
 * @param family (int)
 * @param type (int)
 * @return (int) -1 when that is not possible
 */
static int sock_new(int family, int type) {
    const int fd = socket(family == 4 ? AF_INET : AF_INET6, type, 0);
    if (fd >= 0) {
        fcntl(fd, F_SETFL, O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    return fd;
}

/**
 * Write an IP address without its port.
 * @param a (const RtcAddr*)
 * @param out (char[48])
 * @return (void)
 */
void rtc_addr_text(const RtcAddr* a, char out[48]) {
    if (!inet_ntop(a->family == 6 ? AF_INET6 : AF_INET, a->ip, out, 48))
        out[0] = 0;
}

/**
 * Tell whether calls are not made, and why.
 * @param gate (struct NetGate*) of this process; NULL where the sockets are opened elsewhere
 * @return (RtcShut)
 */
RtcShut rtc_blocked(struct NetGate* gate) {
    if (rtc_else)
        return rtc_else->blocked();
    return net_gate_shut(gate) ? RTC_SHUT_PROXY : RTC_SHUT_NOT;
}

/**
 * Look a name up; may take long.
 * @param host (const char*)
 * @param family (int) 0: either. For names of mDNS the one that it has not takes seconds
 * @param out (RtcAddr*) without ports
 * @param max (int)
 * @return (int) how many
 */
int rtc_lookup(const char* host, int family, RtcAddr* out, int max) {
    if (rtc_else)
        return rtc_else->lookup(host, family, out, max);
#ifdef __linux__
    if (str_ends(str_c(host), S(".local")))
        return names_lookup(host, family, out, max);
#endif
    const struct addrinfo hints = {.ai_socktype = SOCK_DGRAM,
                                   .ai_family   = family == 4   ? AF_INET
                                                  : family == 6 ? AF_INET6
                                                                : AF_UNSPEC};
    struct addrinfo* all        = NULL;
    int n                       = 0;
    if (getaddrinfo(host, NULL, &hints, &all))
        return 0;
    for (const struct addrinfo* a = all; a && n < max; a = a->ai_next)
        if (a->ai_family == AF_INET || a->ai_family == AF_INET6) {
            SockAddr found = {0};
            memcpy(&found, a->ai_addr, MIN((size_t)a->ai_addrlen, sizeof found));
            out[n++] = rtc_addr(&found);
        }
    freeaddrinfo(all);
    return n;
}

/**
 * Find the address that packets to a place leave from; nothing is sent.
 * @param to (const RtcAddr*)
 * @param own (RtcAddr*) without a port
 * @return (bool) false when no way leads there
 */
bool rtc_route(const RtcAddr* to, RtcAddr* own) {
    if (rtc_else)
        return rtc_else->route(to, own);
    SockAddr a;
    RtcAddr there = *to;
    there.port    = 9;
    socklen_t n   = sock_addr(&there, &a);
    const int fd  = sock_new(to->family, SOCK_DGRAM);
    const bool ok = fd >= 0 && !connect(fd, &a.any, n) && !getsockname(fd, &a.any, &n);
    if (fd >= 0)
        close(fd);
    if (ok)
        *own = rtc_addr(&a);
    own->port = 0;
    return ok;
}

/**
 * Open a socket for datagrams.
 * @param own (RtcAddr*) where; gets the port
 * @return (int) -1 when that is not possible
 */
int rtc_udp_new(RtcAddr* own) {
    if (rtc_else)
        return rtc_else->udp_new(own);
    SockAddr a;
    socklen_t n    = sock_addr(own, &a);
    const int room = 1 << 20;
    const int fd   = sock_new(own->family, SOCK_DGRAM);
    if (fd < 0)
        return -1;
    if (bind(fd, &a.any, n) || getsockname(fd, &a.any, &n)) {
        close(fd);
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &room, sizeof room);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
    setsockopt(fd, SOL_SOCKET, SO_TIMESTAMP, &(int){1}, sizeof(int));
    *own = rtc_addr(&a);
    return fd;
}

/**
 * Send a datagram.
 * @param fd (int)
 * @param to (const RtcAddr*) of the family of the socket
 * @param packet (Str)
 * @return (bool)
 */
bool rtc_udp_send(int fd, const RtcAddr* to, Str packet) {
    if (rtc_else)
        return rtc_else->udp_send(fd, to, packet);
    SockAddr a;
    const socklen_t n = sock_addr(to, &a);
    return sendto(fd, packet.p, packet.n, 0, &a.any, n) > 0;
}

/**
 * Take a datagram that has come.
 * @param fd (int)
 * @param b (char*)
 * @param cap (size_t)
 * @param from (RtcAddr*)
 * @param ago (f64*) ms since it came: who reads may be late
 * @return (ptrdiff_t) its size; RTC_NOTHING, or RTC_BROKEN when nothing will come any more
 */
ptrdiff_t rtc_udp_get(int fd, char* b, size_t cap, RtcAddr* from, f64* ago) {
    if (rtc_else)
        return rtc_else->udp_get(fd, b, cap, from, ago);
    SockAddr a = {0};
    _Alignas(struct cmsghdr) char extra[CMSG_SPACE(sizeof(struct timeval))];
    struct iovec into = {b, cap};
    struct msghdr m   = {.msg_name       = &a,
                         .msg_namelen    = sizeof a,
                         .msg_iov        = &into,
                         .msg_iovlen     = 1,
                         .msg_control    = extra,
                         .msg_controllen = sizeof extra};
    const ssize_t got = recvmsg(fd, &m, 0);
    *ago              = 0;
    if (got < 0)
        return errno == ENOTCONN || errno == EBADF || errno == EPIPE ? RTC_BROKEN : RTC_NOTHING;
    *from = rtc_addr(&a);
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        struct timeval t;
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_TIMESTAMP)
            continue;
        memcpy(&t, CMSG_DATA(c), sizeof t);
        const f64 late = wall_ms() - ((f64)t.tv_sec * 1000 + (f64)t.tv_usec / 1000);
        *ago           = late > 0 && late < 1000 ? late : 0;
    }
    return got;
}

/**
 * Begin a connection by TCP.
 * @param own (const RtcAddr*) from there; its port is not used
 * @param server (const RtcAddr*)
 * @return (int) -1 when that is not possible
 */
int rtc_tcp_new(const RtcAddr* own, const RtcAddr* server) {
    if (rtc_else)
        return rtc_else->tcp_new(own, server);
    SockAddr from, to;
    RtcAddr any = *own;
    any.port    = 0;
    if (own->family != server->family)
        return -1;
    const socklen_t n = sock_addr(&any, &from);
    const int fd      = sock_new(own->family, SOCK_STREAM);
    if (fd < 0)
        return -1;
    sock_addr(server, &to);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
    if (!bind(fd, &from.any, n) && (!connect(fd, &to.any, n) || errno == EINPROGRESS))
        return fd;
    close(fd);
    return -1;
}

/**
 * Tell how a connection that was begun stands.
 * @param fd (int)
 * @return (int) 1: it is there; 0: not yet; -1: it failed
 */
int rtc_tcp_state(int fd) {
    struct pollfd p = {.fd = fd, .events = POLLOUT};
    int error       = 0;
    socklen_t n     = sizeof error;
    if (poll(&p, 1, 0) <= 0)
        return 0;
    if (rtc_else)
        return p.revents & (POLLERR | POLLHUP) ? -1 : 1;
    return getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) || error ? -1 : 1;
}

/**
 * Wait until something can be done.
 * @param w (RtcWait*) ready is set
 * @param n (int) MAX_WAITS at most
 * @param ms (f64)
 * @return (void)
 */
void rtc_wait(RtcWait* w, int n, f64 ms) {
    struct pollfd p[MAX_WAITS];
    n = MIN(n, MAX_WAITS);
    for (int i = 0; i < n; i++)
        p[i] = (struct pollfd){w[i].fd, (short)(POLLIN | (w[i].write ? POLLOUT : 0)), 0};
    const bool any = poll(p, (nfds_t)n, ms > 60000 ? 60000 : ms > 0 ? (int)ceil(ms) : 0) > 0;
    for (int i = 0; i < n; i++)
        w[i].ready = any && p[i].revents;
}
