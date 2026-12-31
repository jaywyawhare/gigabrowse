#include "relay.h"
#include <arpa/inet.h>
#include <dns_sd.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>

struct RtcNames {
    DNSServiceRef ref;
    char name[80];
    void (*done)(void* ud, Str name, bool ok);
    void* ud;
};

/**
 * Find the interface that has an address.
 * @param a (const RtcAddr*)
 * @return (u32) its number; 0 when none has
 */
static u32 interface_of(const RtcAddr* a) {
    struct ifaddrs* all = NULL;
    u32 found           = 0;
    if (getifaddrs(&all))
        return 0;
    for (const struct ifaddrs* i = all; i && !found; i = i->ifa_next) {
        const struct sockaddr* s   = i->ifa_addr;
        const struct in6_addr* six = s && s->sa_family == AF_INET6
                                         ? &((const struct sockaddr_in6*)(const void*)s)->sin6_addr
                                         : NULL;
        const struct in_addr* four = s && s->sa_family == AF_INET
                                         ? &((const struct sockaddr_in*)(const void*)s)->sin_addr
                                         : NULL;
        if ((a->family == 6 && six && !memcmp(six, a->ip, 16)) ||
            (a->family == 4 && four && !memcmp(four, a->ip, 4)))
            found = i->ifa_flags & IFF_LOOPBACK ? kDNSServiceInterfaceIndexLocalOnly
                                                : if_nametoindex(i->ifa_name);
    }
    freeifaddrs(all);
    return found;
}

/**
 * DNSServiceRegisterRecordReply.
 * @param ref (DNSServiceRef)
 * @param record (DNSRecordRef)
 * @param flags (DNSServiceFlags)
 * @param err (DNSServiceErrorType)
 * @param ud (void*) RtcNames
 * @return (void)
 */
static void on_done(DNSServiceRef ref, DNSRecordRef record, DNSServiceFlags flags,
                    DNSServiceErrorType err, void* ud) {
    RtcNames* n = ud;
    UNUSED(ref);
    UNUSED(record);
    UNUSED(flags);
    if (n->done)
        n->done(n->ud, str_c(n->name), !err);
    n->done = NULL;
}

/**
 * Give an address a name.
 * @param a (const RtcAddr*)
 * @param name (Str) ends in ".local"
 * @param done (void (*)(void* ud, Str name, bool ok))
 * @param ud (void*)
 * @return (RtcNames*) NULL when that is not possible
 */
RtcNames* names_new(const RtcAddr* a, Str name, void (*done)(void* ud, Str name, bool ok),
                    void* ud) {
    if (rtc_else)
        return rtc_else->name_new(a, name, done, ud);
    RtcNames* n = xcalloc(1, sizeof *n);
    DNSRecordRef record;
    const u32 at = interface_of(a);
    n->done      = done;
    n->ud        = ud;
    snprintf(n->name, sizeof n->name, STR_FMT, STR_ARG(name));
    if (!at || DNSServiceCreateConnection(&n->ref)) {
        free(n);
        return NULL;
    }
    if (DNSServiceRegisterRecord(n->ref, &record, kDNSServiceFlagsKnownUnique, at, n->name,
                                 a->family == 6 ? kDNSServiceType_AAAA : kDNSServiceType_A,
                                 kDNSServiceClass_IN, a->family == 6 ? 16 : 4, a->ip, 120, on_done,
                                 n)) {
        names_free(n);
        return NULL;
    }
    return n;
}

/**
 * Return a descriptor to wait on.
 * @param n (const RtcNames*)
 * @return (int)
 */
int names_fd(const RtcNames* n) {
    return rtc_else ? rtc_else->name_fd(n) : DNSServiceRefSockFD(n->ref);
}

/**
 * Hear what the system has to say; the descriptor is readable.
 * @param n (RtcNames*)
 * @return (bool) false when the service has ended: the descriptor stays readable for ever
 */
bool names_run(RtcNames* n) {
    if (rtc_else)
        return rtc_else->name_run(n);
    if (!DNSServiceProcessResult(n->ref))
        return true;
    if (n->done)
        n->done(n->ud, str_c(n->name), false);
    n->done = NULL;
    return false;
}

/**
 * Take the name back.
 * @param n (RtcNames*) NULL is allowed
 * @return (void)
 */
void names_free(RtcNames* n) {
    if (rtc_else) {
        rtc_else->name_free(n);
        return;
    }
    if (!n)
        return;
    DNSServiceRefDeallocate(n->ref);
    free(n);
}

/**
 * Look a name of mDNS up: the system resolver does that here.
 * @param host (const char*)
 * @param family (int)
 * @param out (RtcAddr*)
 * @param max (int)
 * @return (int) 0
 */
int names_lookup(const char* host, int family, RtcAddr* out, int max) {
    UNUSED(host);
    UNUSED(family);
    UNUSED(out);
    UNUSED(max);
    return 0;
}
