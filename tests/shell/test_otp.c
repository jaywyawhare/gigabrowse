#include "../../src/shell/otp.h"
#include "../../src/shell/sync.h"
#include "../../src/shell/window_priv.h"
#define plat_dialog answer_dialog
static int answer_dialog(Win* win, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                         bool* suppress);
#include "../../src/shell/otp_page.c"
#undef plat_dialog
#include "ext_app.h"

#define KEY "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ"
#define LINK "otpauth://totp/Shop:ann?secret=" KEY "&issuer=Shop"

static int answer = 1, dialogs;

/**
 * Stand in for plat_dialog.
 * @param win (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int)
 */
static int answer_dialog(Win* win, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                         bool* suppress) {
    UNUSED(win);
    UNUSED(heading);
    UNUSED(deflt);
    UNUSED(out);
    UNUSED(suppress);
    CHECK(kind == 1 && str_find(msg, S("ann")) >= 0 && str_find(msg, S("localhost")) >= 0);
    CHECK(str_find(msg, S("secret=")) < 0);
    dialogs++;
    return answer;
}

/**
 * Check a code.
 * @param key (const char*)
 * @param s (f64) seconds since 1970
 * @param want (const char*)
 * @return (void)
 */
static void code(const char* key, f64 s, const char* want) {
    Otp o;
    char is[12] = "";
    CHECK(otp_parse(str_c(key), &o) && otp_code(&o, s * 1000, is));
    CHECK_STR(str_c(is), str_c(want));
}

/**
 * The examples of RFC 6238, and links as sites write them.
 * @return (void)
 */
static void test_codes(void) {
#define LONG(n, hash, key) "otpauth://totp/x?algorithm=" hash "&digits=8&secret=" key
#define KEY32 "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZA===="
#define KEY64                                                                                      \
    "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQGEZDGNBVGY"   \
    "3TQOJQGEZDGNA="

    static const struct {
        f64 at;
        const char *one, *two, *five;
    } rfc[] = {{59, "94287082", "46119246", "90693936"},
               {1111111109, "07081804", "68084774", "25091201"},
               {1111111111, "14050471", "67062674", "99943326"},
               {1234567890, "89005924", "91819424", "93441116"},
               {2000000000, "69279037", "90698825", "38618901"},
               {20000000000, "65353130", "77737706", "47863826"}};

    static const char* const bad[] = {"",
                                      "A",
                                      "JBSW1",
                                      "otpauth://hotp/x?secret=" KEY "&counter=x",
                                      "otpauth://totp/x",
                                      "otpauth://totp/x?secret=",
                                      "otpauth://totp/x?secret=" KEY "&digits=9",
                                      "otpauth://totp/x?secret=" KEY "&digits=six",
                                      "otpauth://totp/x?secret=" KEY "&period=0",
                                      "otpauth://totp/x?secret=" KEY "&algorithm=MD5",
                                      "otpauth-migration://offline?data=abc",
                                      "steam://1",
                                      ("https://shop.test/?secret=" KEY)};
    for (size_t i = 0; i < ARRAY_LEN(rfc); i++) {
        code(LONG(8, "SHA1", KEY), rfc[i].at, rfc[i].one);
        code(LONG(8, "SHA256", KEY32), rfc[i].at, rfc[i].two);
        code(LONG(8, "sha512", KEY64), rfc[i].at, rfc[i].five);
    }
    code(KEY, 59, "287082");
    code("gezd gnbv gy3t qojq  gezd-gnbv-gy3t-qojq", 59, "287082");
    code("OTPAuth://TOTP/Shop%3Aann?issuer=Shop&secret=" KEY "&period=30", 59, "287082");
    code("otpauth://totp/x?secret=" KEY "%3D%3D&period=60#top", 119, "287082");
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        CHECK(!otp_known(str_c(bad[i])));
    Otp o;
    CHECK(otp_parse(S(KEY), &o) && otp_left(&o, 59000) == 1 && otp_left(&o, 60000) == 30);
    Buf b = {0};
    otp_link(S("gezd gnbv"), S("a.test"), S("ann b@c"), &b);
    CHECK_STR(buf_str(&b), S("otpauth://totp/a.test:ann%20b%40c?secret=gezdgnbv&issuer=a.test"));
    buf_free(&b);
}

/**
 * Draw a picture code into a larger picture.
 * @param q (const QrCode*)
 * @param size (int) of a module
 * @param turn (int) quarters
 * @param side (int*) of the picture
 * @return (u8*)
 */
static u8* draw(const QrCode* q, int size, int turn, int* side) {
    const int n = q->n, w = *side = (n + 9) * size + 3;
    u8* p = xcalloc((size_t)w * (size_t)w, 1);
    for (int y = 0; y < n * size; y++)
        for (int x = 0; x < n * size; x++) {
            const int mx = x / size, my = y / size, k = n - 1;
            const int fx = turn == 0 ? mx : turn == 1 ? my : turn == 2 ? k - mx : k - my;
            const int fy = turn == 0 ? my : turn == 1 ? k - mx : turn == 2 ? k - my : mx;
            p[(size_t)(y + 5 * size) * (size_t)w + (size_t)(x + 3 * size)] = q->dark[fy][fx];
        }
    return p;
}

/**
 * Picture codes of all sizes and turns are read, some dirt does no harm, and more is noticed.
 * @return (void)
 */
static void test_pictures(void) {
    QrCode q;
    Buf text = {0}, out = {0};
    int side;
    for (int n = 1; n <= 210; n += 11) {
        while ((int)text.n < n)
            buf_putc(&text, (char)('!' + text.n * 7 % 90));
        CHECK(qr_make(buf_str(&text), &q));
        for (int size = 1; size <= 7; size += size == 1 ? 1 : 3)
            for (int turn = 0; turn < 4; turn++) {
                u8* p = draw(&q, size, turn, &side);
                out.n = 0;
                CHECK(qr_read(p, side, side, &out));
                CHECK_STR(buf_str(&out), buf_str(&text));
                free(p);
            }
    }
    CHECK(qr_make(S(LINK), &q));
    const int from = q.n / 2 - 3;
    for (int most = 6; most <= 24; most += 18) {
        QrCode r = q;
        for (int y = from; y < from + most && y < q.n; y++)
            for (int x = from; x < from + most && x < q.n; x++)
                r.dark[y][x] = 0;
        u8* p = draw(&r, 4, 0, &side);
        out.n = 0;
        CHECK(qr_read(p, side, side, &out) == (most == 6));
        CHECK_STR(buf_str(&out), str_c(most == 6 ? LINK : ""));
        free(p);
    }
    u32 r = 5;
    for (int i = 0; i < 1500; i++) {
        QrCode d = q;
        for (int k = i % 400; k-- > 0;) {
            r = r * 1664525 + 1013904223;
            d.dark[(r >> 8) % (u32)q.n][(r >> 20) % (u32)q.n] ^= 1;
        }
        u8* p = draw(&d, 1 + i % 3, i % 4, &side);
        out.n = 0;
        if (qr_read(p, side, side, &out) && i % 400 < 5)
            CHECK_STR(buf_str(&out), S(LINK));
        free(p);
    }
    buf_free(&text);
    buf_free(&out);
}

/**
 * Damaged links are refused or read, and nothing else happens.
 * @return (void)
 */
static void test_damaged(void) {
    u32 r = 3;
    char is[12];
    for (int i = 0; i < 200000; i++) {
        char link[] = LINK "&digits=6&period=30&algorithm=SHA256";
        size_t n    = sizeof link - 1;
        for (int k = 1 + i % 4; k-- > 0;) {
            r = r * 1664525 + 1013904223;
            if (r & 64)
                n = MIN(n, (r >> 8) % sizeof link);
            else
                link[(r >> 8) % (sizeof link - 1)] =
                    r & 32 ? (char)(r >> 24) : "%=&?#+"[(r >> 24) % 6];
        }
        char* own = str_dupz(str_n(link, n));
        Otp o;
        if (otp_parse(str_n(own, n), &o))
            CHECK(otp_code(&o, 1e12, is) && strlen(is) == (size_t)o.digits && o.period > 0);
        free(own);
    }
}

#define HEAD "<!doctype html><body style='margin:30px;background:"
static char shown[8000];
static Route routes[] = {
    {"/setup", "text/html", shown, 0, 0, 0, 0},
    {"/none", "text/html", HEAD "white'><p>Nothing here</p>", 0, 0, 0, 0},
    {"/code", "text/html", HEAD "white'><input id=c autocomplete=one-time-code>", 0, 0, 0, 0},
    {0}};

/**
 * Make the page that shows a picture code, dark on light or the other way round.
 * @param text (const char*)
 * @param light (const char*) color
 * @param dark (const char*)
 * @return (void)
 */
static void put_page(const char* text, const char* light, const char* dark) {
    QrCode q;
    Buf b = {0};
    CHECK(qr_make(str_c(text), &q));
    for (int y = 0; y < q.n; y++)
        for (int x = 0; x < q.n; x++)
            buf_putc(&b, q.dark[y][x] ? '1' : '0');
    snprintf(shown, sizeof shown,
             HEAD
             "%s'><canvas id=k width=%d height=%d></canvas><script>const g = "
             "k.getContext('2d'), s = '" STR_FMT "'; g.fillStyle = '%s'; for (let i = 0; i < "
             "s.length; i++) if (s[i] == 1) g.fillRect(i %% %d * 5, Math.floor(i / %d) * 5, 5, "
             "5)</script>",
             light, q.n * 5, q.n * 5, STR_ARG(buf_str(&b)), dark, q.n, q.n);
    buf_free(&b);
}

/**
 * Check whether the account of this test has a key now, and which.
 * @param want (const char*)
 * @return (void)
 */
static void kept_key(const char* want) {
    LoginSecret s = {0};
    CHECK(vault_count() == 1 && vault_secret(vault_at(0)->id, &s));
    CHECK_STR(s.code, str_c(want));
    login_secret_free(&s);
}

/**
 * The command takes the key from the page, and the field for the code gets the one of now.
 * @return (void)
 */
static void test_page(void) {
    Win* w = app.wins.p[0];
    char origin[60], is[12];
    snprintf(origin, sizeof origin, "http://localhost:%d", srv_port);
    secret_stand_in.owner = true;
    put_page(LINK, "white", "black");
    visit("localhost", "/setup");
    EVAL("s.length > 400", "true");
    rest(100);
    win_command(w, CMD_CODE_FROM_PAGE);
    CHECK(!dialogs && !vault_count());
    CHECK(vault_put(str_c(origin), S("ann"), S("pw")) && vault_unlock("test"));
    answer = 0;
    win_command(w, CMD_CODE_FROM_PAGE);
    CHECK(dialogs == 1);
    kept_key("");
    answer = 1;
    vault_lock();
    secret_stand_in.owner = false;
    win_command(w, CMD_CODE_FROM_PAGE);
    secret_stand_in.owner = true;
    CHECK(dialogs == 2 && vault_unlock("test"));
    kept_key("");
    win_command(w, CMD_CODE_FROM_PAGE);
    kept_key(LINK);
    put_page("otpauth://totp/Night?secret=" KEY, "#101014", "#eee");
    visit("localhost", "/none");
    win_command(w, CMD_CODE_FROM_PAGE);
    visit("localhost", "/setup");
    EVAL("s.length > 400", "true");
    rest(100);
    win_command(w, CMD_CODE_FROM_PAGE);
    CHECK(dialogs == 4);
    kept_key("otpauth://totp/Night?secret=" KEY);
    put_page("https://shop.test/app", "white", "black");
    visit("localhost", "/none");
    visit("localhost", "/setup");
    rest(100);
    win_command(w, CMD_CODE_FROM_PAGE);
    CHECK(dialogs == 4);

    visit("localhost", "/code");
    vault_lock();
    win_command(w, CMD_FILL_PASSWORD);
    CHECK(login_mode(w) == LOGIN_PICK && w->login->n == 1 && w->login->spot.code);
    Buf name = {0};
    login_name(w, LC_ROW, &name);
    CHECK_STR(buf_str(&name), S("Fill one-time code of ann"));
    buf_free(&name);
    rest(400);
    const int asked       = secret_stand_in.asked;
    secret_stand_in.owner = false;
    login_press(w, LC_ROW);
    EVAL("c.value", "");
    secret_stand_in.owner = true;
    win_command(w, CMD_FILL_PASSWORD);
    rest(400);
    Otp o;
    CHECK(otp_parse(S(KEY), &o));
    if (otp_left(&o, wall_ms()) < 2)
        rest(2100);
    login_press(w, LC_ROW);
    CHECK(secret_stand_in.asked == asked + 2 && otp_code(&o, wall_ms(), is));
    EVAL("c.value", is);
}

/**
 * The examples of RFC 4226, codes of letters, and that a counter goes on after a code was used.
 * @return (void)
 */
static void test_other_kinds(void) {
    static const char* const by_use[] = {"755224", "287082", "359152", "969429", "338314"};
    Buf link = {0}, next = {0};
    buf_puts(&link, S("otpauth://hotp/Shop:ann?secret=" KEY "&counter=0&issuer=Shop"));
    for (size_t i = 0; i < ARRAY_LEN(by_use); i++) {
        buf_putc(&link, 0);
        link.n--;
        code(link.p, 1000000000, by_use[i]);
        next.n = 0;
        CHECK(otp_next(buf_str(&link), &next));
        link.n = 0;
        buf_puts(&link, buf_str(&next));
    }
    CHECK_STR(buf_str(&link), S("otpauth://hotp/Shop:ann?secret=" KEY "&counter=5&issuer=Shop"));
    Otp o;
    CHECK(otp_parse(buf_str(&link), &o) && o.counter == 5 && !otp_left(&o, 0));
    CHECK(!otp_parse(S("otpauth://hotp/x?secret=" KEY), &o));
    CHECK(!otp_parse(S("otpauth://totp/x?counter=1&secret=" KEY), &o));
    next.n = 0;
    CHECK(!otp_next(S(LINK), &next));
    code("steam://" KEY, 59, "PV9M4");
    code("otpauth://totp/x?encoder=steam&digits=8&secret=" KEY, 59, "PV9M4");
    code("steam://" KEY, 1111111109, "PY4YB");
    buf_free(&link);
    buf_free(&next);
}

/**
 * Test one-time codes.
 * @return (int)
 */
int main(void) {
    test_codes();
    test_other_kinds();
    test_pictures();
    test_damaged();
    fx_folder(fx_dir);
    setenv("HOME", fx_dir, 1);
    CHECK(scratch_free(fx_dir));
    fx_start(routes);
    test_page();
    fx_end();
    TEST_DONE();
}
