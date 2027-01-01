#include "../../src/shell/ext.h"
#include "ext_fixture.h"
#include "../scratch.h"
#include <sys/stat.h>
#include <unistd.h>

#define MANIFEST "{\"manifest_version\":3,\"name\":\"A\",\"version\":\"1\"}"

static char folder[512];

/**
 * Open the package that a text is, from a file.
 * @param s (Str)
 * @param why (const char**)
 * @return (ExtPack*)
 */
static ExtPack* open_text(Str s, const char** why) {
    char path[600];
    snprintf(path, sizeof path, "%s/p", folder);
    CHECK(file_write(path, s));
    return pack_open(path, why);
}

/**
 * Tell whether a package holds a file with a text.
 * @param p (const ExtPack*)
 * @param name (const char*)
 * @param text (const char*)
 * @return (bool)
 */
static bool holds(const ExtPack* p, const char* name, const char* text) {
    Buf b     = {0};
    bool same = pack_read(p, str_c(name), &b) && str_eq(buf_str(&b), str_c(text));
    buf_free(&b);
    return same;
}

/**
 * Archives: good ones, one with a folder at the top, and names that lead out.
 * @return (void)
 */
static void test_archive(void) {
    const FxFile good[] = {{"manifest.json", MANIFEST}, {"js/a.js", "one"}, {"b.js", ""}};
    const FxFile top[]  = {{"x-1.0/manifest.json", MANIFEST}, {"x-1.0/a.js", "two"}};
    const FxFile none[] = {{"a.js", "x"}};
    Buf b               = {0};
    const char* why;
    fx_zip(&b, good, ARRAY_LEN(good));
    ExtPack* p = open_text(buf_str(&b), &why);
    CHECK(p && !why);
    CHECK(p && holds(p, "js/a.js", "one") && holds(p, "b.js", "") && !pack_has(p, S("c.js")));
    CHECK(p && !holds(p, "../p", "") && !pack_key(p).n);
    pack_free(p);
    for (size_t cut = 0; cut < b.n; cut++)
        pack_free(open_text(str_n(b.p, cut), &why));
    for (size_t i = 0; i < b.n; i++) {
        Buf c = {0}, out = {0};
        buf_puts(&c, buf_str(&b));
        c.p[i] = (char)(c.p[i] ^ (i % 3 ? 0xff : 0x80));
        p      = open_text(buf_str(&c), &why);
        for (size_t k = 0; p && k < ARRAY_LEN(good); k++)
            pack_read(p, str_c(good[k].name), &out);
        pack_free(p);
        buf_free(&c);
        buf_free(&out);
    }
    b.n = 0;
    fx_zip(&b, top, ARRAY_LEN(top));
    p = open_text(buf_str(&b), &why);
    CHECK(p && holds(p, "a.js", "two"));
    pack_free(p);
    b.n = 0;
    fx_zip(&b, none, 1);
    CHECK(!open_text(buf_str(&b), &why) && why);
    static const char* const bad[] = {"../a", "a/../../b", "/etc/x", "a//b", "a\\b", "./a", ".."};
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        const FxFile f[] = {{"manifest.json", MANIFEST}, {bad[i], "x"}};
        b.n              = 0;
        fx_zip(&b, f, 2);
        CHECK(!open_text(buf_str(&b), &why) && why);
    }
    buf_free(&b);
}

/**
 * Signed packages of both kinds, and changed ones.
 * @return (void)
 */
static void test_signature(void) {
    const FxFile good[] = {{"manifest.json", MANIFEST}, {"a.js", "one"}};
    for (int rsa = 0; rsa < 2; rsa++) {
        Buf zip = {0}, crx = {0};
        char id[33], got[33];
        const char* why;
        fx_zip(&zip, good, 2);
        fx_crx(&crx, buf_str(&zip), rsa, id);
        ExtPack* p = open_text(buf_str(&crx), &why);
        CHECK(p && holds(p, "a.js", "one"));
        if (p)
            ext_id_of(pack_key(p), got);
        CHECK(p && !strcmp(id, got));
        pack_free(p);
        for (size_t i = 0; i < crx.n; i += 7) {
            crx.p[i] ^= 1;
            p = open_text(buf_str(&crx), &why);
            CHECK(!p);
            pack_free(p);
            crx.p[i] ^= 1;
        }
        buf_free(&zip);
        buf_free(&crx);
    }
}

/**
 * Unpacked folders: links are not followed.
 * @return (void)
 */
static void test_folder(void) {
    char path[600];
    const char* why;
    snprintf(path, sizeof path, "%s/dir", folder);
    os_make_dir(path);
    CHECK(!pack_open(path, &why) && why);
    snprintf(path, sizeof path, "%s/dir/manifest.json", folder);
    file_write(path, S(MANIFEST));
    snprintf(path, sizeof path, "%s/secret", folder);
    file_write(path, S("secret"));
#ifndef _WIN32
    char to[600];
    snprintf(to, sizeof to, "%s/dir/link", folder);
    CHECK(!symlink(path, to));
    snprintf(to, sizeof to, "%s/dir/up", folder);
    CHECK(!symlink(folder, to));
#endif
    snprintf(path, sizeof path, "%s/dir", folder);
    ExtPack* p = pack_open(path, &why);
    CHECK(p && holds(p, "manifest.json", MANIFEST) && pack_folder(p).n);
    CHECK(p && !pack_has(p, S("link")) && !pack_has(p, S("up/secret")) &&
          !pack_has(p, S("../secret")));
    pack_free(p);
}

/**
 * Match patterns and globs.
 * @return (void)
 */
static void test_patterns(void) {
    static const struct {
        const char *pattern, *url;
        int fits;
    } t[] = {
        {"<all_urls>", "https://a.example/x", 1},
        {"<all_urls>", "chrome-extension://abc/x", 0},
        {"<all_urls>", "about:blank", 0},
        {"*://*/*", "http://a.example/", 1},
        {"*://*/*", "file:///etc/passwd", 0},
        {"https://*.a.example/*", "https://a.example/", 1},
        {"https://*.a.example/*", "https://b.a.example/x?y", 1},
        {"https://*.a.example/*", "https://ba.example/", 0},
        {"https://*.a.example/*", "http://a.example/", 0},
        {"https://a.example/x*z", "https://a.example/x/y?z", 1},
        {"https://a.example/x*z", "https://a.example/x/y", 0},
        {"https://a.example/x", "https://a.example/x#y", 1},
        {"http://a.example:81/*", "http://a.example:81/", 1},
        {"http://a.example:81/*", "http://a.example/", 0},
        {"http://a.example:80/*", "http://a.example/", 1},
        {"file:///tmp/*", "file:///tmp/x", 1},
        {"https://a.*/*", "", -1},
        {"https://*a.example/*", "", -1},
        {"https://a.example", "", -1},
        {"chrome://x/*", "", -1},
        {"https:///*", "", -1},
        {"", "", -1},
        {"nothing", "", -1},
    };

    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        ExtPattern p;
        Url u     = {0};
        bool good = pattern_parse(str_c(t[i].pattern), &p);
        CHECK(good == (t[i].fits >= 0));
        if (good && (!url_parse(str_c(t[i].url), NULL, &u) || pattern_fits(&p, &u) != t[i].fits)) {
            fprintf(stderr, "%s %s\n", t[i].pattern, t[i].url);
            CHECK(false);
        }
        if (good)
            url_free(&u);
    }
    CHECK(glob_fits(S("*a?c*"), S("xxabcx"), true) && !glob_fits(S("*a?c*"), S("xxacx"), true));
    CHECK(glob_fits(S("**"), S(""), true) && !glob_fits(S(""), S("a"), true));
    ExtPattern all, site, below;
    pattern_parse(S("<all_urls>"), &all);
    pattern_parse(S("https://a.b.example/*"), &site);
    pattern_parse(S("https://*.b.example/*"), &below);
    CHECK(pattern_covers(&all, &below) && pattern_covers(&below, &site));
    CHECK(!pattern_covers(&site, &below) && !pattern_covers(&below, &all));
}

/**
 * A manifest with comments, texts in two languages and every part that is read.
 * @return (void)
 */
static void test_manifest(void) {
    static const FxFile files[] = {
        {"manifest.json",
         "{ // a comment, with \"quotes\"\n\"manifest_version\": 3, /* and\n one more */\n"
         "\"name\":\"__MSG_appName__\",\"version\":\"1.2\",\"default_locale\":\"de\","
         "\"homepage_url\":\"https://a.example/*//x\","
         "\"permissions\":[\"storage\",\"tabs\",\"wonders\",\"https://a.example/*\"],"
         "\"host_permissions\":[\"<all_urls>\",\"nonsense\"],"
         "\"optional_permissions\":[\"history\"],\"optional_host_permissions\":[\"*://*/*\"],"
         "\"background\":{\"service_worker\":\"/js/sw.js\",\"type\":\"module\"},"
         "\"action\":{\"default_popup\":\"./popup.html\",\"default_icon\":{\"16\":\"a.png\","
         "\"32\":\"/b.png\",\"128\":\"c.png\"}},\"options_ui\":{\"page\":\"options.html\"},"
         "\"content_scripts\":[{\"matches\":[\"https://a.example/*\"],\"js\":[\"a.js\"],"
         "\"run_at\":\"document_start\",\"all_frames\":true,\"world\":\"MAIN\"},7],"
         "\"commands\":{\"go\":{\"suggested_key\":{\"default\":\"Ctrl+Y\",\"mac\":\"Alt+Y\","
         "\"windows\":\"Alt+W\",\"linux\":\"Alt+L\",\"android\":\"Alt+A\"}},"
         "\"other\":{\"suggested_key\":{\"default\":\"Ctrl+U\"}}},"
         "\"declarative_net_request\":{\"rule_resources\":[{\"id\":\"r\",\"enabled\":true,"
         "\"path\":\"r.json\"}]},"
         "\"web_accessible_resources\":[{\"resources\":[\"x/*\"],\"matches\":[\"*://*/*\"]}]}"},
        {"_locales/de/messages.json",
         "{\"appName\":{\"message\":\"Das \\\"Ding\\\"\"},\"only\":{\"message\":\"nur\"}}"},
        {"_locales/en/messages.json",
         "{\"appname\":{\"message\":\"The \\\"thing\\\"\"},\"n\":{\"message\":"
         "\"$A$ of $2, $$5 $ x$\",\"placeholders\":{\"a\":{\"content\":\"$1\"}}}}"},
    };
    Buf b = {0}, s = {0};
    const char* why;
    ExtManifest m;
    fx_zip(&b, files, ARRAY_LEN(files));
    ExtPack* p = open_text(buf_str(&b), &why);
    CHECK(p && manifest_read(p, "abc", &m, &why));
    CHECK_STR(m.name, S("The \"thing\""));
    CHECK_STR(m.home, S("https://a.example/*//x"));
    CHECK(m.perms == (EPB(STORAGE) | EPB(TABS)) && m.optional == EPB(HISTORY));
    CHECK(m.unknown.n == 1 && m.hosts.n == 2 && m.optional_hosts.n == 1);
    CHECK_STR(m.worker, S("js/sw.js"));
    CHECK_STR(m.popup, S("popup.html"));
    CHECK_STR(manifest_icon(m.action_icons, 20), S("b.png"));
    CHECK_STR(manifest_icon(m.action_icons, 500), S("c.png"));
    CHECK_STR(manifest_icon(m.action_icons, 1), S("a.png"));
    CHECK(m.scripts.n == 2 && m.scripts.p[0].run_at == RUN_START && m.scripts.p[0].main_world);
    CHECK(m.scripts.n == 2 && m.scripts.p[0].all_frames && !m.scripts.p[1].matches.n);
    const char* own = os_brand.meta_keys                 ? "Alt+Y"
                      : os_brand.mobile                  ? "Alt+A"
                      : strcmp(os_brand.hint, "Windows") ? "Alt+L"
                                                         : "Alt+W";
    CHECK(m.commands.n == 2 && str_eq(m.commands.p[0].key, str_c(own)));
    CHECK(m.commands.n == 2 && str_eq(m.commands.p[1].key, S("Ctrl+U")));
    CHECK(m.rulesets.n == 1 && m.rulesets.p[0].on && m.shares.n == 1 && m.module);
    const Str args[] = {S("1"), S("7")};
    manifest_message(&m.messages, S("N"), args, 2, &s);
    CHECK_STR(buf_str(&s), S("1 of 7, $5 $ x$"));
    s.n = 0;
    manifest_message(&m.messages, S("ONLY"), NULL, 0, &s);
    manifest_message(&m.messages, S("@@extension_id"), NULL, 0, &s);
    manifest_message(&m.messages, S("missing"), NULL, 0, &s);
    CHECK_STR(buf_str(&s), S("nurabc"));
    manifest_free(&m);
    pack_free(p);
    for (size_t cut = 1; cut < strlen(files[0].text); cut += 3) {
        char* text       = str_dupz(str_n(files[0].text, cut));
        const FxFile f[] = {{"manifest.json", text}};
        b.n              = 0;
        fx_zip(&b, f, 1);
        p = open_text(buf_str(&b), &why);
        CHECK(p && !manifest_read(p, "abc", &m, &why) && why);
        pack_free(p);
        free(text);
    }
    buf_free(&b);
    buf_free(&s);
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    fx_folder(folder);
    test_archive();
    test_signature();
    test_folder();
    test_patterns();
    test_manifest();
    TEST_DONE();
}
