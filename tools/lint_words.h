#ifndef LINT_WORDS_H
#define LINT_WORDS_H

#define WORDS_BASELINE_PATH "tools/lint_words_baseline.h"

typedef struct WordsLimit {
    Str file;
    int texts;
} WordsLimit;

typedef struct Texts {
    Map known;
    VEC(WordsLimit) limits;
} Texts;

static const char* const wordless[] = {
    "popular",    "credits",   "standins",    "scriptlet",  "softkey",     "selftest",
    "drive",      "ctap",      "ext_",        "filter",     "linux_ax",    "linux_proxy",
    "appicon",    "debugport", "import_read", "sqlite",     "plat_null",   "resume",
    "ranges",     "webax",     "live_net",    "agents_t",   "agents_door", "keydown",
    "crash",      "capture_",  "encode_",     "shell/dev_", "shell/heads", "palette_words",
    "shell/seek", "translate_net", "services_linux", "nowplaying_linux", "android"};

/**
 * Append what a literal stands for, in small letters; a macro of a format becomes that format.
 * @param token (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void put_literal(Str token, Buf* out) {
    if (str_eq(token, S("STR_FMT")))
        buf_puts(out, S("%.*s"));
    if (str_eq(token, S("APP_NAME")))
        buf_puts(out, S("gigabrowse"));
    if (token.p[0] != '"')
        return;
    for (size_t i = 1; i + 1 < token.n; i++) {
        char c = token.p[i];
        if (c == '\\' && token.p[i + 1] == 'x' && i + 3 < token.n) {
            c = (char)strtol((char[]){token.p[i + 2], token.p[i + 3], 0}, NULL, 16);
            i += 3;
        } else if (c == '\\') {
            c = token.p[++i];
            c = c == 'n' ? '\n' : c;
        }
        buf_putc(out, (char)ch_lower((u8)c));
    }
}

/**
 * Collect the texts that have translations, and the limits of the files.
 * @param sources (const SourceVec*)
 * @return (Texts)
 */
static Texts read_texts(const SourceVec* sources) {
    static int yes;
    Texts texts = {0};
    Buf key = {0}, old = {0};
    for (size_t i = 0; i < sources->n; i++) {
        const Source* source = &sources->p[i];
        for (size_t k = 1; k < source->tokens.n; k++) {
            const Token* t = &source->tokens.p[k];
            if (!str_starts(str_c(source->path), S("src/words/")))
                break;
            if (t->kind != TOK_STRING)
                continue;
            if (t[-1].kind != TOK_STRING)
                key.n = 0;
            put_literal(t->text, &key);
            map_set(&texts.known, buf_str(&key), &yes);
        }
    }
    const TokenVec rows =
        file_read(WORDS_BASELINE_PATH, &old) ? scan(buf_str(&old)) : (TokenVec){0};
    for (size_t i = 0; i + 2 < rows.n; i++)
        if (rows.p[i].kind == TOK_STRING && rows.p[i + 2].kind == TOK_NUMBER)
            vec_push(&texts.limits, (WordsLimit){str_sub(rows.p[i].text, 1, rows.p[i].text.n - 1),
                                                 atoi(rows.p[i + 2].text.p)});
    return texts;
}

/**
 * Tell whether a literal reads like a text for people: words with spaces, or one with a capital.
 * @param first (Str) its first token, for the capital
 * @param s (Str) in small letters
 * @return (bool)
 */
static bool is_text(Str first, Str s) {
    bool spaced = false;
    for (size_t i = 0; i < s.n; i++) {
        if (strchr("{}<>=;_\\", s.p[i]))
            return false;
        spaced |= i + 2 < s.n && s.p[i + 1] == ' ' && (ch_alpha(s.p[i]) || s.p[i] == ',') &&
                  ch_alpha(s.p[i + 2]);
    }
    const ptrdiff_t dot = str_find_ch(s, '.');
    if (str_find(s, S("://")) >= 0 || (dot > 0 && str_find_ch(s, ' ') < 0))
        return false;
    return spaced || (first.n > 4 && first.p[1] >= 'A' && first.p[1] <= 'Z' && first.p[2] >= 'a' &&
                      first.p[2] <= 'z');
}

/**
 * Return how many tokens follow in the same call when one writes to the log, which no user reads.
 * @param tokens (const TokenVec*)
 * @param i (size_t)
 * @return (size_t) 0 for all else
 */
static size_t log_length(const TokenVec* tokens, size_t i) {
    size_t n = 0;
    if (tokens->p[i].kind == TOK_STRING || !str_starts(tokens->p[i].text, S("LOG")))
        return 0;
    while (i + n + 1 < tokens->n && !token_is(&tokens->p[i + n], ";"))
        n++;
    return n;
}

/**
 * Count the texts of a file that no table has, and report them when there are more than before.
 * @param report (Report*) NULL: only count
 * @param source (const Source*)
 * @param texts (const Texts*)
 * @return (int)
 */
static int check_words(Report* report, const Source* source, const Texts* texts) {
    const Str path = str_c(source->path);
    int found = 0, limit = 0;
    Buf text = {0};
    if (!str_starts(path, S("src/shell/")) || str_ends(path, S(".h")))
        return 0;
    for (size_t i = 0; i < ARRAY_LEN(wordless); i++)
        if (str_find(path, str_c(wordless[i])) >= 0)
            return 0;
    for (size_t i = 0; i < texts->limits.n; i++)
        if (str_eq(texts->limits.p[i].file, path))
            limit = texts->limits.p[i].texts;
    if (report && check_words(NULL, source, texts) <= limit)
        return 0;
    for (size_t i = 0; i < source->tokens.n; i++) {
        const Token* first = &source->tokens.p[i];
        i += log_length(&source->tokens, i);
        if (first->kind != TOK_STRING || str_starts(first->text, S("\"btn ")))
            continue;
        text.n = 0;
        if (i && str_eq(first[-1].text, S("STR_FMT")))
            buf_puts(&text, S("%.*s"));
        for (; i < source->tokens.n; i++) {
            const Token* t = &source->tokens.p[i];
            if (t->kind != TOK_STRING && !str_eq(t->text, S("STR_FMT")) &&
                !str_eq(t->text, S("APP_NAME")))
                break;
            put_literal(t->text, &text);
        }
        const Str dots = S("\xE2\x80\xA6"), s = buf_str(&text);
        if (!is_text(first->text, s) || map_has(&texts->known, s) ||
            (str_ends(s, dots) && map_has(&texts->known, str_sub(s, 0, s.n - dots.n))))
            continue;
        found++;
        if (report)
            finding(report, source, first->line, RULE_WORDS,
                    "\"%.*s\" is in no table of src/words (%d such texts were known here)",
                    STR_ARG(str_cut(s, 60)), limit);
    }
    buf_free(&text);
    return found;
}

/**
 * Write how many texts of each file no table has, never more than before.
 * @param sources (const SourceVec*)
 * @param init (bool) take what there is
 * @return (int) how many files have more than they may
 */
static int words_baseline(const SourceVec* sources, bool init) {
    const Texts texts = read_texts(sources);
    int grew = 0, all = 0;
    Buf out = {0};
    buf_puts(&out,
             S("/* lint_words_baseline.h - how many texts of a file have no translation. Written "
               "by `lint baseline`;\n * the numbers only shrink. */\n"
               "#ifndef LINT_WORDS_BASELINE_H\n#define LINT_WORDS_BASELINE_H\n\n"
               "typedef struct LintWords {\n    const char* file;\n    int texts;\n"
               "} LintWords;\n\n// clang-format off\n"
               "static const LintWords lint_words[] = {\n"));
    for (size_t i = 0; i < sources->n; i++) {
        int n = check_words(NULL, &sources->p[i], &texts), limit = init ? n : 0;
        for (size_t k = 0; k < texts.limits.n && !init; k++)
            if (str_eq(texts.limits.p[k].file, str_c(sources->p[i].path)))
                limit = texts.limits.p[k].texts;
        grew += n > limit;
        n = MIN(n, limit);
        all += n;
        if (n)
            buf_printf(&out, "    {\"%s\", %d},\n", sources->p[i].path, n);
    }
    buf_puts(&out, S("    {0},\n};\n// clang-format on\n#endif\n"));
    if (!file_write(WORDS_BASELINE_PATH, buf_str(&out)))
        fprintf(stderr, "lint: cannot write %s\n", WORDS_BASELINE_PATH);
    printf("%s: %d texts without translation\n", WORDS_BASELINE_PATH, all);
    return grew;
}

#endif
