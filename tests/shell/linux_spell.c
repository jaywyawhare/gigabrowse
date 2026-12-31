#include "../../src/shell/linux_app.h"
#include "../../src/shell/spell.h"
#include "../test.h"

/**
 * Check that a missing checker leaves pages unmarked, and that a present one answers.
 * @return (int)
 */
int main(void) {
    char guesses[SPELL_GUESSES][SPELL_WORD];
    CHECK(!spell_source);
    spell_linux_start();
    if (!spell_source) {
        CHECK(!spell_source);
        TEST_DONE();
    }
    CHECK(spell_source->check(1, S("hello there")));
    CHECK(spell_source->guess(S("helo"), guesses, SPELL_GUESSES) > 0);
    spell_source->learn(S("qzxqzxq"));
    spell_source->ignore(S("zzzzqzx"));
    CHECK(spell_source->check(2, S("qzxqzxq zzzzqzx")));
    TEST_DONE();
}
