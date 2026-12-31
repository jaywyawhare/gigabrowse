#define FAKE_ENGINE_NO_MAIN
#define TEST_HAS_SHEETS
#include "fake_engine.c"
#include "../../src/shell/vault.h"
#include "../../src/shell/window_priv.h"
#include "../scratch.h"
#include "../test.h"
#include <stdio.h>

#define PLAIN "what-a-site-has-kept"
#define JAR 7

static ScratchPath dir;
static const u8 key[LOCK_KEY] = {1, 2, 3}, other[LOCK_KEY] = {1, 2, 4};

/**
 * Write a path below the scratch folder.
 * @param out (char*) of 800 bytes
 * @param name (const char*)
 * @return (const char*) out
 */
static const char* at(char* out, const char* name) {
    snprintf(out, 800, "%s/%s", dir, name);
    return out;
}

/**
 * Write a file, with the folder it is in.
 * @param name (const char*)
 * @param text (Str)
 * @return (void)
 */
static void put_text(const char* name, Str text) {
    char path[800];
    at(path, name);
    char* end = strrchr(path, '/');
    *end      = 0;
    CHECK(os_make_dirs(path));
    CHECK(file_replace(at(path, name), text, false));
}

/**
 * Tell whether a file holds a text and nothing else.
 * @param name (const char*)
 * @param text (Str)
 * @return (bool)
 */
static bool has(const char* name, Str text) {
    char path[800];
    Buf b         = {0};
    const bool ok = file_read(at(path, name), &b) && str_eq(buf_str(&b), text);
    buf_free(&b);
    return ok;
}

/**
 * Tell whether there is a file or folder.
 * @param name (const char*)
 * @return (bool)
 */
static bool there(const char* name) {
    char path[800];
    return os_exists(at(path, name));
}

/**
 * Tell whether any file below a folder has a text in it.
 * @param path (const char*)
 * @param text (Str)
 * @return (bool)
 */
static bool found_in(const char* path, Str text) {
    OsStat st;
    Buf b = {0};
    if (!os_stat(path, &st))
        return false;
    bool found = st.file && file_read(path, &b) && str_find(buf_str(&b), text) >= 0;
    buf_free(&b);
    OsDir* d = st.dir ? os_dir_open(path) : NULL;
    for (const char* name; !found && (name = os_dir_next(d));) {
        char below[1600];
        snprintf(below, sizeof below, "%s/%s", path, name);
        found = str_find(str_c(name), text) >= 0 || found_in(below, text);
    }
    os_dir_close(d);
    return found;
}

/**
 * Seal a folder with files of all sizes that are special, and open it again.
 * @return (void)
 */
static void there_and_back(void) {
    static const size_t sizes[] = {0, 1, 1000, (1 << 20) - 40, 1 << 20, (3 << 20) + 5};
    char from[800], file[800], to[800], name[80];
    Buf text = {0};
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++) {
        text.n = 0;
        while (text.n < sizes[i])
            buf_printf(&text, PLAIN "%zu", text.n);
        text.n = sizes[i];
        snprintf(name, sizeof name, "a/idb/deep/er/" PLAIN "%zu", i);
        put_text(name, buf_str(&text));
    }
    put_text("a/cookies", S(PLAIN));
    put_text("a/cache/page", S("again"));
    put_text("a/idb/cache/kept", S("kept"));
    CHECK(os_make_dir(at(from, "a/empty")));
    CHECK(folder_seal(at(from, "a"), at(file, "a.locked"), key));
    CHECK(there("a/cookies") && !found_in(file, S(PLAIN)) && !there("a.locked.new"));
    CHECK(!folder_unseal(file, at(to, "b"), other) && !there("b") && !there("b.new"));
    CHECK(folder_unseal(file, at(to, "b"), key));
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++) {
        Buf a = {0};
        snprintf(name, sizeof name, "a/idb/deep/er/" PLAIN "%zu", i);
        CHECK(file_read(at(from, name), &a) && a.n == sizes[i]);
        name[0] = 'b';
        CHECK(has(name, buf_str(&a)));
        buf_free(&a);
    }
    CHECK(has("b/cookies", S(PLAIN)) && !there("b/cache") && there("b/empty"));
    CHECK(has("b/idb/cache/kept", S("kept")));
    CHECK(!folder_seal(at(from, "nowhere"), at(file, "n.locked"), key) && !there("n.locked"));
    CHECK(file_remove_all(at(from, "a")) && file_remove_all(at(from, "b")));
    buf_free(&text);
}

/**
 * Seal files whose last piece is just full, or one byte off: all have to open again.
 * @return (void)
 */
static void full_pieces(void) {
    enum { PIECE = 1 << 20, HEADS = 13 };

    char from[800], file[800], to[800];
    for (int k = 1; k <= 2; k++)
        for (int off = -1; off <= 1; off++) {
            Buf text = {0};
            while (text.n < (size_t)(k * PIECE - HEADS + off))
                buf_putc(&text, (char)(text.n * 31 >> 3));
            put_text("e/x", buf_str(&text));
            CHECK(folder_seal(at(from, "e"), at(file, "e.locked"), key));
            CHECK(folder_unseal(file, at(to, "f"), key) && has("f/x", buf_str(&text)));
            CHECK(file_remove_all(at(from, "e")) && os_remove(file));
            file_remove_all(to);
            buf_free(&text);
        }
}

/**
 * Change every byte of a sealed file once, and cut it at every length: it is refused, whole.
 * @return (void)
 */
static void damaged(void) {
    char from[800], file[800], to[800];
    Buf box = {0};
    put_text("c/cookies", S(PLAIN));
    put_text("c/idb/x", S("y"));
    CHECK(folder_seal(at(from, "c"), at(file, "c.locked"), key) && file_read(file, &box));
    int taken = 0;
    for (size_t i = 0; i < 2 * box.n; i++) {
        const bool cut = i >= box.n;
        const size_t k = i % box.n;
        if (!cut)
            box.p[k] ^= 0x40;
        CHECK(file_replace(file, str_n(box.p, cut ? k : box.n), false));
        taken += folder_unseal(file, at(to, "d"), key) || there("d") || there("d.new");
        if (!cut)
            box.p[k] ^= 0x40;
    }
    CHECK(taken == 0);
    buf_putc(&box, 'x');
    CHECK(file_replace(file, buf_str(&box), false) && !folder_unseal(file, to, key));
    buf_free(&box);
    CHECK(file_remove_all(at(from, "c")) && file_remove_all(file));
}

/**
 * Test where the key is: it leaves the profile when there is a store, and stays when there is none.
 * @return (void)
 */
static void keys(void) {
    Buf box = {0}, out = {0};
    secret_stand_in.state = SECRET_NO_STORE;
    CHECK(session_seal(dir, S(PLAIN), &box) && there("session.key"));
    session_key_forget();
    CHECK(session_unseal(dir, buf_str(&box), &out));
    session_key_forget();
    secret_stand_in.state = SECRET_OK;
    CHECK(session_unseal(dir, buf_str(&box), &out) && !there("session.key"));
    CHECK(secret_stand_in.locks.n == 2 * LOCK_KEY);
    CHECK_STR(buf_str(&out), S(PLAIN PLAIN));
    session_key_forget();
    CHECK(session_unseal(dir, buf_str(&box), &out));

    session_key_forget();
    secret_stand_in.state = SECRET_DENIED;
    Buf lines             = {0};
    CHECK(!session_unseal(dir, buf_str(&box), &out) && !session_seal(dir, S("x"), &lines));
    session_hold('s', buf_str(&box));
    session_hold('s', buf_str(&box));
    session_held('l', &lines);
    CHECK(!lines.n && !there("session.key"));
    session_held('s', &lines);
    CHECK(lines.n == box.n + 8);
    session_key_forget();
    secret_stand_in.state = SECRET_OK;
    session_hold('s', S("damaged"));
    lines.n = 0;
    session_held('s', &lines);
    CHECK(!lines.n);
    buf_free(&box);
    buf_free(&out);
    buf_free(&lines);
}

/**
 * Let the App run a few times, long enough for a page to load.
 * @return (Win*) its window
 */
static Win* settle(void) {
    for (int i = 0; i < 4; i++)
        app_pump(1);
    os_sleep(40);
    for (int i = 0; i < 4; i++)
        app_pump(1);
    win_frame(app.wins.p[0], now_ms());
    return app.wins.p[0];
}

/**
 * Start the browser.
 * @return (Win*)
 */
static Win* start(void) {
    bool busy;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    win_resize(app.wins.p[0], 1200, 800, 2);
    return settle();
}

/**
 * Tell whether what the site kept is encrypted, and only that.
 * @return (bool)
 */
static bool closed(void) {
    char path[800];
    return there("signins/7.locked") && !there("signins/7") && !there("signins/gone-7") &&
           !found_in(at(path, "signins"), S(PLAIN));
}

/**
 * Tell whether it can be read.
 * @return (bool)
 */
static bool open(void) { return has("signins/7/cookies", S(PLAIN)) && !there("signins/7.locked"); }

/**
 * Open the space with the lock, as its owner.
 * @return (Win*)
 */
static Win* unlock(void) {
    space_select(app.wins.p[0], 1);
    locks_ask(1);
    return settle();
}

/**
 * Lock and open the space, and end the browser meanwhile.
 * @return (void)
 */
static void comes_and_goes(void) {
    Win* w = start();
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Bank")), .jar = JAR});
    spaces_changed();
    space_select(w, 1);
    Tab* t = win_open(w, S("https://bank.example/"), true, -1);
    settle();
    CHECK(t->jar == JAR && t->page && jar_open(JAR));
    put_text("signins/7/cookies", S(PLAIN));
    put_text("signins/7/" PLAIN "/x", S("x"));
    locks_shut(1);
    settle();
    CHECK(open());
    locks_set(w, 1, 5);
    settle();
    CHECK(open());
    locks_shut(1);
    settle();
    CHECK(w->cover && closed() && !jar_open(JAR) && !t->page);
    CHECK_STR(str_c(t->url), S("https://bank.example/"));
    unlock();
    fake.holds = true;
    locks_shut(1);
    settle();
    CHECK(w->cover && t->page && open());
    fake.holds  = false;
    app.seal_at = now_ms();
    settle();
    CHECK(closed());
    w = unlock();
    CHECK(!w->cover && open() && jar_open(JAR) && win_tab(w) == t && t->page);
    app_save_session();
    app_free();
    CHECK(closed());
    w = start();
    CHECK(closed());
    w = unlock();
    CHECK(!w->cover && open() && has("signins/7/" PLAIN "/x", S("x")));
    locks_set(w, 1, 0);
    app_free();
    CHECK(open());
}

/**
 * Leave the files as a run does that ends between two steps.
 * @return (void)
 */
static void cut_off(void) {
    char file[800], folder[800];
    Win* w = start();
    locks_set(w, 1, 5);
    app_free();
    CHECK(closed());
    put_text("signins/7/cookies", S(PLAIN " later"));
    start();
    CHECK(closed());
    unlock();
    CHECK(has("signins/7/cookies", S(PLAIN " later")));
    put_text("signins/7/cookies", S(PLAIN));
    app_free();
    CHECK(!rename(at(file, "signins/7.locked"), at(folder, "x.locked")));
    put_text("signins/7/cookies", S(PLAIN));
    put_text("signins/7.locked.new", S("half"));
    start();
    CHECK(closed());
    app_free();
    CHECK(os_remove(at(folder, "x.locked")));
}

/**
 * Deny the key: nothing is lost, neither the files nor the tabs.
 * @return (void)
 */
static void denied(void) {
    secret_stand_in.state = SECRET_DENIED;
    Win* w                = start();
    CHECK(closed());
    w = unlock();
    win_open(w, S("https://bank.example/two"), true, -1);
    settle();
    CHECK(jar_open(JAR) && closed());
    app_free();
    CHECK(closed());
    secret_stand_in.state = SECRET_OK;
    start();
    w            = unlock();
    bool was_one = false;
    for (size_t i = 0; i < w->tabs.n; i++)
        was_one |= !strcmp(w->tabs.p[i]->url, "https://bank.example/");
    CHECK(was_one && open());
}

/**
 * Share the sign-ins with a favorite and with a space that has no lock, then erase them.
 * @return (void)
 */
static void shared(void) {
    Win* w = app.wins.p[0];
    CHECK(fav_push(&app.prof.set, S("https://f.example/"), S("F"), JAR) != NULL);
    favs_fit();
    locks_shut(1);
    settle();
    CHECK(w->cover && open());
    fav_cut(&app.prof.set, 0);
    favs_fit();
    unlock();
    app.prof.set.spaces.p[0].jar = JAR;
    locks_shut(1);
    settle();
    CHECK(open());
    app.prof.set.spaces.p[0].jar = 0;
    unlock();
    locks_shut(1);
    settle();
    CHECK(closed());
    CHECK(jar_new() == JAR + 1);
    jars_clear();
    settle();
    unlock();
    CHECK(!has("signins/7/cookies", S(PLAIN)));
    app_free();
}

/**
 * Run all.
 * @return (int)
 */
int main(void) {
    alarm(120);
    CHECK(scratch_new(dir, "cblockf"));
    there_and_back();
    full_pieces();
    damaged();
    keys();
    comes_and_goes();
    cut_off();
    denied();
    shared();
    file_remove_all(dir);
    TEST_DONE();
}
