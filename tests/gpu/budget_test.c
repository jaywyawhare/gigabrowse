#include "../../src/gpu/budget.h"
#include <stdio.h>

static int fails;

/**
 * Count and print a check that did not hold.
 * @param ok (bool)
 * @param what (const char*)
 * @return (void)
 */
static void check(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL %s\n", what);
        fails++;
    }
}

typedef struct Fake {
    f64 now, ready, takes;
    int commits;
    GpuPiece end;
} Fake;

/**
 * Return the time of the fake clock.
 * @param ud (void*) Fake
 * @return (f64)
 */
static f64 now(void* ud) { return ((Fake*)ud)->now; }

/**
 * Begin a piece that ends after its time.
 * @param ud (void*) Fake
 * @return (void*)
 */
static void* commit(void* ud) {
    Fake* f  = ud;
    f->ready = f->now + f->takes;
    f->commits++;
    return f;
}

/**
 * Tell whether the piece has ended.
 * @param ud (void*) Fake
 * @param piece (void*)
 * @return (GpuPiece)
 */
static GpuPiece look(void* ud, void* piece) {
    const Fake* f = ud;
    return f->now < f->ready ? GPU_PIECE_RUNS : f->end;
}

/**
 * Let a millisecond of the fake clock pass.
 * @param ud (void*) Fake
 * @return (void)
 */
static void nap(void* ud) { ((Fake*)ud)->now++; }

/**
 * Submit pieces of one length until the budget ends the work.
 * @return (int)
 */
int main(void) {
    static const struct {
        const char* what;
        f64 takes;
        GpuPiece end;
        int pieces, commits;
        bool ok, late;
        f64 most;
    } cases[] = {{"quick pieces all run", 10, GPU_PIECE_DONE, 5, 5, true, false, 50},
                 {"the sum of pieces is counted", 900, GPU_PIECE_DONE, 9, 3, false, true, 2001},
                 {"a piece that never ends is left", 1e12, GPU_PIECE_DONE, 9, 1, false, true, 2001},
                 {"an error ends the work", 10, GPU_PIECE_FAILED, 9, 1, false, false, 10},
                 {"a timeout of the chip is late", 10, GPU_PIECE_LATE, 9, 1, false, true, 10}};

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        Fake f               = {.takes = cases[i].takes, .end = cases[i].end};
        const GpuTimed timed = {&f, now, commit, look, nap};
        GpuBudget b;
        bool ok = true;
        gpu_budget_start(&b, &timed, SUBMIT_MS_MAX);
        for (int n = 0; n < cases[i].pieces && ok; n++)
            ok = gpu_budget_piece(&b);
        check(ok == cases[i].ok && b.late == cases[i].late && f.commits == cases[i].commits &&
                  f.now <= cases[i].most,
              cases[i].what);
    }
    printf("budget: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
