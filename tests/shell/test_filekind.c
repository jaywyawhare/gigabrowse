#include "../../src/shell/filekind.h"
#include "os.h"
#include "../scratch.h"
#include "../test.h"
#include <time.h>

/* clang-format off */
static const char app_7z[] =
    "\067\172\274\257\047\034\000\003\146\143\176\150\320\000\000\000\000\000\000\000\042\000"
    "\000\000\000\000\000\000\061\351\072\117\000\064\032\075\107\003\320\250\312\141\046\377"
    "\121\246\022\377\377\171\170\000\000\000\000\201\063\007\256\017\317\113\157\214\007\310"
    "\103\200\203\201\133\377\254\166\317\170\077\016\147\244\272\065\256\224\041\154\302\011"
    "\350\276\324\243\011\177\231\263\050\052\062\122\012\355\166\134\101\141\314\047\267\000"
    "\110\152\002\034\205\017\373\176\375\066\045\042\247\041\213\253\367\111\374\241\066\175"
    "\205\275\061\345\364\255\144\163\271\301\016\236\054\350\113\216\323\140\321\321\232\225"
    "\371\312\231\172\114\203\232\321\000\332\035\302\025\350\073\275\006\235\123\007\170\355"
    "\276\156\016\003\023\311\237\067\306\066\354\320\051\040\337\205\146\051\150\015\366\374"
    "\363\075\021\334\376\374\303\065\265\104\223\024\322\360\246\144\057\246\254\232\173\033"
    "\276\342\000\304\354\046\305\101\023\320\346\376\120\345\377\377\154\315\300\000\027\006"
    "\025\001\011\200\273\000\007\013\001\000\001\043\003\001\001\005\135\000\000\200\000\014"
    "\201\210\012\001\350\140\212\167\000\000";
static const char many_7z[] =
    "\067\172\274\257\047\034\000\003\125\054\360\250\056\001\000\000\000\000\000\000\042\000"
    "\000\000\000\000\000\000\310\255\055\270\000\071\031\110\110\152\376\242\223\255\177\057"
    "\331\024\206\366\363\260\273\220\232\304\356\115\222\377\377\164\130\000\000\000\000\201"
    "\063\007\256\017\317\374\360\154\017\353\352\236\001\015\142\003\215\323\114\102\077\016"
    "\270\160\001\030\165\254\026\222\120\225\351\104\173\311\333\372\317\072\251\241\301\034"
    "\201\120\331\352\306\330\135\277\335\141\077\232\327\264\221\115\117\113\214\313\117\222"
    "\216\077\035\272\352\305\006\340\167\113\340\132\031\355\310\264\321\256\243\177\243\226"
    "\375\352\052\167\307\031\153\213\222\162\071\102\057\100\041\027\241\251\262\160\372\334"
    "\071\016\147\254\212\367\211\015\044\120\326\037\104\241\066\007\364\331\245\036\356\032"
    "\336\257\222\141\361\343\303\050\310\013\040\031\347\376\277\203\301\253\105\362\170\024"
    "\223\113\153\215\022\037\305\330\146\104\305\142\032\353\120\000\246\340\275\307\012\013"
    "\005\310\103\242\300\110\254\254\234\006\244\053\221\257\321\061\311\233\110\310\165\317"
    "\031\233\267\154\153\271\212\363\234\047\236\315\052\175\213\114\217\046\130\336\152\155"
    "\373\036\043\153\224\341\121\345\054\236\327\126\373\107\175\145\132\352\047\151\271\027"
    "\354\001\151\117\063\177\154\115\267\217\103\366\254\221\330\161\064\044\146\234\177\377"
    "\315\060\200\000\027\006\037\001\011\201\017\000\007\013\001\000\001\043\003\001\001\005"
    "\135\000\000\200\000\014\204\111\012\001\144\277\324\210\000\000";
/* clang-format on */

static char file[700];
static Buf body;

/**
 * Append a number, the lowest byte first.
 * @param b (Buf*)
 * @param v (u64)
 * @param n (int) bytes
 * @return (void)
 */
static void put_le(Buf* b, u64 v, int n) {
    for (; n > 0; n--, v >>= 8)
        buf_putc(b, (char)(v & 255));
}

/**
 * Make body a ZIP archive of empty files.
 * @param names (const char*) one after the other, with '|' between; '*' before one that runs
 * @return (void)
 */
static void zip(const char* names) {
    Buf dir = {0};
    int n   = 0;
    body.n  = 0;
    for (Str rest = str_c(names); rest.n; n++) {
        ptrdiff_t bar = str_find_ch(rest, '|');
        Str name      = bar < 0 ? rest : str_sub(rest, 0, (size_t)bar);
        rest          = bar < 0 ? S("") : str_sub(rest, (size_t)bar + 1, rest.n);
        bool runs     = str_starts(name, S("*"));
        name          = str_sub(name, runs, name.n);
        size_t at     = body.n;
        buf_puts(&body, S("PK\3\4\24\0\0\0\0\0\0\0\0\0"));
        put_le(&body, 0, 12);
        put_le(&body, name.n, 2);
        put_le(&body, 0, 2);
        buf_puts(&body, name);
        buf_puts(&dir, S("PK\1\2\24\3\24\0\0\0\0\0\0\0\0\0"));
        put_le(&dir, 0, 12);
        put_le(&dir, name.n, 2);
        put_le(&dir, 0, 8);
        put_le(&dir, (u64)(runs ? 0100755 : 0100644) << 16, 4);
        put_le(&dir, at, 4);
        buf_puts(&dir, name);
    }
    size_t at = body.n;
    buf_puts(&body, buf_str(&dir));
    buf_puts(&body, S("PK\5\6\0\0\0\0"));
    put_le(&body, (u64)n, 2);
    put_le(&body, (u64)n, 2);
    put_le(&body, dir.n, 4);
    put_le(&body, at, 4);
    put_le(&body, 0, 2);
    buf_free(&dir);
}

/**
 * Append an empty file to a tar archive.
 * @param name (const char*)
 * @return (void)
 */
static void tar(const char* name) {
    size_t at = body.n;
    for (int i = 0; i < 512; i++)
        buf_putc(&body, 0);
    memcpy(body.p + at, name, strlen(name));
    memcpy(body.p + at + 100, "0000644\0", 8);
    memcpy(body.p + at + 124, "00000000000", 12);
    body.p[at + 156] = '0';
    memcpy(body.p + at + 257, "ustar\0", 6);
}

/**
 * Pack body with gzip, without making it smaller.
 * @return (void)
 */
static void gzip(void) {
    Buf z     = {0};
    u32 crc   = 0xffffffff;
    size_t at = 0;
    buf_puts(&z, S("\x1F\x8B\10\0\0\0\0\0\0\3"));
    for (size_t i = 0; i < body.n; i++) {
        crc ^= (u8)body.p[i];
        for (int k = 0; k < 8; k++)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
    }
    do {
        size_t n = MIN(body.n - at, (size_t)65535);
        buf_putc(&z, at + n == body.n);
        put_le(&z, n, 2);
        put_le(&z, ~n & 0xffff, 2);
        buf_puts(&z, str_n(body.p + at, n));
        at += n;
    } while (at < body.n);
    put_le(&z, ~crc, 4);
    put_le(&z, body.n, 4);
    buf_free(&body);
    body = z;
}

/**
 * Judge body as a file that was sent with a name.
 * @param name (Str)
 * @return (FileVerdict)
 */
static FileVerdict judge(Str name) {
    CHECK(file_write(file, buf_str(&body)));
    return file_judge(file, name, name);
}

/**
 * Judge a file of some bytes and check the words for it.
 * @param line (int)
 * @param name (const char*)
 * @param words (const char*) and a "!" before them when it hides what it is
 * @return (void)
 */
static void is(int line, const char* name, const char* words) {
    Buf b         = {0};
    FileVerdict v = judge(str_c(name));
    if (v.trick)
        buf_putc(&b, '!');
    if (v.kind)
        file_words(v, &b);
    if (!str_eq(buf_str(&b), str_c(words)))
        printf("line %d: %s\n", line, name);
    CHECK_STR(buf_str(&b), str_c(words));
    buf_free(&b);
}

#define IS(name, words) is(__LINE__, name, words)

/**
 * Make body these bytes.
 * @param s (Str)
 * @return (void)
 */
static void bytes(Str s) {
    body.n = 0;
    buf_puts(&body, s);
}

/**
 * Put a mark at a place of a body of zeros.
 * @param size (size_t)
 * @param at (size_t)
 * @param mark (Str)
 * @return (void)
 */
static void mark(size_t size, size_t at, Str mark) {
    body.n = 0;
    buf_reserve(&body, size);
    memset(body.p, 0, size);
    memcpy(body.p + at, mark.p, mark.n);
    body.n = size;
}

/**
 * Check files that can do nothing by themselves.
 * @return (void)
 */
static void calm_files(void) {
    bytes(S("%PDF-1.7\n"));
    IS("paper.pdf", "");
    IS("Mr. Smith v1.2 (final).pdf", "");
    bytes(S("\x89PNG\r\n\x1a\n"));
    IS("photo.jpg", "");
    bytes(S("<!doctype html><script>1</script>"));
    IS("page.html", "");
    bytes(S("function a() {}"));
    IS("lib.min.js", "");
    bytes(S("MZ is how this text starts, and it goes on for more than sixty-four characters."));
    IS("notes.txt", "");
    bytes(S(""));
    IS("", "");
    IS("empty", "");
    zip("a.txt|b/c.jpg|__MACOSX/evil.app/x|.DS_Store");
    IS("photos.zip", "");
    zip("[Content_Types].xml|word/document.xml");
    IS("letter.docx", "");
    zip("mimetype|META-INF/container.xml|OEBPS/a.xhtml");
    IS("book.epub", "");
    zip("extension/a.js|META-INF/MANIFEST.MF|manifest.json");
    IS("addon.xpi", "");
    zip("src/a.c|src/b.c|src/c.c|src/d.c|src/e.c|src/f.c|src/g.c|src/h.c|src/i.c|src/j.c|"
        "configure|*install|build.bat|tools/run.command");
    IS("sources.zip", "");
    body.n = 0;
    for (int i = 0; i < 20; i++)
        tar(i == 7 ? "x-1.0/autogen.command" : "x-1.0/main.c");
    IS("x-1.0.tar", "");
    gzip();
    IS("x-1.0.tar.gz", "");
}

/**
 * Check files that are what their name says.
 * @return (void)
 */
static void plain_dealing(void) {
    bytes(S("\xCF\xFA\xED\xFE\7\0\0\1"));
    IS("tool", "Program");
    bytes(S("\xCA\xFE\xBA\xBE\0\0\0\2"));
    IS("tool", "Program");
    bytes(S("\xCA\xFE\xBA\xBE\0\0\0\x41"));
    IS("Main.class", "Java program");
    bytes(S("#!/bin/sh\necho"));
    IS("install.sh", "Script");
    IS("install", "Script");
    bytes(S("echo"));
    IS("start.command", "Script");
    bytes(S("xar!"));
    IS("Setup.pkg", "Installer");
    mark(4096, 4096 - 512, S("koly"));
    IS("Tool.dmg", "Disk image");
    mark(40000, 32769, S("CD001"));
    IS("system.iso", "Disk image");
    zip("Tool.app/Contents/Info.plist|*Tool.app/Contents/MacOS/Tool|Tool.app/a.txt");
    IS("Tool.zip", "Archive with an app");
    zip("setup.exe|readme.txt");
    IS("setup.zip", "Archive with a Windows program");
    zip("Tool.dmg");
    IS("Tool.zip", "Archive with a disk image");
    zip("*run");
    IS("run.zip", "Archive with a program");
    body.n = 0;
    tar("Tool.app/Contents/MacOS/Tool");
    IS("Tool.tar", "Archive with an app");
    gzip();
    IS("Tool.tgz", "Archive with an app");
    mark(4096, 0, S("MZ"));
    body.p[60] = 0x7f;
    memcpy(body.p + 0x7f, "PE\0\0", 4);
    IS("setup.exe", "Windows program");
    zip("[Content_Types].xml|word/vbaProject.bin");
    IS("bill.docm", "Document with macros");
    zip("META-INF/MANIFEST.MF|a/B.class");
    IS("game.jar", "Java program");
    zip("AndroidManifest.xml|classes.dex|META-INF/MANIFEST.MF");
    IS("game.apk", "Android app");
    bytes(S("<plist><key>PayloadContent</key><key>PayloadType</key></plist>"));
    IS("wifi.mobileconfig", "Settings profile");
    bytes(S("[InternetShortcut]\nURL=file://x"));
    IS("site.url", "Shortcut");
    static const char* const places[] = {"fileloc", "inetloc", "webloc", "ftploc", "afploc",
                                         "vncloc",  "mailloc", "lnk",    "desktop"};
    for (size_t i = 0; i < ARRAY_LEN(places); i++) {
        char name[32];
        snprintf(name, sizeof name, "site.%s", places[i]);
        bytes(S("words"));
        IS(name, "Shortcut");
    }
}

/**
 * Check names in tar archives that are too long for their place and stand in two others.
 * @return (void)
 */
static void long_names(void) {
    body.n = 0;
    tar("Contents/MacOS/Tool");
    memcpy(body.p + 345, "Tool.app", 8);
    IS("a.tar", "Archive with an app");
    body.n = 0;
    tar("PaxHeader");
    body.p[156] = 'x';
    memcpy(body.p + 124, "00000000060", 11);
    size_t at = body.n;
    for (int i = 0; i < 512; i++)
        buf_putc(&body, 0);
    memcpy(body.p + at, "14 mtime=1234\n34 path=Tool.app/Contents/MacOS/T\n", 48);
    tar("T");
    IS("a.tar", "Archive with an app");
    memcpy(body.p + at, "99999999999999999999999999 path=", 32);
    IS("a.tar", "");
}

/**
 * Check files that hide what they are.
 * @return (void)
 */
static void tricks(void) {
    bytes(S("\xCF\xFA\xED\xFE\7\0\0\1"));
    IS("invoice.pdf", "!Program");
    bytes(S("#!/bin/sh\n"));
    IS("photo.jpg", "!Script");
    bytes(S("x"));
    IS("invoice.pdf.exe", "!Windows program");
    IS("invoice.pdf            .command", "!Script");
    IS("invoice                        .command", "!Script");
    IS("photo_\xE2\x80\xAEgpj.command", "!Script");
    IS("invoice.pdf\xE1\x85\xA0\xE1\x85\xA0\xE1\x85\xA0\xE1\x85\xA0\xE1\x85\xA0.command",
       "!Script");
    IS("photo_\xE2\x80\xAEgpj.scr", "!Windows program");
    IS("tool-1.2.exe", "Windows program");
    zip("invoice.pdf.app/Contents/MacOS/x|a.txt");
    IS("invoice.zip", "Archive with an app");
    zip("scan.pdf.command|1.txt|2.txt|3.txt|4.txt|5.txt|6.txt|7.txt|8.txt|9.txt|10.txt");
    IS("scan.zip", "!Archive with a script");
    zip("[Content_Types].xml|xl/vbaProject.bin");
    IS("bill.xlsx", "!Document with macros");
    zip("Tool.app/Contents/MacOS/Tool");
    IS("invoice.pdf", "!Archive with an app");
    mark(8192, 1024 + 128 * 3, S("_\0V\0B\0A\0_\0P\0R\0O\0J\0E\0C\0T\0"));
    memcpy(body.p, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8);
    IS("old.doc", "Document with macros");
}

/**
 * Append a header of the new RAR format.
 * @param h (Str) from its kind on
 * @param data (Str) what follows it
 * @return (void)
 */
static void rar5(Str h, Str data) {
    put_le(&body, 0, 4);
    buf_putc(&body, (char)h.n);
    buf_puts(&body, h);
    buf_puts(&body, data);
}

/**
 * Make body a RAR archive of the new format.
 * @param names (const char*) one after the other, with '|' between; '*' before one that runs
 * @return (void)
 */
static void rar5_of(const char* names) {
    bytes(S("Rar!\x1A\7\1\0"));
    rar5(S("\1\0\0"), S(""));
    for (Str rest = str_c(names); rest.n;) {
        ptrdiff_t bar = str_find_ch(rest, '|');
        Str name      = bar < 0 ? rest : str_sub(rest, 0, (size_t)bar);
        rest          = bar < 0 ? S("") : str_sub(rest, (size_t)bar + 1, rest.n);
        bool runs     = str_starts(name, S("*"));
        name          = str_sub(name, runs, name.n);
        Buf h         = {0};
        buf_puts(&h, S("\2\2\4\4\4"));
        buf_puts(&h, runs ? S("\xED\x83\2") : S("\xA4\x83\2"));
        buf_puts(&h, S("SUM4\0\1"));
        buf_putc(&h, (char)name.n);
        buf_puts(&h, name);
        rar5(buf_str(&h), S("data"));
        buf_free(&h);
    }
    rar5(S("\5\0\0"), S(""));
}

/**
 * Append a file to a RAR archive of the old format.
 * @param name (Str)
 * @param bits (u32) of its header
 * @return (void)
 */
static void rar4(Str name, u32 bits) {
    buf_puts(&body, S("xx\x74"));
    put_le(&body, bits | 0x8000, 2);
    put_le(&body, 32 + name.n, 2);
    put_le(&body, 4, 4);
    put_le(&body, 4, 4);
    put_le(&body, 2, 1);
    put_le(&body, 0, 8);
    buf_puts(&body, S("\x1D\x33"));
    put_le(&body, name.n, 2);
    put_le(&body, 0x20, 4);
    buf_puts(&body, name);
    buf_puts(&body, S("data"));
}

#define RAR4 "Rar!\x1A\7\0xx\x73"

/**
 * Check archives made with RAR and 7-Zip.
 * @return (void)
 */
static void other_archives(void) {
    rar5_of("notes.txt|b/c.jpg");
    IS("notes.rar", "");
    rar5_of("notes.txt|Tool.app/Contents/MacOS/Tool");
    IS("Tool.rar", "Archive with an app");
    rar5_of("notes.txt|setup.exe");
    IS("setup.rar", "Archive with a Windows program");
    rar5_of("*run");
    IS("run.rar", "Archive with a program");
    rar5_of("scan.pdf.command");
    IS("scan.rar", "!Archive with a script");
    IS("scan.pdf", "!Archive with a script");
    rar5_of("inner.zip");
    IS("two.rar", "Archive with a sealed archive");
    bytes(S("Rar!\x1A\7\1\0"));
    rar5(S("\4\0\0\0\17"), S("salt"));
    IS("names.rar", "Sealed archive");
    IS("names.pdf", "!Sealed archive");

    bytes(S(RAR4 "\0\0\15\0\0\0\0\0\0\0"));
    rar4(S("a\\notes.txt"), 0);
    rar4(S("b\\"), 0xe0);
    size_t before = body.n;
    IS("old.rar", "");
    rar4(S("a\\setup.exe"), 0);
    IS("old.rar", "Archive with a Windows program");
    body.n = before;
    rar4(S("run.txt\0\0\xC0\2exe"), 0x200);
    IS("old.rar", "Archive with a Windows program");
    bytes(S(RAR4 "\x80\0\15\0\0\0\0\0\0\0"));
    IS("old.rar", "Sealed archive");

    bytes(str_n(app_7z, sizeof app_7z - 1));
    IS("Tool.7z", "Archive with an app");
    bytes(str_n(many_7z, sizeof many_7z - 1));
    IS("many.7z", "Archive with a program");
    body.p[70] ^= 1;
    CHECK(judge(S("many.7z")).kind != FK_LOCKED);
}

/**
 * Append a file to body, as the only one of a ZIP archive that is there before.
 * @param name (Str)
 * @param inner (Str) what is in it
 * @param bits (u32) 1 for one with a password
 * @return (void)
 */
static void zip_with(Str name, Str inner, u32 bits) {
    Buf dir = {0};
    bytes(S("PK\3\4\24\0"));
    put_le(&body, bits, 2);
    put_le(&body, 0, 10);
    put_le(&body, inner.n, 4);
    put_le(&body, inner.n, 4);
    put_le(&body, name.n, 4);
    buf_puts(&body, name);
    buf_puts(&body, inner);
    buf_puts(&dir, S("PK\1\2\24\3\24\0"));
    put_le(&dir, bits, 2);
    put_le(&dir, 0, 10);
    put_le(&dir, inner.n, 4);
    put_le(&dir, inner.n, 4);
    put_le(&dir, name.n, 2);
    put_le(&dir, 0, 16);
    buf_puts(&dir, name);
    size_t at = body.n;
    buf_puts(&body, buf_str(&dir));
    buf_puts(&body, S("PK\5\6\0\0\0\0\1\0\1\0"));
    put_le(&body, dir.n, 4);
    put_le(&body, at, 4);
    put_le(&body, 0, 2);
    buf_free(&dir);
}

/**
 * Check archives in archives.
 * @return (void)
 */
static void nested(void) {
    zip("Tool.app/Contents/MacOS/Tool");
    Buf in = body;
    body   = (Buf){0};
    zip_with(S("inner.zip"), buf_str(&in), 0);
    IS("outer.zip", "Archive with an app");
    Buf two = body;
    body    = (Buf){0};
    zip_with(S("middle.zip"), buf_str(&two), 0);
    IS("outer.zip", "Archive with an app");
    Buf three = body;
    body      = (Buf){0};
    zip_with(S("outside.zip"), buf_str(&three), 0);
    IS("outer.zip", "Archive with a sealed archive");
    zip_with(S("inner.zip"), buf_str(&in), 1);
    IS("outer.zip", "Archive with a sealed archive");
    zip_with(S("inner.7z"), str_n(app_7z, sizeof app_7z - 1), 0);
    IS("outer.zip", "Archive with an app");
    zip_with(S("inner.zip"), S("not one"), 0);
    IS("outer.zip", "Archive with a sealed archive");
    body.n = 0;
    tar("inner.zip");
    size_t n = in.n;
    snprintf(body.p + 124, 12, "%011zo", n);
    buf_puts(&body, buf_str(&in));
    while (body.n % 512)
        buf_putc(&body, 0);
    IS("outer.tar", "Archive with an app");
    gzip();
    IS("outer.tar.gz", "Archive with an app");
    buf_free(&in);
    buf_free(&two);
    buf_free(&three);
    zip("notes.txt");
    in   = body;
    body = (Buf){0};
    zip_with(S("inner.zip"), buf_str(&in), 0);
    IS("outer.zip", "");
    buf_free(&in);
}

/**
 * Check that a ZIP archive whose list names one packed archive 100,000 times is not unpacked as
 * often.
 * @return (void)
 */
static void bomb(void) {
    Buf in = {0}, entry = {0}, end = {0};
    body.n = 0;
    while (body.n < 60 << 10)
        tar("a/b/c/d.txt");
    gzip();
    in   = body;
    body = (Buf){0};
    zip_with(S("a.tgz"), buf_str(&in), 0);
    size_t dir = body.n - 22 - 46 - 5;
    buf_puts(&entry, str_sub(buf_str(&body), dir, body.n - 22));
    buf_puts(&end, str_sub(buf_str(&body), body.n - 22, body.n));
    body.n = dir;
    for (int i = 0; i < 100000; i++)
        buf_puts(&body, buf_str(&entry));
    size_t at = body.n;
    buf_puts(&body, str_sub(buf_str(&end), 0, 12));
    put_le(&body, at - dir, 4);
    put_le(&body, dir, 4);
    put_le(&body, 0, 2);
    clock_t t = clock();
    CHECK(judge(S("x.zip")).kind == FK_PLAIN);
    CHECK(clock() - t < 2 * CLOCKS_PER_SEC);
    buf_free(&in);
    buf_free(&entry);
    buf_free(&end);
}

/**
 * Judge broken files: every one cut short, and with bytes changed at random.
 * @return (void)
 */
static void broken(void) {
    u32 r = 7;
    for (int kind = 0; kind < 8; kind++) {
        if (kind == 0)
            zip("a/b.app/c|d.txt|*e");
        else {
            body.n = 0;
            tar("a/b.app/c");
            tar("d");
        }
        if (kind == 2)
            gzip();
        if (kind == 3)
            mark(5000, 4000, S("PK\6\7xxxxxxxxxxxxxxxxPK\5\6"));
        if (kind == 4)
            bytes(str_n(app_7z, sizeof app_7z - 1));
        if (kind == 5)
            rar5_of("a/b.app/c|d.txt|*e");
        if (kind == 6) {
            bytes(S(RAR4 "\0\0\15\0\0\0\0\0\0\0"));
            rar4(S("run.txt\0\0\xC0\2exe"), 0x200);
            rar4(S("a"), 0);
        }
        if (kind == 7)
            zip_with(S("inner.7z"), str_n(many_7z, sizeof many_7z - 1), 0);
        Buf whole = body;
        body      = (Buf){0};
        for (int i = 0; i < 400; i++) {
            body.n = 0;
            buf_puts(&body, str_n(whole.p, i % 2 ? whole.n : whole.n * (size_t)i / 400));
            for (int k = 0; k < i % 9 && body.n; k++) {
                r                         = r * 1103515245 + 12345;
                body.p[(r >> 8) % body.n] = (char)(k % 3 ? r >> 24 : 0xff);
            }
            CHECK(judge(S("x.zip")).kind < FK__N);
        }
        buf_free(&whole);
    }
    zip("Tool.app/Contents/MacOS/Tool|b");
    body.n = 60;
    IS("cut.zip", "Archive with an app");
    os_remove(file);
    CHECK(file_judge(file, S("gone.dmg"), S("gone.dmg")).kind == FK_DISK);
    CHECK(file_judge("/dev/zero", S("x"), S("x")).kind == FK_PLAIN);
}

/**
 * Check that large files take little time.
 * @return (void)
 */
static void speed(void) {
    body.n = 0;
    while (body.n < 40 << 20)
        tar("x-1.0/a/long/way/down/main.c");
    gzip();
    file_write(file, buf_str(&body));
    clock_t t = clock();
    CHECK(file_judge(file, S("x.tar.gz"), S("x.tar.gz")).kind == FK_PLAIN);
    printf("a tar.gz of 40 MB: %.1f ms\n", (f64)(clock() - t) * 1000 / CLOCKS_PER_SEC);
    memcpy(body.p, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8);
    file_write(file, buf_str(&body));
    t = clock();
    CHECK(file_judge(file, S("x.doc"), S("x.doc")).kind == FK_PLAIN);
    printf("an old document of 40 MB: %.1f ms\n", (f64)(clock() - t) * 1000 / CLOCKS_PER_SEC);
    Buf names = {0};
    while (names.n < 5 << 20)
        buf_puts(&names, S("a/b/c.d/e.f|"));
    buf_putc(&names, 0);
    zip(names.p);
    buf_free(&names);
    file_write(file, buf_str(&body));
    t = clock();
    CHECK(file_judge(file, S("x.zip"), S("x.zip")).kind == FK_PLAIN);
    printf("a ZIP of 400,000 files: %.1f ms\n", (f64)(clock() - t) * 1000 / CLOCKS_PER_SEC);
}

/**
 * Check an archive with a harmless one behind it, whose list of files is the one at the end.
 * @return (void)
 */
static void decoy(void) {
    Buf front = {0};
    zip("Tool.app/Contents/MacOS/Tool");
    buf_puts(&front, buf_str(&body));
    zip("notes.txt");
    buf_puts(&front, buf_str(&body));
    bytes(buf_str(&front));
    IS("notes.zip", "Archive with an app");
    front.n = 0;
    zip("run.command");
    buf_puts(&front, buf_str(&body));
    zip("notes.txt");
    buf_puts(&front, buf_str(&body));
    bytes(buf_str(&front));
    IS("notes.zip", "Archive with a script");
    buf_free(&front);
}

/**
 * Check endings that run on a double click and are told by their name alone.
 * @return (void)
 */
static void rare_names(void) {
    bytes(S("words"));
    IS("Backup.shortcut", "Script");
    IS("Resize.action", "App");
    IS("Game.ipa", "App");
    IS("help.chm", "Windows program");
    static const char* const more[] = {"a.flatpak", "a.flatpakref", "a.flatpakrepo", "a.snap"};
    for (size_t i = 0; i < ARRAY_LEN(more); i++)
        IS(more[i], "Linux program");
    static const char* const win[] = {
        "a.msp", "a.msu", "a.scf", "a.gadget", "a.diagcab", "a.appref-ms", "a.settingcontent-ms"};
    for (size_t i = 0; i < ARRAY_LEN(win); i++)
        IS(win[i], "Windows program");
    IS("a.apkm", "Android app");
    zip("Backup.shortcut");
    IS("a.zip", "Archive with a script");
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    if (!scratch_new(dir, "cbkind"))
        return 1;
    snprintf(file, sizeof file, "%s/f", dir);
    calm_files();
    plain_dealing();
    long_names();
    decoy();
    rare_names();
    tricks();
    other_archives();
    nested();
    bomb();
    broken();
    speed();
    CHECK(!strcmp(file_hint((FileVerdict){.kind = FK_WINDOWS}),
                  file_hint((FileVerdict){.kind = FK_PROGRAM})) ==
          !strcmp(os_brand.hint, "Windows"));
    CHECK(name_hides(S("a.pdf.exe")) && !name_hides(S("a.tar.gz")) && !name_hides(S("a b.pdf")));
    os_remove(file);
    os_remove_dir(dir);
    buf_free(&body);
    TEST_DONE();
}
