#include "../test.h"
#include "unicode.h"

/**
 * Return a word with hyphens at all places it may be divided, in a buffer that the next call uses.
 * @param lang (const char*)
 * @param word (const char*)
 * @return (Str)
 */
static Str divided(const char* lang, const char* word) {
    static Buf out;
    u8 at[256];
    const UcHyphens* h = uc_hyphens(str_c(lang));
    const Str w        = str_c(word);
    out.n              = 0;
    if (!h)
        return S("no patterns");
    uc_hyphenate(h, w, 0, 0, at);
    for (size_t i = 0; i < w.n; i++) {
        if (at[i])
            buf_putc(&out, '-');
        buf_putc(&out, w.p[i]);
    }
    return buf_str(&out);
}

/**
 * Check that a word is divided as expected.
 * @param lang (const char*)
 * @param word (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void word_is(const char* lang, const char* word, const char* want) {
    const Str got = divided(lang, word);
    if (!str_eq(got, str_c(want)))
        fprintf(stderr, "%s %s: %.*s, not %s\n", lang, word, (int)got.n, got.p, want);
    CHECK(str_eq(got, str_c(want)));
}

/**
 * Check words of several languages.
 * @return (void)
 */
static void words(void) {
    word_is("en", "hyphenation", "hy-phen-ation");
    word_is("en-US", "associate", "as-so-ciate");
    word_is("en", "table", "ta-ble");
    word_is("en", "project", "project");
    word_is("en", "HYPHENATION", "HY-PHEN-ATION");
    word_is("tr", "merhaba", "mer-ha-ba");
    word_is("tr", "İstanbul", "İs-tan-bul");
    word_is("tr", "şiirler", "şi-ir-ler");
    word_is("hu", "asztalok", "asz-ta-lok");
    word_is("en-GB", "hyphenation", "hy-phen-a-tion");
    word_is("de", "Silbentrennung", "Sil-ben-tren-nung");
    word_is("de-AT", "Donaudampfschifffahrt", "Do-nau-dampf-schiff-fahrt");
    word_is("de", "Größe", "Grö-ße");
    word_is("fr", "développement", "dé-ve-lop-pe-ment");
    word_is("es", "carretera", "ca-rre-te-ra");
    word_is("it", "biblioteca", "bi-blio-te-ca");
    word_is("pt-BR", "computador", "com-pu-ta-dor");
    word_is("nl", "lettergrepen", "let-ter-gre-pen");
    word_is("pl", "komputer", "kom-pu-ter");
    word_is("uk", "програма", "про-гра-ма");
    word_is("xx", "program", "no patterns");
    word_is("", "program", "no patterns");
    word_is("english", "program", "no patterns");
    CHECK(uc_hyphens(S("nb")) == uc_hyphens(S("nn-NO")) && uc_hyphens(S("nb")));
}

/**
 * Check the least numbers of letters beside a hyphen.
 * @return (void)
 */
static void limits(void) {
    u8 at[16];
    uc_hyphenate(uc_hyphens(S("en")), S("hyphenation"), 3, 3, at);
    CHECK(!at[2] && at[6]);
    uc_hyphenate(uc_hyphens(S("en")), S("hyphenation"), 2, 6, at);
    CHECK(at[2] && !at[6]);
    uc_hyphenate(uc_hyphens(S("en")), S("hyphenation"), 1000000, 2, at);
    CHECK(!at[2] && !at[6]);
}

/**
 * Hyphenate words made of random letters of several lengths and scripts.
 * @return (void)
 */
static void hostile(void) {
    static const u32 bases[] = {'a', 'A', 0xE0, 0x130, 0x3B1, 0x410, 0x1E9E, 0x4E00, 0x1F600};
    static const char* const langs[] = {"en", "de", "bg", "no", "el", "fr"};
    u32 seed                         = 1;
    for (int round = 0; round < 30000; round++) {
        Buf w       = {0};
        const int n = (int)(seed >> 8) % (round % 50 ? 24 : 400);
        for (int i = 0; i < n; i++) {
            char c[4];
            seed = seed * 1103515245u + 12345;
            buf_puts(&w, str_n(c, (size_t)utf8_put(c, bases[(seed >> 16) % ARRAY_LEN(bases)] +
                                                          (seed >> 20) % 26)));
        }
        u8* at = xmalloc(w.n + 1);
        uc_hyphenate(uc_hyphens(str_c(langs[round % 6])), buf_str(&w), 0, 0, at);
        for (size_t i = 0; i < w.n; i++)
            if (at[i])
                CHECK(i && ((u8)w.p[i] & 0xC0) != 0x80);
        free(at);
        buf_free(&w);
        seed = seed * 1103515245u + 12345;
    }
}

/**
 * Test hyphenation.
 * @return (int)
 */
int main(void) {
    words();
    limits();
    hostile();
    TEST_DONE();
}
