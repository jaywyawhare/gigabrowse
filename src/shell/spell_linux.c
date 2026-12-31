#include "spell.h"
#include "linux_app.h"
#include "os.h"
#include "unicode.h"
#include <dlfcn.h>
#include <stdio.h>

#ifndef __ANDROID__
#define WORD_MAX 200
#define BAD_MAX 2000

enum { SPELL_NONE, SPELL_ENCHANT, SPELL_HUNSPELL };

static struct {
    int kind;
    void* lib;
    void* broker;
    void* dict;
    void* hun;
    void* (*broker_init)(void);
    void* (*request_dict)(void*, const char*);
    int (*dict_check)(void*, const char*, ptrdiff_t);
    char** (*dict_suggest)(void*, const char*, ptrdiff_t, size_t*);
    void (*dict_add)(void*, const char*, ptrdiff_t);
    void (*dict_session)(void*, const char*, ptrdiff_t);
    void (*free_suggest)(void*, char**);
    void* (*hun_create)(const char*, const char*);
    int (*hun_spell)(void*, const char*);
    int (*hun_suggest)(void*, char***, const char*);
    void (*hun_free_list)(void*, char***, int);
    int (*hun_add)(void*, const char*);
} spell;

static VEC(char*) kept;

/**
 * Load symbols of a library.
 * @param name (const char*)
 * @param to (void**)
 * @param names (const char* const*) ends with NULL
 * @return (void*) the library, or NULL
 */
static void* load_lib(const char* name, void** to, const char* const* names) {
    void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return NULL;
    for (size_t i = 0; names[i]; i++)
        if (!(to[i] = dlsym(lib, names[i]))) {
            dlclose(lib);
            return NULL;
        }
    return lib;
}

/**
 * Tell whether a kept word is this one.
 * @param word (Str)
 * @return (bool)
 */
static bool kept_has(Str word) {
    for (size_t i = 0; i < kept.n; i++)
        if (str_eq(str_c(kept.p[i]), word))
            return true;
    return false;
}

/**
 * Remember a word for this run.
 * @param word (Str)
 * @return (void)
 */
static void kept_add(Str word) {
    if (!word.n || word.n >= SPELL_WORD || kept_has(word))
        return;
    vec_push(&kept, str_dupz(word));
}

/**
 * Write the language tag of the user with underscores.
 * @param out (char*)
 * @param cap (size_t)
 * @return (void)
 */
static void lang_tag(char* out, size_t cap) {
    char here[64];
    os_locale(here, sizeof here);
    char* u = strstr(here, "-u-");
    if (u)
        *u = 0;
    for (char* c = here; *c; c++)
        if (*c == '-')
            *c = '_';
    snprintf(out, cap, "%s", here[0] ? here : "en_US");
}

/**
 * Ask Enchant for a dictionary of a tag, then of the language, then of en_US.
 * @return (bool)
 */
static bool enchant_dict(void) {
    char tag[64], lang[64];
    lang_tag(tag, sizeof tag);
    snprintf(lang, sizeof lang, "%s", tag);
    char* cut = strchr(lang, '_');
    if (cut)
        *cut = 0;
    spell.dict = spell.request_dict(spell.broker, tag);
    if (!spell.dict && lang[0])
        spell.dict = spell.request_dict(spell.broker, lang);
    if (!spell.dict)
        spell.dict = spell.request_dict(spell.broker, "en_US");
    return spell.dict != NULL;
}

/**
 * Load Enchant and a dictionary.
 * @return (bool)
 */
static bool load_enchant(void) {
    static const char* const libs[]  = {"libenchant-2.so.2", "libenchant-2.so"};
    static const char* const names[] = {"enchant_broker_init",
                                        "enchant_broker_request_dict",
                                        "enchant_dict_check",
                                        "enchant_dict_suggest",
                                        "enchant_dict_add",
                                        "enchant_dict_add_to_session",
                                        NULL};
    void** to                        = (void**)&spell.broker_init;
    for (size_t i = 0; i < ARRAY_LEN(libs) && !spell.lib; i++)
        spell.lib = load_lib(libs[i], to, names);
    if (!spell.lib)
        return false;
    spell.free_suggest = (void (*)(void*, char**))dlsym(spell.lib, "enchant_dict_free_suggestions");
    if (!spell.free_suggest)
        spell.free_suggest =
            (void (*)(void*, char**))dlsym(spell.lib, "enchant_dict_free_string_list");
    spell.broker = spell.free_suggest ? spell.broker_init() : NULL;
    if (!spell.broker || !enchant_dict()) {
        dlclose(spell.lib);
        spell.lib = NULL;
        return false;
    }
    spell.kind = SPELL_ENCHANT;
    return true;
}

/**
 * Tell whether a dictionary pair is in a folder.
 * @param dir (const char*)
 * @param tag (const char*)
 * @param aff (char*)
 * @param dic (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool dict_pair(const char* dir, const char* tag, char* aff, char* dic, size_t cap) {
    if (!dir || !*dir || !tag || !*tag)
        return false;
    snprintf(aff, cap, "%s/%s.aff", dir, tag);
    snprintf(dic, cap, "%s/%s.dic", dir, tag);
    return os_exists(aff) && os_exists(dic);
}

/**
 * Look for a Hunspell dictionary of a tag in the usual folders.
 * @param tag (const char*)
 * @param aff (char*)
 * @param dic (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool find_dict(const char* tag, char* aff, char* dic, size_t cap) {
    static const char* const dirs[] = {"/usr/share/hunspell", "/usr/share/myspell",
                                       "/usr/share/myspell/dicts", "/usr/local/share/hunspell"};
    const char* path                = getenv("DICPATH");
    for (const char* p = path; p && *p;) {
        char dir[256];
        size_t n = strcspn(p, ":");
        snprintf(dir, sizeof dir, "%.*s", (int)MIN(n, sizeof dir - 1), p);
        if (dict_pair(dir, tag, aff, dic, cap))
            return true;
        p += n + (p[n] == ':');
    }
    for (size_t i = 0; i < ARRAY_LEN(dirs); i++)
        if (dict_pair(dirs[i], tag, aff, dic, cap))
            return true;
    return false;
}

/**
 * Open a Hunspell dictionary for the language of the user.
 * @return (bool)
 */
static bool hun_dict(void) {
    char tag[64], lang[64], aff[300], dic[300];
    lang_tag(tag, sizeof tag);
    snprintf(lang, sizeof lang, "%s", tag);
    char* cut = strchr(lang, '_');
    if (cut)
        *cut = 0;
    if (!find_dict(tag, aff, dic, sizeof aff) && !find_dict(lang, aff, dic, sizeof aff) &&
        !find_dict("en_US", aff, dic, sizeof aff))
        return false;
    spell.hun = spell.hun_create(aff, dic);
    return spell.hun != NULL;
}

/**
 * Load Hunspell and a dictionary.
 * @return (bool)
 */
static bool load_hunspell(void) {
    static const char* const libs[]  = {"libhunspell-1.7.so.0", "libhunspell-1.6.so.0",
                                        "libhunspell-1.5.so.0", "libhunspell-1.4.so.0",
                                        "libhunspell-1.3.so.0", "libhunspell.so"};
    static const char* const names[] = {"Hunspell_create",    "Hunspell_spell", "Hunspell_suggest",
                                        "Hunspell_free_list", "Hunspell_add",   NULL};
    void** to                        = (void**)&spell.hun_create;
    for (size_t i = 0; i < ARRAY_LEN(libs) && !spell.lib; i++)
        spell.lib = load_lib(libs[i], to, names);
    if (!spell.lib || !hun_dict()) {
        if (spell.lib)
            dlclose(spell.lib);
        spell.lib = NULL;
        return false;
    }
    spell.kind = SPELL_HUNSPELL;
    return true;
}

/**
 * Tell whether a code point may sit inside a word.
 * @param cp (u32)
 * @return (bool)
 */
static bool word_cp(u32 cp) {
    return uc_id_continue(cp) || cp == '\'' || cp == '-' || cp == 0x2019;
}

/**
 * Tell whether a span is a word a checker should see.
 * @param s (Str)
 * @return (bool)
 */
static bool is_word(Str s) {
    bool letter = false;
    if (!s.n || s.n > WORD_MAX)
        return false;
    for (const char *p = s.p, *end = s.p + s.n; p < end;) {
        const u32 cp = utf8_next(&p, end);
        letter |= uc_id_start(cp);
    }
    return letter;
}

/**
 * Copy a word into a C string.
 * @param word (Str)
 * @param out (char*) WORD_MAX + 1 bytes
 * @return (bool)
 */
static bool word_z(Str word, char* out) {
    if (!word.n || word.n > WORD_MAX)
        return false;
    memcpy(out, word.p, word.n);
    out[word.n] = 0;
    return true;
}

/**
 * Tell whether the checker knows a word.
 * @param word (Str)
 * @return (bool)
 */
static bool known(Str word) {
    char z[WORD_MAX + 1];
    if (kept_has(word) || !word_z(word, z))
        return true;
    if (spell.kind == SPELL_ENCHANT)
        return spell.dict_check(spell.dict, z, (ptrdiff_t)word.n) == 0;
    if (spell.kind == SPELL_HUNSPELL)
        return spell.hun_spell(spell.hun, z) != 0;
    return true;
}

/**
 * Take the next word of a text.
 * @param text (Str)
 * @param at (size_t*)
 * @param out (SpellSpan*)
 * @return (bool)
 */
static bool next_word(Str text, size_t* at, SpellSpan* out) {
    const char *p = text.p + *at, *end = text.p + text.n;
    while (p < end) {
        const char* start = p;
        const u32 cp      = utf8_next(&p, end);
        if (!word_cp(cp) || cp == '-' || cp == '\'' || cp == 0x2019)
            continue;
        const char* a = start;
        const char* b = p;
        while (b < end) {
            const char* n = b;
            const u32 c   = utf8_next(&n, end);
            if (!word_cp(c))
                break;
            b = n;
        }
        while (b > a) {
            const char* t = b;
            u32 last      = 0;
            const char* q = a;
            while (q < b) {
                t    = q;
                last = utf8_next(&q, b);
            }
            if (last != '-' && last != '\'' && last != 0x2019)
                break;
            b = t;
        }
        *at  = (size_t)(b - text.p);
        *out = (SpellSpan){(u32)(a - text.p), (u32)(b - text.p)};
        if (is_word(str_sub(text, out->a, out->b)))
            return true;
        p = b;
    }
    *at = text.n;
    return false;
}

/**
 * SpellSource.check: mark the words the system checker does not know.
 * @param ticket (u32)
 * @param text (Str)
 * @return (bool)
 */
static bool check(u32 ticket, Str text) {
    SpellSpan* bad = xcalloc(BAD_MAX, sizeof *bad);
    size_t n = 0, at = 0;
    SpellSpan w;
    if (!spell.kind) {
        free(bad);
        return false;
    }
    while (n < BAD_MAX && next_word(text, &at, &w))
        if (!known(str_sub(text, w.a, w.b)))
            bad[n++] = w;
    spell_answer(ticket, bad, n);
    free(bad);
    return true;
}

/**
 * Copy at most max guesses that fit SPELL_WORD.
 * @param list (char**)
 * @param n (int)
 * @param out (char[][SPELL_WORD])
 * @param max (int)
 * @return (int)
 */
static int copy_guesses(char** list, int n, char out[][SPELL_WORD], int max) {
    int k = 0;
    for (int i = 0; list && i < n && k < max; i++)
        if (list[i] && list[i][0] && strlen(list[i]) < SPELL_WORD)
            memcpy(out[k++], list[i], strlen(list[i]) + 1);
    return k;
}

/**
 * SpellSource.guess.
 * @param word (Str)
 * @param out (char[][SPELL_WORD])
 * @param max (int)
 * @return (int)
 */
static int guess(Str word, char out[][SPELL_WORD], int max) {
    char z[WORD_MAX + 1];
    int n = 0;
    if (!spell.kind || !word_z(word, z))
        return 0;
    if (spell.kind == SPELL_ENCHANT) {
        size_t many = 0;
        char** list = spell.dict_suggest(spell.dict, z, (ptrdiff_t)word.n, &many);
        n           = copy_guesses(list, (int)many, out, max);
        if (list)
            spell.free_suggest(spell.dict, list);
        return n;
    }
    char** list    = NULL;
    const int many = spell.hun_suggest(spell.hun, &list, z);
    n              = copy_guesses(list, many, out, max);
    if (list)
        spell.hun_free_list(spell.hun, &list, many);
    return n;
}

/**
 * SpellSource.learn.
 * @param word (Str)
 * @return (void)
 */
static void learn(Str word) {
    char z[WORD_MAX + 1];
    kept_add(word);
    if (!word_z(word, z))
        return;
    if (spell.kind == SPELL_ENCHANT)
        spell.dict_add(spell.dict, z, (ptrdiff_t)word.n);
    else if (spell.kind == SPELL_HUNSPELL)
        spell.hun_add(spell.hun, z);
}

/**
 * SpellSource.ignore.
 * @param word (Str)
 * @return (void)
 */
static void ignore(Str word) {
    char z[WORD_MAX + 1];
    kept_add(word);
    if (spell.kind == SPELL_ENCHANT && word_z(word, z))
        spell.dict_session(spell.dict, z, (ptrdiff_t)word.n);
}

static const SpellSource spell_linux = {check, guess, learn, ignore};
#endif

/**
 * Use Enchant or Hunspell when one of them and a dictionary are there.
 * @return (void)
 */
void spell_linux_start(void) {
#ifndef __ANDROID__
    if (spell.kind || spell_source)
        return;
    if (load_enchant() || load_hunspell())
        spell_source = &spell_linux;
#endif
}
