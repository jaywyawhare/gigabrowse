#include "../../src/shell/vault.h"
#include "../scratch.h"
#include "../test.h"
#include "os.h"

#define SHOP "https://shop.test"

/**
 * Start again with an empty store that nobody has opened.
 * @return (void)
 */
static void fresh(void) {
    vault_close();
    secret_free(&secret_stand_in.data);
    secret_stand_in = (SecretStandIn){.owner = true};
}

/**
 * Check the password that an account has, while the vault is open.
 * @param origin (const char*)
 * @param user (const char*)
 * @param pass (const char*) NULL: there is no such account
 * @return (void)
 */
static void has(const char* origin, const char* user, const char* pass) {
    const Login* found = NULL;
    for (size_t i = 0; i < vault_count(); i++)
        if (!strcmp(vault_at(i)->origin, origin) && !strcmp(vault_at(i)->user, user))
            found = vault_at(i);
    CHECK((found != NULL) == (pass != NULL));
    if (!found || !pass)
        return;
    LoginSecret s = {0};
    CHECK(vault_secret(found->id, &s));
    CHECK_STR(s.pass, str_c(pass));
    login_secret_free(&s);
}

/**
 * Read the store anew, as after a restart.
 * @return (void)
 */
static void restart(void) {
    vault_close();
    CHECK(vault_unlock("test"));
}

/**
 * Sign-ins that worked: what they are to what is kept, and what becomes of it.
 * @return (void)
 */
static void keeping(void) {
    const Str shop = S(SHOP), ann = S("ann@mail.test"), bob = S("bob");
    fresh();
    CHECK(vault_judge(shop, ann, S("one\ttwo\\three\nfour")) == VAULT_NEW);
    CHECK(vault_put(shop, ann, S("one\ttwo\\three\nfour")));
    CHECK(vault_put(shop, bob, S("bobs")));
    CHECK(vault_put(S("https://shop.test:8443"), bob, S("another port")));
    restart();
    CHECK(vault_count() == 3);
    has(SHOP, "ann@mail.test", "one\ttwo\\three\nfour");
    CHECK(vault_judge(shop, bob, S("bobs")) == VAULT_SAME);
    CHECK(vault_judge(shop, S(""), S("bobs")) == VAULT_SAME);
    CHECK(vault_judge(shop, bob, S("changed")) == VAULT_CHANGED);
    CHECK(vault_judge(shop, S(""), S("changed")) == VAULT_CHANGED);
    CHECK(vault_judge(S("http://shop.test"), bob, S("bobs")) == VAULT_NEW);
    CHECK(vault_judge(S("https://www.shop.test"), bob, S("bobs")) == VAULT_NEW);
    CHECK(vault_judge(S("null"), bob, S("bobs")) == VAULT_NEVER);
    CHECK(vault_judge(shop, bob, S("")) == VAULT_NEVER);
    os_sleep(2);
    CHECK(vault_put(shop, bob, S("changed")));
    has(SHOP, "bob", "changed");
    LoginSecret s;
    const Login* l[2];
    CHECK(vault_for(shop, l, 2) == 2);
    CHECK_STR(str_c(l[0]->user), bob);
    CHECK(vault_secret(l[0]->id, &s));
    CHECK_STR(s.old, S("bobs"));
    login_secret_free(&s);
    CHECK(vault_for(shop, l, 1) == 2);
    CHECK(vault_for(S("https://sho.test"), l, 2) == 0);
    CHECK(vault_for(S(""), l, 2) == 0);

    CHECK(vault_put(S("https://new.test"), S(""), S("made")));
    CHECK(vault_judge(S("https://new.test"), ann, S("made")) == VAULT_NAMELESS);
    CHECK(vault_put(S("https://new.test"), ann, S("made")));
    has("https://new.test", "", NULL);
    has("https://new.test", "ann@mail.test", "made");
    CHECK(vault_put(shop, S(""), S("newer")));
    CHECK(vault_put(shop, bob, S("newer")));
    has(SHOP, "", NULL);
    has(SHOP, "bob", "newer");

    const char* const* never;
    vault_never(S("https://bank.test"), true);
    vault_never(S("https://bank.test"), true);
    restart();
    CHECK(vault_nevers(&never) == 1);
    CHECK(vault_judge(S("https://bank.test"), bob, S("x")) == VAULT_NEVER);
    vault_never(S("https://bank.test"), false);
    CHECK(vault_nevers(&never) == 0);
}

/**
 * Changing, removing and bringing back.
 * @return (void)
 */
static void editing(void) {
    const Str shop = S(SHOP);
    u64 id = 0, now = 0;
    fresh();
    CHECK(!vault_edit(0, shop, S("ann"), S("p"), S(""), &id));
    CHECK(vault_unlock("test"));
    CHECK(vault_edit(0, shop, S("ann"), S("p"), S("line\nline"), &id));
    CHECK(id && vault_find(id));
    CHECK(vault_edit(0, shop, S("bob"), S("q"), S(""), NULL));
    CHECK(!vault_edit(0, shop, S("bob"), S("r"), S(""), NULL));
    CHECK(!vault_edit(id, shop, S("bob"), S("p"), S(""), &now));
    CHECK(vault_edit(id, shop, S("ann2"), S("p2"), S("note"), &now));
    CHECK(!vault_find(id) && vault_find(now));
    has(SHOP, "ann2", "p2");
    CHECK(vault_remove(now));
    has(SHOP, "ann2", NULL);
    CHECK(!vault_remove(now));
    secret_stand_in.state = SECRET_FAILED;
    CHECK(!vault_undo());
    secret_stand_in.state = SECRET_OK;
    CHECK(vault_undo());
    has(SHOP, "ann2", "p2");
    LoginSecret s;
    CHECK(vault_secret(now, &s));
    CHECK_STR(s.old, S("p"));
    CHECK_STR(s.note, S("note"));
    login_secret_free(&s);
    CHECK(!vault_undo());
    CHECK(vault_remove(now));
    vault_forget_undo();
    CHECK(!vault_undo());
}

/**
 * Check the password that an account had before.
 * @param pass (const char*)
 * @return (void)
 */
static void had(const char* pass) {
    LoginSecret s = {0};
    CHECK(vault_secret(vault_at(0)->id, &s));
    CHECK_STR(s.old, str_c(pass));
    login_secret_free(&s);
}

/**
 * A site that refuses one new password after the other: the one that works is not lost.
 * @return (void)
 */
static void trying(void) {
    fresh();
    buf_puts(&secret_stand_in.data, S("vault\t1\nlogin\t" SHOP "\tann\tworks\n"));
    CHECK(vault_unlock("test"));
    CHECK(vault_put(S(SHOP), S("ann"), S("try1")) && vault_put(S(SHOP), S("ann"), S("try2")));
    has(SHOP, "ann", "try2");
    had("works");
    Buf* b             = &secret_stand_in.data;
    const ptrdiff_t at = str_find(buf_str(b), S("\tworks\t"));
    CHECK(at > 0);
    b->n = (size_t)MAX(at, 0);
    buf_puts(b, S("\tworks\t1\t1\t1600000000000\n"));
    CHECK(vault_put(S(SHOP), S("ann"), S("next")));
    had("try2");
}

/**
 * The lock: nothing is given out without the owner, and it closes by itself.
 * @return (void)
 */
static void locking(void) {
    const Login* l;
    LoginSecret s;
    fresh();
    app.prof.set.vault_lock = 0;
    CHECK(vault_put(S(SHOP), S("ann"), S("p")));
    CHECK(vault_for(S(SHOP), &l, 1) == 1);
    const u64 id = l->id;
    CHECK(vault_locked() && !vault_secret(id, &s));
    secret_stand_in.owner = false;
    CHECK(!vault_unlock("fill in a password"));
    CHECK(secret_stand_in.asked == 1);
    CHECK_STR(str_c(secret_stand_in.why), S("fill in a password"));
    CHECK(vault_locked());
    secret_stand_in.owner = true;
    CHECK(vault_unlock("x") && vault_unlock("x"));
    CHECK(secret_stand_in.asked == 2);
    CHECK(vault_prove("export"));
    CHECK(secret_stand_in.asked == 3);
    CHECK(vault_secret(id, &s));
    login_secret_free(&s);
    vault_lock();
    CHECK(vault_locked() && !vault_secret(id, &s));
    CHECK(vault_unlock("x"));
    const f64 was   = vault_limits[0];
    vault_limits[0] = -1;
    CHECK(vault_locked() && !vault_secret(id, &s));
    vault_limits[0] = was;
    CHECK(vault_locked());
}

/**
 * A store that cannot be read is left as it is, and what later versions write into it is kept.
 * @return (void)
 */
static void damaged(void) {
    VaultCount c;
    fresh();
    buf_puts(&secret_stand_in.data, S("something else entirely"));
    CHECK(vault_state() == SECRET_FAILED);
    CHECK(!vault_put(S(SHOP), S("ann"), S("p")));
    CHECK(vault_judge(S(SHOP), S("ann"), S("p")) == VAULT_NEVER);
    CHECK(!vault_add(&(LoginRow){.url = S(SHOP), .pass = S("p")}, 1, &c));
    CHECK_STR(buf_str(&secret_stand_in.data), S("something else entirely"));

    fresh();
    CHECK(vault_put(S(SHOP), S("ann"), S("p")));
    vault_close();
    secret_stand_in.state = SECRET_DENIED;
    CHECK(vault_state() == SECRET_DENIED && vault_count() == 0);
    CHECK(!vault_put(S(SHOP), S("bob"), S("p")));
    secret_stand_in.state = SECRET_OK;
    CHECK(vault_state() == SECRET_DENIED);
    vault_retry();
    CHECK(vault_state() == SECRET_OK && vault_count() == 1);

    const Login* l        = vault_at(0);
    const u64 id          = l->id;
    secret_stand_in.state = SECRET_FAILED;
    CHECK(!vault_remove(id) && !vault_undo());
    secret_stand_in.state = SECRET_OK;
    CHECK(vault_find(id) != NULL);

    fresh();
    buf_puts(&secret_stand_in.data, S("vault\t7\nlogin\t" SHOP "\tann\tp\tnote\told\t1\t2\t3\tkey\n"
                                      "passkey\ta\\tb\nlogin\ttoo short\n"));
    CHECK(vault_count() == 1);
    CHECK(vault_put(S(SHOP), S("bob"), S("p")));
    CHECK(vault_put(S(SHOP), S("ann"), S("q")));
    CHECK(str_find(buf_str(&secret_stand_in.data), S("\npasskey\ta\\tb\n")) > 0);
    CHECK(str_find(buf_str(&secret_stand_in.data), S("\tkey\n")) > 0);
    CHECK(str_find(buf_str(&secret_stand_in.data), S("\nlogin\ttoo short\n")) > 0);
}

/**
 * Read a table and add what is in it to an empty store.
 * @param table (const char*)
 * @param c (VaultCount*)
 * @param got (CsvLogins*) without its rows
 * @return (void)
 */
static void import(const char* table, VaultCount* c, CsvLogins* got) {
    Buf b = {0};
    fresh();
    buf_puts(&b, str_c(table));
    CHECK(csv_read(&b, got));
    CHECK(vault_add(got->rows.p, got->rows.n, c));
    csv_free(got);
    secret_free(&b);
    CHECK(vault_unlock("test"));
}

/**
 * Check the key for one-time codes of the first account of a site.
 * @param origin (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void code_is(const char* origin, const char* want) {
    const Login* l;
    LoginSecret s;
    CHECK(vault_for(str_c(origin), &l, 1) == 1);
    CHECK(l->code == (*want != 0) && vault_secret(l->id, &s));
    CHECK_STR(s.code, str_c(want));
    login_secret_free(&s);
}

/**
 * Keys for one-time codes stay with their account through changes, Undo, another device that knows
 * nothing of them, and the file that is written; they are given to nobody while it is locked.
 * @return (void)
 */
static void test_codes(void) {
    const Login* l;
    u64 now = 0;
    CHECK(vault_for(S(SHOP), &l, 1) == 1);
    CHECK(!vault_code(l->id, S("not a key!")) && vault_code(l->id, S(" jbswy3dpehpk3pxp ")));
    code_is(SHOP, "jbswy3dpehpk3pxp");
    CHECK(vault_for(S(SHOP), &l, 1) == 1 &&
          vault_edit(l->id, S(SHOP), S("eve"), S("new"), S("note"), &now));
    code_is(SHOP, "jbswy3dpehpk3pxp");
    CHECK(vault_put(S(SHOP), S("eve"), S("newer")));
    CHECK(vault_remove(now) && vault_undo());
    code_is(SHOP, "jbswy3dpehpk3pxp");
    LoginRow row = {.url = S(SHOP), .user = S("eve"), .pass = S("pw"), .note = S(""), .old = S("")};
    CHECK(vault_merge(&row, 1));
    code_is(SHOP, "jbswy3dpehpk3pxp");
    char path[700];
    Buf table = {0};
    ScratchPath dir;
    CHECK(scratch_new(dir, "codes"));
    snprintf(path, sizeof path, "%s/codes.csv", dir);
    CHECK(passwords_write(path) && file_read(path, &table) && scratch_free(dir));
    CHECK(str_find(buf_str(&table), S("name,url,username,password,note,OTPAuth\n")) == 0);
    CHECK(str_find(buf_str(&table), S(",otpauth://totp/shop.test:eve?secret=jbswy3dpehpk3pxp&"
                                      "issuer=shop.test\n")) > 0);
    CHECK(str_find(buf_str(&table), S(",otpauth://totp/B:ann?secret=JBSWY3DPEHPK3PXP&digits=8\n")) >
          0);
    buf_free(&table);
    row.code = S("");
    CHECK(vault_merge(&row, 1));
    code_is(SHOP, "");
    CHECK(vault_code(now, S("JBSWY3DPEHPK3PXP")) && vault_code(now, S("")));
    code_is(SHOP, "");
    vault_lock();
    CHECK(!vault_code(now, S("JBSWY3DPEHPK3PXP")));
    CHECK(vault_unlock("test"));
}

/**
 * The tables of five programs, and our own.
 * @return (void)
 */
static void tables(void) {
    const Login* l;
    VaultCount c;
    CsvLogins got;
    import("name,url,username,password,note\r\n"
           "shop.test,https://shop.test/login?x=1,ann,\"a,\"\"b\"\"\",\"two\nlines\"\r\n"
           "shop.test,https://shop.test/,ann,other,\r\n"
           "shop.test,https://shop.test/again,ann,\"a,\"\"b\"\"\",\r\n"
           "app,android://abc==@com.app/,ann,x,\r\n"
           ",http://plain.test:8080/,,y,",
           &c, &got);
    CHECK(c.added == 2 && c.differ == 1 && c.known == 1 && c.no_site == 1);
    has(SHOP, "ann", "a,\"b\"");
    has("http://plain.test:8080", "", "y");
    LoginSecret s;
    CHECK(vault_for(S(SHOP), &l, 1) == 1 && vault_secret(l->id, &s));
    CHECK_STR(s.old, S("other"));
    login_secret_free(&s);
    CHECK(vault_add(&(LoginRow){.url = S(SHOP), .user = S("ann"), .pass = S("third")}, 1, &c));
    CHECK(c.clash == 1 && !c.differ);
    CHECK(vault_add(&(LoginRow){.url = S(SHOP), .user = S("ann"), .pass = S("other")}, 1, &c));
    CHECK(c.known == 1 && !c.clash);

    import("Title,URL,Username,Password,Notes,OTPAuth\n"
           "shop.test (ann),https://shop.test/,ann,pw,,otpauth://totp/x?secret=A\n"
           "none,,bob,pw,,\n",
           &c, &got);
    CHECK(c.added == 1 && c.no_site == 1 && got.code_keys == 1);

    import("\"url\",\"username\",\"password\",\"httpRealm\",\"formActionOrigin\",\"guid\","
           "\"timeCreated\",\"timeLastUsed\",\"timePasswordChanged\"\n"
           "\"https://shop.test\",\"ann\",\"pw\",,\"https://shop.test\",\"{1}\",\"1600000000000\","
           "\"1700000000000\",\"1650000000000\"\n",
           &c, &got);
    CHECK(c.added == 1);
    CHECK(vault_at(0)->made == 1600000000000 && vault_at(0)->used == 1700000000000 &&
          vault_at(0)->changed == 1650000000000);

    import("folder,favorite,type,name,notes,fields,reprompt,login_uri,login_username,"
           "login_password,login_totp\n"
           ",,login,Shop,,,0,\"https://shop.test/a,https://other.test\",ann,pw,\n"
           ",,login,Bare,,,0,bare.test,ann,pw,\n"
           ",,note,Secret,text,,0,,,,\n"
           ",,login,Empty,,,0,https://empty.test,ann,,\n",
           &c, &got);
    CHECK(c.added == 2 && c.no_pass == 1 && got.others == 1);
    has(SHOP, "ann", "pw");
    has("https://bare.test", "ann", "pw");

    import("\xEF\xBB\xBFTitle,Url,Username,Password,OTPAuth,Favorite,Archived,Tags,Notes\n"
           "Shop,https://shop.test/x,ann,pw,,false,false,,hello\n",
           &c, &got);
    CHECK(c.added == 1);

    import("Title,URL,Username,Password,Notes,OTPAuth\n"
           "a,https://shop.test/,ann,pw,,JBSW Y3DP EHPK 3PXP\n"
           "b,https://b.test/,ann,pw,,\"otpauth://totp/B:ann?secret=JBSWY3DPEHPK3PXP&digits=8\"\n"
           "c,https://c.test/,ann,pw,,otpauth://hotp/C?secret=JBSWY3DPEHPK3PXP&counter=1\n",
           &c, &got);
    CHECK(c.added == 3 && c.codes == 3 && !got.code_keys);
    code_is(SHOP, "JBSW Y3DP EHPK 3PXP");
    code_is("https://b.test", "otpauth://totp/B:ann?secret=JBSWY3DPEHPK3PXP&digits=8");
    code_is("https://c.test", "otpauth://hotp/C?secret=JBSWY3DPEHPK3PXP&counter=1");
    CHECK(vault_add(&(LoginRow){.url  = S("https://c.test"),
                                .user = S("ann"),
                                .pass = S("pw"),
                                .code = S("JBSWY3DPEHPK3PXP")},
                    1, &c));
    CHECK(c.known == 1 && !c.codes);
    code_is("https://c.test", "otpauth://hotp/C?secret=JBSWY3DPEHPK3PXP&counter=1");
    test_codes();

    Buf out = {0}, bad = {0};
    csv_put(&out, NULL, false);
    csv_put(
        &out,
        &(LoginRow){.url = S(SHOP), .user = S("a,b"), .pass = S(" \"x\"\n;"), .note = S("n\r\nm")},
        false);
    buf_putc(&out, 0);
    import(out.p, &c, &got);
    CHECK(c.added == 1);
    has(SHOP, "a,b", " \"x\"\n;");
    buf_free(&out);
    buf_puts(&bad, S("just,some,table\n1,2,3\n"));
    CHECK(!csv_read(&bad, &got));
    csv_free(&got);
    buf_free(&bad);
}

/**
 * Tables that a spreadsheet has saved in its own encoding, and one with too many rows: all that is
 * left out is counted, since the user is about to delete the file.
 * @return (void)
 */
static void odd_tables(void) {
    static const char wide[] = "\xFF\xFEu\0r\0l\0,\0p\0a\0s\0s\0w\0o\0r\0d\0\n\0"
                               "h\0t\0t\0p\0s\0:\0/\0/\0w\0.\0t\0,\0\xE9\0\x3A\x04\n\0";
    VaultCount c;
    CsvLogins got;
    import("url,username,password\nhttps://shop.test,ann,caf\xE9\n", &c, &got);
    has(SHOP, "ann", "caf\xC3\xA9");
    Buf b = {0};
    fresh();
    buf_put(&b, wide, sizeof wide - 1);
    CHECK(csv_read(&b, &got) && got.rows.n == 1);
    CHECK_STR(got.rows.p[0].pass, S("\xC3\xA9\xD0\xBA"));
    csv_free(&got);
    secret_free(&b);
    buf_puts(&b, S("url,username,password\n"));
    for (int i = 0; i < 100003; i++)
        buf_printf(&b, "https://shop.test,u%d,p\n", i);
    CHECK(csv_read(&b, &got) && vault_add(got.rows.p, got.rows.n, &c));
    CHECK(c.added + c.full + got.over == 100003 && c.added == vault_count() && got.over == 3);
    csv_free(&got);
    secret_free(&b);
}

/**
 * Count the characters of a text that are in a set.
 * @param s (Str)
 * @param set (const char*)
 * @return (size_t)
 */
static size_t count_of(Str s, const char* set) {
    size_t n = 0;
    for (size_t i = 0; i < s.n; i++)
        n += strchr(set, s.p[i]) != NULL;
    return n;
}

/**
 * Made passwords: the wishes, and before them the rules of the site.
 * @return (void)
 */
static void making(void) {
    static const char lower[] = "abcdefghijklmnopqrstuvwxyz", digit[] = "0123456789",
                      upper[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

    for (int i = 0; i < 300; i++) {
        Buf b      = {0};
        GenPrefs p = {.length = 20, .kinds = GEN_ALL};
        pass_generate(&p, S(""), 0, 0, &b);
        Str s = buf_str(&b);
        CHECK(s.n == 20 && count_of(s, lower) && count_of(s, digit) && count_of(s, upper));
        CHECK(count_of(s, lower) + count_of(s, digit) + count_of(s, upper) < 20);
        CHECK(pass_bits(s, S(""), S("")) > 80);
        b.n        = 0;
        p.readable = true;
        pass_generate(&p, S(""), 0, 0, &b);
        s = buf_str(&b);
        CHECK(s.n == 20 && !count_of(s, "Il1|O0o") && s.p[6] == '-' && s.p[13] == '-');
        b.n = 0;
        pass_generate(&p, S(""), 0, 12, &b);
        CHECK(b.n == 12);
        b.n = 0;
        pass_generate(&p, S("minlength: 30; allowed: lower, digit"), 0, 0, &b);
        s = buf_str(&b);
        CHECK(s.n == 30 && count_of(s, lower) + count_of(s, digit) == 30);
        b.n = 0;
        p   = (GenPrefs){.length = 16, .kinds = GEN_DIGIT};
        pass_generate(&p, S(""), 0, 0, &b);
        CHECK(count_of(buf_str(&b), digit) == 16);
        b.n = 0;
        pass_generate(&p, S("required: lower; required: [!?]; max-consecutive: 1; maxlength: 10;"),
                      0, 0, &b);
        s = buf_str(&b);
        CHECK(s.n == 10 && count_of(s, lower) >= 1 && count_of(s, "!?") >= 1);
        for (size_t k = 1; k < s.n; k++)
            CHECK(s.p[k] != s.p[k - 1]);
        buf_free(&b);
    }
}

/**
 * Which passwords are weak, and which are used on several sites.
 * @return (void)
 */
static void checking(void) {
    static const char* const weak[]   = {"password1", "Summer2024!", "qwerty123", "aaaaaaaaaaaa",
                                         "ann1990",   "shoptest!",   "abc123456", "P@ssw0rd"};
    static const char* const strong[] = {"correct horse battery staple", "h7#kQz!vR2pW",
                                         "vuhzab-7gymwe-nuppaG"};
    for (size_t i = 0; i < ARRAY_LEN(weak); i++)
        CHECK(pass_bits(str_c(weak[i]), S("ann@mail.test"), S("shoptest.com")) < PASS_WEAK);
    for (size_t i = 0; i < ARRAY_LEN(strong); i++)
        CHECK(pass_bits(str_c(strong[i]), S("ann@mail.test"), S("shop.test")) >= PASS_WEAK);
    fresh();
    CHECK(vault_put(S(SHOP), S("ann"), S("vuhzab-7gymwe-nuppaG")));
    CHECK(vault_put(S("https://www.shop.test"), S("ann"), S("vuhzab-7gymwe-nuppaG")));
    vault_check();
    CHECK(!vault_at(0)->reused && !vault_at(0)->weak);
    CHECK(vault_put(S("https://other.test"), S("ann"), S("vuhzab-7gymwe-nuppaG")));
    CHECK(vault_put(S("https://weak.test"), S("ann"), S("password1")));
    vault_check();
    size_t reused = 0, weak_ones = 0;
    for (size_t i = 0; i < vault_count(); i++) {
        reused += vault_at(i)->reused > 0;
        weak_ones += vault_at(i)->weak;
    }
    CHECK(reused == 3 && weak_ones == 1);
}

/**
 * Damaged texts of all kinds neither crash nor lose what is in the store.
 * @return (void)
 */
static void anything(void) {
    static const char* const seeds[] = {
        "vault\t1\nlogin\thttps://a.test\tu\tp\tn\to\t1\t2\t3\nnever\thttps://b.test\nx\ty\n",
        "url,username,password\nhttps://a.test,\"u\"\"\",\"p\n\"\n",
        "minlength: 8; required: lower; required: [-!\"]; allowed: ascii-printable, [ab]];"};
    u32 r = 7;
    for (int i = 0; i < 6000; i++) {
        const Str s = str_c(seeds[i % 3]);
        Buf b       = {0};
        buf_puts(&b, s);
        for (int k = 0; k < 4; k++) {
            r                = r * 1103515245 + 12345;
            b.p[r / 7 % b.n] = "\t\n\\\",[]:;\"ab\0"[r / 65536 % 14];
        }
        b.n = r % 5 ? b.n : r / 256 % b.n;
        if (i % 3 == 0) {
            fresh();
            buf_puts(&secret_stand_in.data, buf_str(&b));
            const size_t n = vault_count();
            const bool ok  = vault_put(S("https://z.test"), S("z"), S("z"));
            CHECK(!ok || vault_count() == n + 1);
        } else if (i % 3 == 1) {
            CsvLogins c;
            csv_read(&b, &c);
            csv_free(&c);
        } else {
            Buf out = {0};
            pass_generate(&(GenPrefs){.length = (int)(r % 70), .kinds = (u8)(r / 512 % 16)},
                          buf_str(&b), (int)(r / 1024 % 40), (int)(r / 4096 % 40), &out);
            CHECK(out.n >= 1 && out.n <= GEN_MOST);
            buf_free(&out);
        }
        buf_free(&b);
    }
}

/**
 * Run all tests.
 * @return (int) the exit status
 */
int main(void) {
    keeping();
    editing();
    trying();
    locking();
    damaged();
    tables();
    odd_tables();
    making();
    checking();
    anything();
    fresh();
    TEST_DONE();
}
