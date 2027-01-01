#ifndef PACED_H
#define PACED_H
#include "../../src/engine/internal.h"

static f64 g_paced;

/**
 * Browser.paint_clock of a test.
 * @return (f64) ms
 */
static f64 paced_clock(void) { return g_paced; }

/**
 * Have the next paintings of a browser be a time after those before, however long the machine takes
 * for them. The clock starts well behind, so what is due by it is due at once for the loop.
 * @param b (Browser*)
 * @param ms (f64)
 * @return (void)
 */
static inline void paint_later(Browser* b, f64 ms) {
    if (!b->paint_clock) {
        g_paced        = now_ms() - 60000;
        b->paint_clock = paced_clock;
    }
    g_paced += ms;
}
#endif
