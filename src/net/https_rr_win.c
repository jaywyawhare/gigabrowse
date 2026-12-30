#include "http.h"

/**
 * Ask for the HTTPS records of a host.
 * @param host (const char*)
 * @return (HttpsRr*) always NULL
 */
HttpsRr* https_rr_ask(const char* host) {
    UNUSED(host);
    return NULL;
}

/**
 * Hand over the records.
 * @param q (HttpsRr*)
 * @param wait_ms (int)
 * @param got (HttpsRrFn)
 * @param ud (void*)
 * @return (bool) false
 */
bool https_rr_take(HttpsRr* q, int wait_ms, HttpsRrFn got, void* ud) {
    UNUSED(q);
    UNUSED(wait_ms);
    UNUSED(got);
    UNUSED(ud);
    return false;
}
