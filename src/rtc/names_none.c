#include "relay.h"

/**
 * Refuse.
 * @param a (const RtcAddr*)
 * @param name (Str)
 * @param done (void (*)(void* ud, Str name, bool ok))
 * @param ud (void*)
 * @return (RtcNames*) NULL
 */
RtcNames* names_new(const RtcAddr* a, Str name, void (*done)(void* ud, Str name, bool ok),
                    void* ud) {
    if (rtc_else)
        return rtc_else->name_new(a, name, done, ud);
    UNUSED(a);
    UNUSED(name);
    UNUSED(done);
    UNUSED(ud);
    return NULL;
}

/**
 * Not reached: there are no names.
 * @param n (const RtcNames*)
 * @return (int)
 */
int names_fd(const RtcNames* n) { return rtc_else ? rtc_else->name_fd(n) : -1; }

/**
 * Not reached: there are no names.
 * @param n (RtcNames*)
 * @return (bool) false
 */
bool names_run(RtcNames* n) { return rtc_else && rtc_else->name_run(n); }

/**
 * Do nothing: there are no names.
 * @param n (RtcNames*)
 * @return (void)
 */
void names_free(RtcNames* n) {
    if (rtc_else)
        rtc_else->name_free(n);
}

/**
 * Look a name of mDNS up: none here.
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
