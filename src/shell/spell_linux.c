#include "spell.h"
#include "linux_app.h"
#include "media_nal.h"
#include "os.h"
#include "unicode.h"
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#ifdef __ANDROID__
#include "java_android.h"
#include "permit.h"
#include <pthread.h>
#endif

#define WORD_MAX 200
#define BAD_MAX 2000

static VEC(char*) kept;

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

#ifndef __ANDROID__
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
    void (*broker_free)(void*);
    void* (*hun_create)(const char*, const char*);
    int (*hun_spell)(void*, const char*);
    int (*hun_suggest)(void*, char***, const char*);
    void (*hun_free_list)(void*, char***, int);
    int (*hun_add)(void*, const char*);
} spell;

static bool can_check(void);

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
 * Tell whether a library of this name can be loaded.
 * @param names (const char* const*) ends with NULL
 * @return (bool)
 */
static bool lib_loads(const char* const* names) {
    for (size_t i = 0; names[i]; i++) {
        void* lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (lib) {
            dlclose(lib);
            return true;
        }
    }
    return false;
}

/**
 * Send later writes of the process away from the error stream.
 * @return (int) the saved stream, or -1
 */
static int hush_err(void) {
    const int saved = dup(STDERR_FILENO);
    const int none  = open("/dev/null", O_WRONLY);
    if (none >= 0) {
        dup2(none, STDERR_FILENO);
        close(none);
    }
    return saved;
}

/**
 * Put the error stream back.
 * @param saved (int) from hush_err
 * @return (void)
 */
static void hear_err(int saved) {
    if (saved < 0)
        return;
    dup2(saved, STDERR_FILENO);
    close(saved);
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
    if (!can_check())
        return false;
    for (size_t i = 0; i < ARRAY_LEN(libs) && !spell.lib; i++)
        spell.lib = media_dlopen(libs[i], to, names);
    if (!spell.lib)
        return false;
    spell.free_suggest = (void (*)(void*, char**))dlsym(spell.lib, "enchant_dict_free_suggestions");
    if (!spell.free_suggest)
        spell.free_suggest =
            (void (*)(void*, char**))dlsym(spell.lib, "enchant_dict_free_string_list");
    spell.broker_free = (void (*)(void*))dlsym(spell.lib, "enchant_broker_free");
    if (!spell.free_suggest) {
        dlclose(spell.lib);
        spell.lib = NULL;
        return false;
    }
    const int saved = hush_err();
    spell.broker    = spell.broker_init();
    const bool ok   = spell.broker && enchant_dict();
    hear_err(saved);
    if (!ok) {
        if (spell.broker && spell.broker_free)
            spell.broker_free(spell.broker);
        spell.broker = NULL;
        spell.dict   = NULL;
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
    const char* home                = os_folder(OS_HOME);
    char dir[300];
    for (const char* p = path; p && *p;) {
        size_t n = strcspn(p, ":");
        snprintf(dir, sizeof dir, "%.*s", (int)MIN(n, sizeof dir - 1), p);
        if (dict_pair(dir, tag, aff, dic, cap))
            return true;
        p += n + (p[n] == ':');
    }
    for (size_t i = 0; i < ARRAY_LEN(dirs); i++)
        if (dict_pair(dirs[i], tag, aff, dic, cap))
            return true;
    if (home && *home) {
        snprintf(dir, sizeof dir, "%s/.local/share/hunspell", home);
        if (dict_pair(dir, tag, aff, dic, cap))
            return true;
    }
    return false;
}

/**
 * Find the Hunspell dictionary of the user, else of the language, else en_US.
 * @param aff (char*)
 * @param dic (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool user_dict(char* aff, char* dic, size_t cap) {
    char tag[64], lang[64];
    lang_tag(tag, sizeof tag);
    snprintf(lang, sizeof lang, "%s", tag);
    char* cut = strchr(lang, '_');
    if (cut)
        *cut = 0;
    return find_dict(tag, aff, dic, cap) || find_dict(lang, aff, dic, cap) ||
           find_dict("en_US", aff, dic, cap);
}

/**
 * Tell whether a checker library and a dictionary it can use are both here.
 * @return (bool)
 */
static bool can_check(void) {
    static const char* const hun[]    = {"libhunspell-1.7.so.0", "libhunspell-1.6.so.0",
                                         "libhunspell-1.5.so.0", "libhunspell-1.4.so.0",
                                         "libhunspell-1.3.so.0", "libhunspell.so",
                                         "libnuspell.so.5",      NULL};
    static const char* const aspell[] = {"libaspell.so.15", NULL};
    static const char* const other[]  = {"libvoikko.so.1", "libhspell.so.0", NULL};
    char aff[300], dic[300];
    if (lib_loads(hun) && user_dict(aff, dic, sizeof aff))
        return true;
    if (lib_loads(aspell) && (os_exists("/usr/lib/aspell-0.60") || os_exists("/usr/lib/aspell") ||
                              os_exists("/usr/share/aspell")))
        return true;
    return lib_loads(other);
}

/**
 * Open a Hunspell dictionary for the language of the user.
 * @return (bool)
 */
static bool hun_dict(void) {
    char aff[300], dic[300];
    if (!user_dict(aff, dic, sizeof aff))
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
        spell.lib = media_dlopen(libs[i], to, names);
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

/**
 * Do nothing: Linux answers spelling on this thread.
 * @return (void)
 */
void spell_android_pump(void) {}
#else
enum { ATTR_IN_DICT = 1, ATTR_TYPO = 2, JOBS_MAX = 8, CACHE_MAX = 32 };

typedef struct Job {
    u32 ticket;
    Str text;
} Job;

typedef struct SpellDone {
    u32 ticket;
    SpellSpan* bad;
    size_t n;
} SpellDone;

typedef struct Guessed {
    char word[SPELL_WORD];
    char sug[SPELL_GUESSES][SPELL_WORD];
    int n;
} Guessed;

static struct {
    bool ready;
    jobject session, listener;
    pthread_mutex_t lock;
    VEC(Job) jobs;
    VEC(SpellDone) answers;
    VEC(Guessed) guessed;
} spell = {.lock = PTHREAD_MUTEX_INITIALIZER};

/**
 * Copy suggestions of one word into the cache.
 * @param e (JNIEnv*)
 * @param info (jobject)
 * @param word (Str)
 * @return (void)
 */
static void cache_guesses(JNIEnv* e, jobject info, Str word) {
    Guessed g   = {0};
    const int n = info ? java_ask_int(e, info, "getSuggestionsCount", "()I") : 0;
    if (!word.n || word.n >= SPELL_WORD)
        return;
    memcpy(g.word, word.p, word.n);
    for (int i = 0; i < n && g.n < SPELL_GUESSES; i++) {
        Buf b       = {0};
        jobject sug = java_ask(e, info, "getSuggestionAt", "(I)Ljava/lang/String;", i);
        if (java_from_text(e, sug, &b) && b.n && b.n < SPELL_WORD)
            memcpy(g.sug[g.n++], buf_str(&b).p, b.n + 1);
        buf_free(&b);
    }
    pthread_mutex_lock(&spell.lock);
    for (size_t i = 0; i < spell.guessed.n; i++)
        if (!strcmp(spell.guessed.p[i].word, g.word)) {
            spell.guessed.p[i] = g;
            pthread_mutex_unlock(&spell.lock);
            return;
        }
    if (spell.guessed.n >= CACHE_MAX)
        vec_remove(&spell.guessed, 0);
    vec_push(&spell.guessed, g);
    pthread_mutex_unlock(&spell.lock);
}

/**
 * Take one sentence result into an answer for the job with that ticket.
 * @param e (JNIEnv*)
 * @param sentence (jobject)
 * @param job (Job*)
 * @param bad (SpellSpan*)
 * @param n (size_t*)
 * @return (void)
 */
static void take_sentence(JNIEnv* e, jobject sentence, Job* job, SpellSpan* bad, size_t* n) {
    const int many = sentence ? java_ask_int(e, sentence, "getSuggestionsCount", "()I") : 0;
    for (int i = 0; i < many && *n < BAD_MAX; i++) {
        jobject info   = java_ask(e, sentence, "getSuggestionsInfoAt",
                                  "(I)Landroid/view/textservice/SuggestionsInfo;", i);
        const int off  = java_ask_int(e, sentence, "getOffsetAt", "(I)I", i);
        const int len  = java_ask_int(e, sentence, "getLengthAt", "(I)I", i);
        const int attr = info ? java_ask_int(e, info, "getSuggestionsAttributes", "()I") : 0;
        size_t a, b;
        Str word;
        if (off < 0 || len <= 0)
            continue;
        a    = utf16_to_bytes(job->text, (u32)off);
        b    = utf16_to_bytes(job->text, (u32)(off + len));
        word = str_sub(job->text, a, b);
        cache_guesses(e, info, word);
        if ((attr & ATTR_TYPO) && !(attr & ATTR_IN_DICT) && !kept_has(word))
            bad[(*n)++] = (SpellSpan){(u32)a, (u32)b};
    }
}

/**
 * Find a job by ticket, or the oldest when the checker gave none.
 * @param ticket (u32)
 * @return (int) index, or -1
 */
static int job_at(u32 ticket) {
    for (size_t i = 0; i < spell.jobs.n; i++)
        if (spell.jobs.p[i].ticket == ticket)
            return (int)i;
    return spell.jobs.n ? 0 : -1;
}

/**
 * Queue an answer and drop its job.
 * @param at (int)
 * @param bad (SpellSpan*)
 * @param n (size_t)
 * @return (void)
 */
static void finish_job(int at, SpellSpan* bad, size_t n) {
    Job job;
    SpellSpan* copy;
    if (at < 0)
        return;
    copy = xcalloc(n + 1, sizeof *copy);
    if (n)
        memcpy(copy, bad, n * sizeof *copy);
    pthread_mutex_lock(&spell.lock);
    if ((size_t)at >= spell.jobs.n) {
        pthread_mutex_unlock(&spell.lock);
        free(copy);
        return;
    }
    job = spell.jobs.p[at];
    vec_remove(&spell.jobs, (size_t)at);
    vec_push(&spell.answers, (SpellDone){job.ticket, copy, n});
    pthread_mutex_unlock(&spell.lock);
    free((char*)job.text.p);
    plat_wake();
}

/**
 * SpellCheckerSessionListener: take sentence suggestions of a text.
 * @param e (JNIEnv*)
 * @param args (jobjectArray)
 * @return (void)
 */
static void on_sentence(JNIEnv* e, jobjectArray args) {
    jobjectArray all;
    SpellSpan* bad = xcalloc(BAD_MAX, sizeof *bad);
    size_t n       = 0;
    u32 ticket     = 0;
    int at;
    Job job = {0};
    if (!args || (*e)->GetArrayLength(e, args) < 1) {
        free(bad);
        return;
    }
    all = (*e)->GetObjectArrayElement(e, args, 0);
    if (all && (*e)->GetArrayLength(e, all) > 0) {
        jobject first = (*e)->GetObjectArrayElement(e, all, 0);
        jobject info  = first ? java_ask(e, first, "getSuggestionsInfoAt",
                                         "(I)Landroid/view/textservice/SuggestionsInfo;", 0)
                              : NULL;
        ticket        = info ? (u32)java_ask_int(e, info, "getSequence", "()I") : 0;
    }
    pthread_mutex_lock(&spell.lock);
    at = job_at(ticket);
    if (at >= 0)
        job = spell.jobs.p[at];
    pthread_mutex_unlock(&spell.lock);
    if (at >= 0 && all)
        for (jsize i = 0, k = (*e)->GetArrayLength(e, all); i < k; i++)
            take_sentence(e, (*e)->GetObjectArrayElement(e, all, i), &job, bad, &n);
    finish_job(at, bad, n);
    free(bad);
}

/**
 * SpellCheckerSessionListener: take suggestions of one word.
 * @param e (JNIEnv*)
 * @param args (jobjectArray)
 * @return (void)
 */
static void on_words(JNIEnv* e, jobjectArray args) {
    UNUSED(e);
    UNUSED(args);
}

/**
 * Job: open the system spell checker when the phone has one.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) bool*
 * @return (void)
 */
static void do_start(JNIEnv* e, jobject activity, void* ud) {
    jobject mgr, listener, session;
    bool* ok = ud;
    *ok      = false;
    if (!java_dex(e, activity))
        return;
    mgr = java_service(e, activity, "textservices");
    if (!mgr || !java_ask_int(e, mgr, "isSpellCheckerEnabled", "()Z"))
        return;
    java_hear("onGetSentenceSuggestions", on_sentence);
    java_hear("onGetSuggestions", on_words);
    listener = java_proxy(
        e, activity, "android/view/textservice/SpellCheckerSession$SpellCheckerSessionListener");
    session = listener ? java_ask(e, mgr, "newSpellCheckerSession",
                                  "(Landroid/os/Bundle;Ljava/util/Locale;Landroid/view/textservice/"
                                  "SpellCheckerSession$SpellCheckerSessionListener;Z)"
                                  "Landroid/view/textservice/SpellCheckerSession;",
                                  NULL, NULL, listener, JNI_TRUE)
                       : NULL;
    if (!session)
        return;
    spell.listener = (*e)->NewGlobalRef(e, listener);
    spell.session  = (*e)->NewGlobalRef(e, session);
    spell.ready = *ok = spell.session != NULL;
}

/**
 * Job: ask the session to check one text.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Job
 * @return (void)
 */
static void do_ask(JNIEnv* e, jobject activity, void* ud) {
    Job* j = ud;
    jobject info, arr;
    jclass k;
    UNUSED(activity);
    if (!spell.session)
        return;
    info = java_make(e, "android/view/textservice/TextInfo", "(Ljava/lang/String;I)V",
                     java_text(e, j->text), (jint)j->ticket);
    k    = (*e)->FindClass(e, "android/view/textservice/TextInfo");
    arr  = info && k ? (*e)->NewObjectArray(e, 1, k, info) : NULL;
    if (!arr || !java_tell(e, spell.session, "getSentenceSuggestions",
                           "([Landroid/view/textservice/TextInfo;I)V", arr, SPELL_GUESSES)) {
        int at;
        pthread_mutex_lock(&spell.lock);
        at = job_at(j->ticket);
        pthread_mutex_unlock(&spell.lock);
        finish_job(at, NULL, 0);
    }
}

/**
 * SpellSource.check: ask the system checker, and answer later.
 * @param ticket (u32)
 * @param text (Str)
 * @return (bool)
 */
static bool check(u32 ticket, Str text) {
    Job job;
    if (!spell.ready)
        return false;
    pthread_mutex_lock(&spell.lock);
    if (spell.jobs.n >= JOBS_MAX) {
        Job old = spell.jobs.p[0];
        vec_remove(&spell.jobs, 0);
        pthread_mutex_unlock(&spell.lock);
        spell_answer(old.ticket, NULL, 0);
        free((char*)old.text.p);
        pthread_mutex_lock(&spell.lock);
    }
    job = (Job){ticket, {str_dupz(text), text.n}};
    vec_push(&spell.jobs, job);
    pthread_mutex_unlock(&spell.lock);
    java_ui(do_ask, &job);
    return true;
}

/**
 * SpellSource.guess: the last suggestions the checker gave for this word.
 * @param word (Str)
 * @param out (char[][SPELL_WORD])
 * @param max (int)
 * @return (int)
 */
static int guess(Str word, char out[][SPELL_WORD], int max) {
    int n = 0;
    if (!word.n || word.n >= SPELL_WORD)
        return 0;
    pthread_mutex_lock(&spell.lock);
    for (size_t i = 0; i < spell.guessed.n; i++)
        if (str_eq(str_c(spell.guessed.p[i].word), word)) {
            n = MIN(spell.guessed.p[i].n, max);
            for (int k = 0; k < n; k++)
                memcpy(out[k], spell.guessed.p[i].sug[k], SPELL_WORD);
            break;
        }
    pthread_mutex_unlock(&spell.lock);
    return n;
}

/**
 * SpellSource.learn.
 * @param word (Str)
 * @return (void)
 */
static void learn(Str word) { kept_add(word); }

/**
 * SpellSource.ignore.
 * @param word (Str)
 * @return (void)
 */
static void ignore(Str word) { kept_add(word); }

static const SpellSource spell_android = {check, guess, learn, ignore};

/**
 * Hand finished spell answers to the pages, on the browser thread.
 * @return (void)
 */
void spell_android_pump(void) {
    for (;;) {
        SpellDone a;
        pthread_mutex_lock(&spell.lock);
        if (!spell.answers.n) {
            pthread_mutex_unlock(&spell.lock);
            return;
        }
        a = spell.answers.p[0];
        vec_remove(&spell.answers, 0);
        pthread_mutex_unlock(&spell.lock);
        spell_answer(a.ticket, a.bad, a.n);
        free(a.bad);
    }
}
#endif

/**
 * Use Enchant or Hunspell, or the Android spell checker, when one is there.
 * @return (void)
 */
void spell_linux_start(void) {
    if (spell_source)
        return;
#ifndef __ANDROID__
    if (spell.kind)
        return;
    if (load_enchant() || load_hunspell())
        spell_source = &spell_linux;
#else
    bool ok = false;
    if (spell.ready)
        return;
    java_ui(do_start, &ok);
    if (ok)
        spell_source = &spell_android;
#endif
}
