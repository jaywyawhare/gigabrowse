#include "../../src/shell/linux_app.h"
#include "../../src/shell/spell.h"
#include "../test.h"
#include <string.h>
#include <unistd.h>

static SpellSpan marks[8];
static size_t nmarks;

/**
 * Keep the spans the checker found.
 * @param ticket (u32)
 * @param bad (const SpellSpan*)
 * @param n (size_t)
 * @return (void)
 */
void spell_answer(u32 ticket, const SpellSpan* bad, size_t n) {
    UNUSED(ticket);
    nmarks = bad ? MIN(n, ARRAY_LEN(marks)) : 0;
    if (nmarks)
        memcpy(marks, bad, nmarks * sizeof *marks);
}

/**
 * Start the checker with the error stream held, and tell whether it stayed quiet.
 * @return (bool)
 */
static bool quiet_start(void) {
    int tube[2];
    char buf[512];
    if (pipe(tube))
        return false;
    const int saved = dup(STDERR_FILENO);
    dup2(tube[1], STDERR_FILENO);
    close(tube[1]);
    spell_linux_start();
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    size_t n = 0;
    for (;;) {
        const ssize_t got = read(tube[0], buf + n, sizeof buf - 1 - n);
        if (got <= 0)
            break;
        n += (size_t)got;
        if (n >= sizeof buf - 1)
            break;
    }
    close(tube[0]);
    buf[n] = 0;
    return !strstr(buf, "WARNING") && !strstr(buf, "enchant") && !strstr(buf, "Enchant");
}

/**
 * Check that a missing checker leaves pages unmarked, and that a present one marks a misspelling.
 * @return (int)
 */
int main(void) {
    char guesses[SPELL_GUESSES][SPELL_WORD];
    CHECK(!spell_source);
    CHECK(quiet_start());
    if (!spell_source) {
        CHECK(!spell_source);
        TEST_DONE();
    }
    CHECK(spell_source->check(1, S("hello there")));
    CHECK(nmarks == 0);
    CHECK(spell_source->check(2, S("The house xqzzv")));
    CHECK(nmarks == 1 && marks[0].a == 10 && marks[0].b == 15);
    CHECK(spell_source->guess(S("helo"), guesses, SPELL_GUESSES) > 0);
    spell_source->learn(S("qzxqzxq"));
    spell_source->ignore(S("zzzzqzx"));
    CHECK(spell_source->check(3, S("qzxqzxq zzzzqzx")));
    CHECK(nmarks == 0);
    TEST_DONE();
}
