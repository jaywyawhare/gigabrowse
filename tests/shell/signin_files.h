#ifndef TEST_SIGNIN_FILES_H
#define TEST_SIGNIN_FILES_H
#include "../../src/shell/vault.h"
#include "sqlfile.h"
#include <openssl/evp.h>
#include <openssl/sha.h>

#define CHROME_US(ms) ((i64)(((ms) + 11644473600000.0) * 1000))
#define DAY 86400e3
#define PASSWORD "a password of the test"

typedef struct Made {
    const char *host, *name, *value, *top, *attrs, *path;
    int same;
    bool session, over, open, script, plain;
    const char* sealed_for;
} Made;

/**
 * Encrypt a value as Chromium does on a Mac.
 * @param password (const char*)
 * @param host (const char*) for the hash before it, or NULL
 * @param value (const char*)
 * @param out (Buf*)
 * @return (void)
 */
__attribute__((unused)) static void seal(const char* password, const char* host, const char* value,
                                         Buf* out) {
    u8 key[16], sha[32], box[4200];
    Buf in   = {0};
    int most = 0, last = 0;
    const int rounds = secret_cookie_rounds() == 1 ? 1 : 1003;
    PKCS5_PBKDF2_HMAC_SHA1(password, (int)strlen(password), (const u8*)"saltysalt", 9, rounds, 16,
                           key);
    if (host)
        buf_put(&in, SHA256((const u8*)host, strlen(host), sha), 32);
    buf_puts(&in, str_c(value));
    CHECK(in.n < 4096);
    EVP_CIPHER_CTX* x = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(x, EVP_aes_128_cbc(), NULL, key, (const u8*)"                ");
    EVP_EncryptUpdate(x, box, &most, (const u8*)in.p, (int)in.n);
    EVP_EncryptFinal_ex(x, box + most, &last);
    EVP_CIPHER_CTX_free(x);
    buf_puts(out, secret_cookie_rounds() == 1 ? S("v11") : S("v10"));
    buf_put(out, box, (size_t)(most + last));
    buf_free(&in);
}

/**
 * Make a file "Cookies" of Chromium.
 * @param m (const Made*)
 * @param n (int)
 * @param version (int) of the file: from 24 on values have a hash
 * @param set (f64) when they were written last, wall_ms
 * @return (Buf)
 */
__attribute__((unused)) static Buf chromium_cookies(const Made* m, int n, int version, f64 set) {
    Db d;
    char v[8];
    begin_db(&d);
    snprintf(v, sizeof v, "%d", version);
    ROW(&d, TEXT("mmap_status"), TEXT("-1"));
    ROW(&d, TEXT("version"), TEXT(v));
    end_table(&d, "meta",
              "CREATE TABLE meta(key LONGVARCHAR NOT NULL UNIQUE PRIMARY KEY, value LONGVARCHAR)");
    for (int i = 0; i < n; i++) {
        const Made* c = &m[i];
        Buf box       = {0};
        if (!c->plain)
            seal(PASSWORD, version >= 24 ? c->sealed_for ? c->sealed_for : c->host : NULL, c->value,
                 &box);
        const i64 ends = c->session ? 0 : CHROME_US(wall_ms() + (c->over ? -DAY : 90 * DAY));
        ROW(&d, INT(CHROME_US(set - DAY)), TEXT(c->host), TEXT(c->top ? c->top : ""), TEXT(c->name),
            TEXT(c->plain ? c->value : ""), BYTES(buf_str(&box)), TEXT(c->path ? c->path : "/"),
            INT(ends), INT(!c->open), INT(!c->script), INT(CHROME_US(set + i * 1000)),
            INT(!c->session), INT(!c->session), INT(1), INT(c->same - 1), INT(2), INT(443),
            INT(CHROME_US(set)), INT(0), INT(0));
        buf_free(&box);
    }
    end_table(&d, "cookies",
              "CREATE TABLE cookies(creation_utc INTEGER NOT NULL,host_key TEXT NOT NULL,"
              "top_frame_site_key TEXT NOT NULL,name TEXT NOT NULL,value TEXT NOT NULL,"
              "encrypted_value BLOB NOT NULL,path TEXT NOT NULL,expires_utc INTEGER NOT NULL,"
              "is_secure INTEGER NOT NULL,is_httponly INTEGER NOT NULL,last_access_utc INTEGER NOT "
              "NULL,has_expires INTEGER NOT NULL,is_persistent INTEGER NOT NULL,priority INTEGER "
              "NOT NULL,samesite INTEGER NOT NULL,source_scheme INTEGER NOT NULL,source_port "
              "INTEGER NOT NULL,last_update_utc INTEGER NOT NULL,source_type INTEGER NOT "
              "NULL,has_cross_site_ancestor INTEGER NOT NULL)");
    return end_db(&d);
}

/**
 * Make a file "Device Bound Sessions" of Chromium with one site.
 * @param site (const char*)
 * @return (Buf)
 */
__attribute__((unused)) static Buf bound_sessions(const char* site) {
    Db d;
    begin_db(&d);
    ROW(&d, TEXT(site), BYTES(S("\x0a\x05proto")));
    end_table(&d, "dbsc_session_tbl",
              "CREATE TABLE dbsc_session_tbl (key TEXT PRIMARY KEY, proto BLOB)");
    return end_db(&d);
}

/**
 * Make a cookies.sqlite of Firefox.
 * @param m (const Made*)
 * @param n (int)
 * @param ms (bool) times of the end are milliseconds, as since version 16
 * @param set (f64)
 * @return (Buf)
 */
__attribute__((unused)) static Buf gecko_cookies(const Made* m, int n, bool ms, f64 set) {
    Db d;
    begin_db(&d);
    for (int i = 0; i < n; i++) {
        const Made* c = &m[i];
        const f64 end = wall_ms() + (c->over ? -DAY : 90 * DAY);
        ROW(&d, NUL, TEXT(c->attrs ? c->attrs : ""), TEXT(c->name), TEXT(c->value), TEXT(c->host),
            TEXT(c->path ? c->path : "/"), INT((i64)(ms ? end : end / 1000)),
            INT((i64)((set + i * 1000) * 1000)), INT((i64)((set - DAY) * 1000)), INT(!c->open),
            INT(!c->script), INT(0), INT(c->same ? c->same - 1 : 256), INT(2), INT(c->top != NULL),
            INT((i64)(set * 1000)));
    }
    end_table(&d, "moz_cookies",
              "CREATE TABLE moz_cookies (id INTEGER PRIMARY KEY, originAttributes TEXT NOT NULL "
              "DEFAULT '', name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, "
              "lastAccessed INTEGER, creationTime INTEGER, isSecure INTEGER, isHttpOnly INTEGER, "
              "inBrowserElement INTEGER DEFAULT 0, sameSite INTEGER DEFAULT 0, schemeMap INTEGER "
              "DEFAULT 0, isPartitionedAttributeSet INTEGER DEFAULT 0, updateTime INTEGER, "
              "CONSTRAINT moz_uniqueid UNIQUE (name, host, path, originAttributes))");
    return end_db(&d);
}

/**
 * Append a number of four bytes, the lowest first.
 * @param b (Buf*)
 * @param v (u32)
 * @return (void)
 */
__attribute__((unused)) static void put_small(Buf* b, u32 v) {
    for (int i = 0; i < 4; i++)
        buf_putc(b, (char)(v >> 8 * i));
}

/**
 * Make a Cookies.binarycookies of Safari, all in one page.
 * @param m (const Made*) same: 0 not said, 1 none, 2 lax, 3 strict
 * @param n (int)
 * @param set (f64)
 * @return (Buf)
 */
__attribute__((unused)) static Buf safari_cookies(const Made* m, int n, f64 set) {
    static const u32 same[] = {0, 0x20, 0x28, 0x38};
    Buf list = {0}, all = {0}, page = {0};
    buf_put(&page, "\0\0\1\0", 4);
    put_small(&page, (u32)n);
    for (int i = 0; i < n; i++) {
        const Made* c        = &m[i];
        const char* texts[4] = {c->host, c->name, c->path ? c->path : "/", c->value};
        Buf one = {0}, tail = {0};
        f64 times[2] = {c->session ? 0
                                   : (wall_ms() + (c->over ? -DAY : 90 * DAY) - 978307200e3) / 1e3,
                        (set - 978307200e3) / 1e3};
        u32 at[4];
        for (int k = 0; k < 4; k++) {
            at[k] = (u32)(56 + tail.n);
            buf_put(&tail, texts[k], strlen(texts[k]) + 1);
        }
        put_small(&one, (u32)(56 + tail.n));
        put_small(&one, 0);
        put_small(&one, (c->open ? 0 : 1) | (c->script ? 0 : 4) | same[c->same]);
        put_small(&one, 0);
        for (int k = 0; k < 4; k++)
            put_small(&one, at[k]);
        buf_put(&one, "\0\0\0\0\0\0\0", 8);
        buf_put(&one, times, sizeof times);
        buf_puts(&one, buf_str(&tail));
        put_small(&page, (u32)(12 + 4 * (size_t)n + list.n));
        buf_puts(&list, buf_str(&one));
        buf_free(&one);
        buf_free(&tail);
    }
    put_small(&page, 0);
    buf_puts(&page, buf_str(&list));
    buf_puts(&all, S("cook"));
    put_big(&all, 4, 1);
    put_big(&all, 4, page.n);
    buf_puts(&all, buf_str(&page));
    put_big(&all, 4, 0);
    buf_puts(&all, S("\x07\x17\x20\x05"));
    buf_free(&list);
    buf_free(&page);
    return all;
}
#endif
