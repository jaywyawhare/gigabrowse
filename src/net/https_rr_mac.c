#include "http.h"
#include <dns_sd.h>
#include <poll.h>

struct HttpsRr {
    DNSServiceRef ref;
    f64 asked;
    HttpsRrFn got;
    void* ud;
    bool over, heard;
};

/**
 * Pass on one record (DNSServiceQueryRecordReply).
 * @param ref (DNSServiceRef)
 * @param flags (DNSServiceFlags)
 * @param interface (uint32_t)
 * @param err (DNSServiceErrorType)
 * @param name (const char*)
 * @param type (uint16_t)
 * @param class (uint16_t)
 * @param n (uint16_t)
 * @param data (const void*)
 * @param ttl (uint32_t)
 * @param ud (void*) HttpsRr
 * @return (void)
 */
static void reply(DNSServiceRef ref, DNSServiceFlags flags, uint32_t interface,
                  DNSServiceErrorType err, const char* name, uint16_t type, uint16_t class,
                  uint16_t n, const void* data, uint32_t ttl, void* ud) {
    HttpsRr* q = ud;
    if (err || type == kDNSServiceType_HTTPS) {
        q->over  = !(flags & kDNSServiceFlagsMoreComing);
        q->heard = !err || err == kDNSServiceErr_NoSuchRecord || err == kDNSServiceErr_NoSuchName;
    }
    if (!err && type == kDNSServiceType_HTTPS && (flags & kDNSServiceFlagsAdd) && q->got)
        q->got(q->ud, str_n(data, n));
}

/**
 * Ask for the HTTPS records of a host, without waiting for them.
 * @param host (const char*)
 * @return (HttpsRr*) NULL when that is not possible
 */
HttpsRr* https_rr_ask(const char* host) {
    HttpsRr* q = xcalloc(1, sizeof *q);
    q->asked   = now_ms();
    if (DNSServiceQueryRecord(&q->ref, kDNSServiceFlagsReturnIntermediates, 0, host,
                              kDNSServiceType_HTTPS, kDNSServiceClass_IN, reply, q)) {
        free(q);
        return NULL;
    }
    return q;
}

/**
 * Wait for the records, hand them over and free the question.
 * @param q (HttpsRr*) NULL is allowed
 * @param wait_ms (int) since the question
 * @param got (HttpsRrFn) NULL only frees
 * @param ud (void*)
 * @return (bool) true: the name server has said what there is
 */
bool https_rr_take(HttpsRr* q, int wait_ms, HttpsRrFn got, void* ud) {
    if (!q)
        return false;
    q->got = got;
    q->ud  = ud;
    while (got && !q->over) {
        struct pollfd p = {DNSServiceRefSockFD(q->ref), POLLIN, 0};
        f64 left        = MAX(q->asked + wait_ms - now_ms(), 0);
        if (poll(&p, 1, (int)left) != 1 || DNSServiceProcessResult(q->ref))
            break;
    }
    const bool heard = q->over && q->heard;
    DNSServiceRefDeallocate(q->ref);
    free(q);
    return heard;
}
