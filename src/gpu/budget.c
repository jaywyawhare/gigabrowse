#include "budget.h"

/**
 * Begin to count the time of a submission.
 * @param b (GpuBudget*)
 * @param chip (const GpuTimed*)
 * @param ms (f64) how long it may take
 * @return (void)
 */
void gpu_budget_start(GpuBudget* b, const GpuTimed* chip, f64 ms) {
    *b = (GpuBudget){.chip = chip, .until = chip->now(chip->ud) + ms};
}

/**
 * Give the chip what was written and wait for it, but no longer than the submission may take.
 * @param b (GpuBudget*)
 * @return (bool) false: the submission is to end here, late or because the chip says so
 */
bool gpu_budget_piece(GpuBudget* b) {
    const GpuTimed* t = b->chip;
    void* piece       = t->commit(t->ud);
    GpuPiece is       = GPU_PIECE_DONE;
    while (piece && (is = t->look(t->ud, piece)) == GPU_PIECE_RUNS && t->now(t->ud) <= b->until)
        t->nap(t->ud);
    b->late = is == GPU_PIECE_RUNS || is == GPU_PIECE_LATE || t->now(t->ud) > b->until;
    return is == GPU_PIECE_DONE && !b->late;
}
