#include "../test.h"
#include "../../src/shell/dex_classes.h"

/**
 * Read a little-endian word of a dex file.
 * @param d (const u8*)
 * @param at (size_t)
 * @return (u32)
 */
static u32 word(const u8* d, size_t at) {
    return (u32)d[at] | (u32)d[at + 1] << 8 | (u32)d[at + 2] << 16 | (u32)d[at + 3] << 24;
}

/**
 * Walk the type lists as Android's verifier does, one after another, and check that every list a
 * prototype or a class points at is one of them.
 * @param d (const u8*)
 * @param n (size_t)
 * @return (void)
 */
static void sound(const u8* d, size_t n) {
    u32 map = word(d, 0x34), types = word(d, 0x40), sum_a = 1, sum_b = 0;
    u32 lists[64], made = 0;
    CHECK(!memcmp(d, "dex\n035", 8) && word(d, 32) == n);
    for (size_t i = 12; i < n; i++) {
        sum_a = (sum_a + d[i]) % 65521;
        sum_b = (sum_b + sum_a) % 65521;
    }
    CHECK(word(d, 8) == (sum_b << 16 | sum_a));
    for (u32 i = 0; i < word(d, map); i++) {
        size_t item = map + 4 + i * 12, at = word(d, item + 8);
        if ((word(d, item) & 0xffff) != 0x1001)
            continue;
        for (u32 k = 0; k < word(d, item + 4) && made < ARRAY_LEN(lists); k++) {
            u32 size;
            at   = (at + 3) & ~(size_t)3;
            size = word(d, at);
            CHECK(size < types && at + 4 + 2 * size <= n);
            if (size >= types || at + 4 + 2 * size > n)
                return;
            for (u32 t = 0; t < size; t++)
                CHECK((u32)(d[at + 4 + 2 * t] | d[at + 5 + 2 * t] << 8) < types);
            lists[made++] = (u32)at;
            at += 4 + 2 * size;
        }
    }
    for (u32 i = 0; i < word(d, 0x48) + word(d, 0x60); i++) {
        bool proto = i < word(d, 0x48), found;
        u32 want   = proto ? word(d, word(d, 0x4c) + 12 * i + 8)
                           : word(d, word(d, 0x64) + 32 * (i - word(d, 0x48)) + 12);
        found      = !want;
        for (u32 k = 0; k < made; k++)
            found |= lists[k] == want;
        CHECK(found);
    }
}

/**
 * The classes that the Android app loads at run time are files its verifier takes.
 * @return (int)
 */
int main(void) {
    sound(DEX, sizeof DEX);
    sound(SESSION_DEX, sizeof SESSION_DEX);
    TEST_DONE();
}
