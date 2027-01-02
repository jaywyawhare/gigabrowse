#include "genlib.h"

static const struct {
    const char *tag, *file;
} languages[] = {{"bg", "bg"},       {"da", "da"},    {"de", "de-1996"}, {"el", "el-monoton"},
                 {"en-gb", "en-gb"}, {"en", "en-us"}, {"es", "es"},      {"et", "et"},
                 {"fr", "fr"},       {"hu", "hu"},    {"it", "it"},      {"lt", "lt"},
                 {"nl", "nl"},       {"no", "no"},    {"pl", "pl"},      {"pt", "pt"},
                 {"sk", "sk"},       {"sl", "sl"},    {"uk", "uk"}};

enum { COLUMNS = 96 };

/**
 * Return the text without comments, which start at a percent sign.
 * @param text (Str)
 * @return (Str)
 */
static Str uncommented(Str text) {
    Buf out     = {0};
    Split lines = gen_split(text);
    for (Str line; gen_line(&lines, &line);) {
        const ptrdiff_t at = str_find_ch(line, '%');
        buf_puts(&out, at < 0 ? line : str_sub(line, 0, (size_t)at));
        buf_putc(&out, '\n');
    }
    return buf_str(&out);
}

/**
 * Return what stands in the braces of a command; empty when the file does not use it.
 * @param text (Str)
 * @param command (Str)
 * @return (Str)
 */
static Str argument(Str text, Str command) {
    const ptrdiff_t at = str_find(text, command);
    if (at < 0)
        return S("");
    const Str rest = str_sub(text, (size_t)at + command.n, text.n);
    return str_sub(rest, 0, (size_t)str_find_ch(rest, '}'));
}

/**
 * Append a word to the string literals of a language.
 * @param out (Buf*)
 * @param word (Str)
 * @param column (int*)
 * @return (void)
 */
static void put_word(Buf* out, Str word, int* column) {
    if (*column + (int)word.n + 1 > COLUMNS) {
        buf_puts(out, S("\"\n    \""));
        *column = 5;
    }
    buf_puts(out, word);
    buf_putc(out, ' ');
    *column += (int)word.n + 1;
}

/**
 * Turn a word of the list of exceptions into a pattern that outweighs all others.
 * @param word (Str) with a hyphen where it may be divided
 * @return (Str)
 */
static Str exception(Str word) {
    Buf p = {0};
    buf_putc(&p, '.');
    for (size_t i = 0; i < word.n; i++) {
        const bool cut = word.p[i] == '-';
        i += cut;
        if (i && ((u8)word.p[i] & 0xC0) != 0x80)
            buf_putc(&p, cut ? '9' : '8');
        buf_putc(&p, word.p[i]);
    }
    buf_putc(&p, '.');
    return buf_str(&p);
}

/**
 * Return a number of the hyphenmins in the head of a file: the least letters beside a hyphen.
 * @param text (Str)
 * @param side (Str) "left:" or "right:"
 * @return (int)
 */
static int least(Str text, Str side) {
    const ptrdiff_t from = str_find(text, S("hyphenmins:"));
    const Str rest       = str_sub(text, (size_t)MAX(from, 0), text.n);
    const ptrdiff_t set  = str_find(rest, S("typesetting:"));
    const Str mins       = str_sub(rest, set >= 0 && set < 100 ? (size_t)set : 0, rest.n);
    const ptrdiff_t at   = str_find(mins, side);
    if (from < 0 || at < 0)
        panic("no hyphenmins");
    return atoi(mins.p + at + side.n);
}

/**
 * Append the row of one language.
 * @param out (Buf*)
 * @param tag (const char*)
 * @param text (Str)
 * @return (void)
 */
static void put_language(Buf* out, const char* tag, Str text) {
    buf_printf(out, "    {\"%s\", %d, %d,\n    \"", tag, least(text, S("left:")),
               least(text, S("right:")));
    int column     = 5;
    const Str tex  = uncommented(text);
    const Str of[] = {argument(tex, S("\\patterns{")), argument(tex, S("\\hyphenation{"))};
    for (int k = 0; k < 2; k++)
        for (size_t i = 0; i < of[k].n;) {
            size_t end = i;
            while (end < of[k].n && !ch_ws(of[k].p[end]))
                end++;
            if (end > i) {
                const Str word = str_sub(of[k], i, end);
                put_word(out, k ? exception(word) : word, &column);
            }
            i = end + 1;
        }
    buf_puts(out, S("\"},\n"));
}

/**
 * Append the row of Turkish, made here from how it is spelled: a word is divided by its syllables,
 * before a consonant that a vowel follows and between two vowels.
 * @param out (Buf*)
 * @return (void)
 */
static void put_turkish(Buf* out) {
    static const char* const vowels[]     = {"a", "e", "ı", "i", "o", "ö", "u", "ü", "â", "î", "û"};
    static const char* const consonants[] = {"b", "c", "ç", "d", "f", "g", "ğ", "h", "j", "k", "l",
                                             "m", "n", "p", "r", "s", "ş", "t", "v", "y", "z"};

    buf_puts(out, S("    {\"tr\", 2, 2,\n    \""));
    int column = 5;
    for (size_t v = 0; v < ARRAY_LEN(vowels); v++) {
        char word[16];
        for (size_t i = 0; i < ARRAY_LEN(consonants); i++) {
            snprintf(word, sizeof word, "1%s%s", consonants[i], vowels[v]);
            put_word(out, str_c(word), &column);
        }
        for (size_t i = 0; i < ARRAY_LEN(vowels); i++) {
            snprintf(word, sizeof word, "%s1%s", vowels[v], vowels[i]);
            put_word(out, str_c(word), &column);
        }
    }
    buf_puts(out, S("\"},\n"));
}

/**
 * Write the patterns as tables in C.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    if (argc != 3)
        panic("usage: gen_hyphen FOLDER out.c");
    Buf out = {0};
    buf_puts(&out, S("/* Generated by tools/gen_hyphen.c from hyph-utf8, "
                     "https://github.com/hyphenation/tex-hyphen, and for Turkish by the generator "
                     "itself; terms "
                     "in src/shell/credits.c. */\n"
                     "#include \"hyphen.h\"\n\n/* clang-format off */\n"
                     "const HyphenSource hyphen_sources[] = {\n"));
    for (size_t i = 0; i < ARRAY_LEN(languages); i++) {
        char path[1024];
        snprintf(path, sizeof path, "%s/hyph-%s.tex", argv[1], languages[i].file);
        put_language(&out, languages[i].tag, gen_read(path));
    }
    put_turkish(&out);
    buf_puts(&out, S("};\n/* clang-format on */\n\nconst int nhyphen_sources = "
                     "ARRAY_LEN(hyphen_sources);\n"));
    if (!file_write(argv[2], buf_str(&out)))
        panic("cannot write %s", argv[2]);
    return 0;
}
