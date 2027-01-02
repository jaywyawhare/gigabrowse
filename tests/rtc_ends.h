#ifndef RTC_ENDS_H
#define RTC_ENDS_H
#include "../src/rtc/internal.h"
#include <unistd.h>

typedef struct End {
    RtcLink* k;
    struct End* other;
    int candidates, hosts, gathered, open, messages, made, over, arriving, channels;
    int relayed, others;
    size_t bytes, sent;
    bool address_told;
    char last[64];
} End;

static void pump(End* e);

/**
 * RtcLink's news: the test looks by itself.
 * @param ud (void*)
 * @return (void)
 */
static inline void nothing(void* ud) { UNUSED(ud); }

/**
 * Let both ends work until something is so, or it takes too long.
 * @param e (End[2])
 * @param now (bool (*)(End* e)) what is waited for, NULL: only the time
 * @param ms (int)
 * @return (bool)
 */
static inline bool until(End e[2], bool (*now)(End* e), int ms) {
    const f64 end = now_ms() + ms;
    while (now_ms() < end) {
        pump(&e[0]);
        pump(&e[1]);
        if (now && now(e))
            return true;
        usleep(2000);
    }
    pump(&e[0]);
    pump(&e[1]);
    return !now || now(e);
}

/**
 * Tell whether both are connected.
 * @param e (End*)
 * @return (bool)
 */
static inline bool connected(End* e) {
    return rtc_dtls_state(e[0].k) == RTC_DTLS_CONNECTED &&
           rtc_dtls_state(e[1].k) == RTC_DTLS_CONNECTED;
}
#endif
