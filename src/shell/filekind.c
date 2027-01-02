#include "filekind.h"
#include "archive.h"
#include "image.h"
#include "os.h"
#include "words.h"

enum {
    HEAD     = 64 << 10,
    LIST_MAX = 16 << 20,
    PACK_MAX = 4 << 20,
    OLE_MAX  = 64 << 20,
    FEW      = 10,
    NEAR     = 2,
    DEPTH    = 3,
    LOOK     = 4 << 10
};

typedef struct Ending {
    const char* ext;
    u8 kind;
    bool runs;
} Ending;

/* clang-format off */
static const Ending endings[] = {
    {"app", FK_APP, true}, {"prefpane", FK_APP, true}, {"saver", FK_APP, true}, {"plugin", FK_APP, false},
    {"kext", FK_APP, false}, {"qlgenerator", FK_APP, false}, {"workflow", FK_APP, true},
    {"action", FK_APP, true}, {"ipa", FK_APP, true},
    {"pkg", FK_INSTALLER, true}, {"mpkg", FK_INSTALLER, true},
    {"dmg", FK_DISK, true}, {"iso", FK_DISK, true}, {"img", FK_DISK, true}, {"cdr", FK_DISK, true},
    {"toast", FK_DISK, true}, {"smi", FK_DISK, true}, {"udif", FK_DISK, true}, {"sparseimage", FK_DISK, true},
    {"sparsebundle", FK_DISK, true}, {"vhd", FK_DISK, true}, {"vhdx", FK_DISK, true},
    {"command", FK_SCRIPT, true}, {"tool", FK_SCRIPT, true}, {"terminal", FK_SCRIPT, true},
    {"scpt", FK_SCRIPT, true}, {"scptd", FK_SCRIPT, true}, {"applescript", FK_SCRIPT, true},
    {"shortcut", FK_SCRIPT, true},
    {"sh", FK_SCRIPT, false}, {"bash", FK_SCRIPT, false}, {"zsh", FK_SCRIPT, false}, {"csh", FK_SCRIPT, false},
    {"tcsh", FK_SCRIPT, false}, {"ksh", FK_SCRIPT, false}, {"fish", FK_SCRIPT, false}, {"py", FK_SCRIPT, false}, {"pyw", FK_SCRIPT, false},
    {"pyc", FK_SCRIPT, false}, {"rb", FK_SCRIPT, false}, {"pl", FK_SCRIPT, false}, {"tcl", FK_SCRIPT, false},
    {"exe", FK_WINDOWS, true}, {"scr", FK_WINDOWS, true}, {"pif", FK_WINDOWS, true},
    {"cpl", FK_WINDOWS, true}, {"msi", FK_WINDOWS, true}, {"msix", FK_WINDOWS, true}, {"msixbundle", FK_WINDOWS, true},
    {"appx", FK_WINDOWS, true}, {"appinstaller", FK_WINDOWS, true}, {"bat", FK_WINDOWS, true}, {"cmd", FK_WINDOWS, true},
    {"vbs", FK_WINDOWS, true}, {"vbe", FK_WINDOWS, true}, {"jse", FK_WINDOWS, true},
    {"wsf", FK_WINDOWS, true}, {"wsh", FK_WINDOWS, true}, {"hta", FK_WINDOWS, true}, {"ps1", FK_WINDOWS, true},
    {"chm", FK_WINDOWS, true}, {"msc", FK_WINDOWS, true}, {"application", FK_WINDOWS, true},
    {"psm1", FK_WINDOWS, false}, {"reg", FK_WINDOWS, true}, {"dll", FK_WINDOWS, false},
    {"msp", FK_WINDOWS, true}, {"msu", FK_WINDOWS, true}, {"scf", FK_WINDOWS, true}, {"gadget", FK_WINDOWS, true},
    {"diagcab", FK_WINDOWS, true}, {"appref-ms", FK_WINDOWS, true}, {"settingcontent-ms", FK_WINDOWS, true},
    {"deb", FK_LINUX, true}, {"rpm", FK_LINUX, true}, {"appimage", FK_LINUX, true}, {"run", FK_LINUX, true},
    {"flatpak", FK_LINUX, true}, {"flatpakref", FK_LINUX, true}, {"flatpakrepo", FK_LINUX, true}, {"snap", FK_LINUX, true},
    {"jar", FK_JAVA, true}, {"jnlp", FK_JAVA, true}, {"class", FK_JAVA, false},
    {"apk", FK_ANDROID, true}, {"xapk", FK_ANDROID, true}, {"apks", FK_ANDROID, true}, {"apkm", FK_ANDROID, true},
    {"docm", FK_MACRO, true}, {"dotm", FK_MACRO, true}, {"xlsm", FK_MACRO, true}, {"xltm", FK_MACRO, true},
    {"xlam", FK_MACRO, true}, {"pptm", FK_MACRO, true}, {"potm", FK_MACRO, true},
    {"ppsm", FK_MACRO, true}, {"ppam", FK_MACRO, true}, {"xll", FK_WINDOWS, true},
    {"fileloc", FK_SHORTCUT, true}, {"inetloc", FK_SHORTCUT, true}, {"webloc", FK_SHORTCUT, true},
    {"ftploc", FK_SHORTCUT, true}, {"afploc", FK_SHORTCUT, true}, {"vncloc", FK_SHORTCUT, true}, {"mailloc", FK_SHORTCUT, true},
    {"url", FK_SHORTCUT, true}, {"lnk", FK_SHORTCUT, true}, {"desktop", FK_SHORTCUT, true},
    {"mobileconfig", FK_PROFILE, true}, {"configprofile", FK_PROFILE, true},
};

static const char* const calm[] = {
    "pdf", "doc", "docx", "xls", "xlsx", "ppt", "pptx", "odt", "ods", "odp", "rtf", "txt", "csv", "md", "pages",
    "numbers", "key", "epub", "jpg", "jpeg", "png", "gif", "webp", "heic", "tif", "tiff", "bmp", "svg", "mp3",
    "m4a", "wav", "flac", "aac", "ogg", "mp4", "m4v", "mov", "avi", "mkv", "webm", "eml", "htm", "html",
};

static const char* const packs[] = {"zip", "rar", "7z", "tar", "tgz", "cab", "ace", "arj", "lzh", "zipx"};

static const struct { u16 at; u8 n; const char* bytes; u8 kind; } magic[] = {
    {0, 4, "\xCF\xFA\xED\xFE", FK_PROGRAM}, {0, 4, "\xCE\xFA\xED\xFE", FK_PROGRAM},
    {0, 4, "\xFE\xED\xFA\xCF", FK_PROGRAM}, {0, 4, "\xFE\xED\xFA\xCE", FK_PROGRAM},
    {0, 4, "\xCA\xFE\xBA\xBF", FK_PROGRAM}, {0, 4, "\x7F" "ELF", FK_LINUX},
    {0, 4, "xar!", FK_INSTALLER}, {0, 8, "FasdUAS ", FK_SCRIPT}, {0, 3, "#!/", FK_SCRIPT}, {0, 4, "#! /", FK_SCRIPT},
    {0, 7, "\xEF\xBB\xBF#!/", FK_SCRIPT}, {0, 8, "encrcdsa", FK_DISK}, {0, 4, "sprs", FK_DISK},
    {32, 4, "NXSB", FK_DISK}, {1024, 4, "H+\0\4", FK_DISK}, {1024, 4, "HX\0\5", FK_DISK},
    {32769, 5, "CD001", FK_DISK}, {0, 8, "L\0\0\0\1\x14\2\0", FK_SHORTCUT},
    {0, 8, "!<arch>\n", FK_PLAIN}, {0, 4, "\xED\xAB\xEE\xDB", FK_LINUX}, {0, 4, "dex\n", FK_ANDROID},
};

static const struct { const char *some, *hint; } texts[FK__N] = {
    [FK_PLAIN]     = {"a file", ""},
    [FK_APP]       = {"an app", "It can do whatever you can on this computer."},
    [FK_INSTALLER] = {"an installer", "It can change what is on this computer."},
    [FK_DISK]      = {"a disk image", "What is in it can be an app or an installer."},
    [FK_PROGRAM]   = {"a program", "It can do whatever you can on this computer."},
    [FK_SCRIPT]    = {"a script", "It can do whatever you can on this computer."},
    [FK_WINDOWS]   = {"a Windows program", "It is not made for this computer."},
    [FK_LINUX]     = {"a Linux program", "It is not made for this computer."},
    [FK_JAVA]      = {"a Java program", "It can do whatever you can on this computer."},
    [FK_ANDROID]   = {"an Android app", "It is not made for this computer."},
    [FK_MACRO]     = {"a document with macros", "Macros can run when it is opened."},
    [FK_SHORTCUT]  = {"a shortcut", "It can open something other than it says."},
    [FK_PROFILE]   = {"a settings profile", "It changes the settings of this computer."},
    [FK_LOCKED]    = {"a sealed archive", "What is in it cannot be seen. It can be a program."},
};

/* clang-format on */

typedef struct Contents {
    size_t files;
    bool more;
    u8 sure, few;
    bool trick;
    bool macros, java, android, office;
    bool locked;
    bool masked;
    int depth;
    size_t* spare;
} Contents;

/**
 * Return the ending of a name without its dot, empty when it has none.
 * @param name (Str)
 * @return (Str)
 */
static Str ending_of(Str name) {
    size_t dot = name.n;
    while (dot && name.p[dot - 1] != '.' && name.p[dot - 1] != '/')
        dot--;
    return dot > 1 && name.p[dot - 1] == '.' ? str_sub(name, dot, name.n) : S("");
}

/**
 * Find what is known about an ending.
 * @param ext (Str)
 * @return (const Ending*) or NULL
 */
static const Ending* ending_find(Str ext) {
    for (size_t i = 0; i < ARRAY_LEN(endings); i++)
        if (str_ieq(ext, str_c(endings[i].ext)))
            return &endings[i];
    return NULL;
}

/**
 * Tell whether an ending is one of a document, a picture, a sound or a film.
 * @param ext (Str)
 * @return (bool)
 */
static bool is_calm(Str ext) {
    for (size_t i = 0; i < ARRAY_LEN(calm); i++)
        if (str_ieq(ext, str_c(calm[i])))
            return true;
    return false;
}

/**
 * Tell whether a character shows as a gap, or as nothing.
 * @param cp (u32)
 * @return (bool)
 */
bool cp_is_gap(u32 cp) {
    static const u32 all[][2] = {
        {'\t', '\r'},     {' ', ' '},       {0xa0, 0xa0},     {0xad, 0xad},      {0x34f, 0x34f},
        {0x115f, 0x1160}, {0x1680, 0x1680}, {0x17b4, 0x17b5}, {0x180b, 0x180f},  {0x2000, 0x200f},
        {0x202f, 0x202f}, {0x205f, 0x206f}, {0x2800, 0x2800}, {0x3000, 0x3000},  {0x3164, 0x3164},
        {0xfeff, 0xfeff}, {0xffa0, 0xffa0}, {0xfff0, 0xfffb}, {0xe0000, 0xe0fff}};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (cp >= all[i][0] && cp <= all[i][1])
            return true;
    return false;
}

/**
 * Tell whether a name was made to look like another: characters that turn or hide the end of it,
 * a long gap before the end, or the end of a document before the real one.
 * @param name (Str)
 * @return (bool)
 */
bool name_hides(Str name) {
    int gap = 0;
    for (const char *p = name.p, *end = name.p + name.n; p < end;) {
        u32 cp = utf8_next(&p, end);
        gap    = cp_is_gap(cp) ? gap + 1 : 0;
        if (gap >= 5 || ((cp == 0x202e || cp == 0x202d || cp == 0x2066 || cp == 0x2067) && p < end))
            return true;
    }
    Str ext = ending_of(name);
    if (!ext.n || is_calm(ext))
        return false;
    Str stem = str_sub(name, 0, name.n - ext.n - 1);
    while (stem.n && (stem.p[stem.n - 1] == ' ' || stem.p[stem.n - 1] == '_'))
        stem.n--;
    return is_calm(ending_of(stem));
}

/**
 * Take the folders off a name.
 * @param name (Str*)
 * @param app (bool*) set when one of them is an app
 * @return (int) how many there were
 */
static int take_folders(Str* name, bool* app) {
    int depth = 0;
    for (size_t i = 0; i < name->n;) {
        if (name->p[i] != '/' && name->p[i] != '\\') {
            i++;
            continue;
        }
        Str ext = ending_of(str_sub(*name, 0, i));
        *app |= str_ieq(ext, S("app")) || str_ieq(ext, S("workflow"));
        depth++;
        *name = str_sub(*name, i + 1, name->n);
        i     = 0;
    }
    return depth;
}

/**
 * Take in the name of something in an archive.
 * @param c (Contents*)
 * @param name (Str) with its folders
 * @param runs (bool) it has the mark of a program
 * @return (void)
 */
static void content_add(Contents* c, Str name, bool runs) {
    if (str_starts(name, S("__MACOSX/")) || str_ends(name, S(".DS_Store")))
        return;
    bool app  = false;
    Str last  = name;
    int depth = take_folders(&last, &app);
    if (app)
        c->sure = FK_APP;
    if (!last.n)
        return;
    c->files++;
    c->macros |= str_ends(name, S("vbaProject.bin")) || str_find(name, S("xl/macrosheets/")) >= 0 ||
                 str_starts(name, S("Basic/")) || str_starts(name, S("Scripts/"));
    c->office |= str_eq(name, S("[Content_Types].xml")) || str_eq(name, S("content.xml"));
    c->java |= str_eq(name, S("META-INF/MANIFEST.MF"));
    c->android |= str_eq(name, S("AndroidManifest.xml"));
    Str ext         = ending_of(last);
    const Ending* e = ending_find(ext);
    u8 kind         = e && e->runs ? e->kind : !ext.n && runs ? FK_PROGRAM : FK_PLAIN;
    if (kind == FK_PLAIN || depth > NEAR)
        return;
    c->trick |= name_hides(last);
    bool whole = kind == FK_INSTALLER || kind == FK_DISK || kind == FK_APP;
    if (whole && !c->sure)
        c->sure = kind;
    else if (!whole && !c->few)
        c->few = kind;
}

/**
 * Tell whether a name is one of an archive.
 * @param name (Str)
 * @return (bool)
 */
static bool is_pack(Str name) {
    Str ext = ending_of(name);
    if (str_ieq(ext, S("gz")))
        return str_ieq(ending_of(str_sub(name, 0, name.n - 3)), S("tar"));
    for (size_t i = 0; i < ARRAY_LEN(packs); i++)
        if (str_ieq(ext, str_c(packs[i])))
            return true;
    return false;
}

static void list_archive(const Source* s, Str head, Contents* c);

/**
 * Take what a look into one more archive costs from what may still be unpacked.
 * @param c (Contents*)
 * @return (bool) false when that is used up: what is in the archive stays unknown
 */
static bool may_look(Contents* c) {
    if (*c->spare < LOOK)
        return false;
    *c->spare -= LOOK;
    return true;
}

/**
 * Look into an archive in an archive.
 * @param c (Contents*)
 * @param mem (Str) as much of it as can be had; empty for nothing, as when it has a password
 * @param whole (bool) that is all of it
 * @return (void)
 */
static void look_inside(Contents* c, Str mem, bool whole) {
    Contents in = {.depth = c->depth + 1, .spare = c->spare, .more = !whole};
    if (mem.n && in.depth < DEPTH)
        list_archive(&(Source){.fd = -1, .mem = mem, .size = mem.n, .spare = c->spare},
                     str_sub(mem, 0, HEAD), &in);
    c->trick |= in.trick;
    c->sure  = c->sure ? c->sure : in.sure;
    bool all = in.files && !in.more && in.files <= FEW;
    u8 kind  = in.locked || !in.files ? FK_LOCKED : all || in.trick ? in.few : FK_PLAIN;
    c->few   = c->few ? c->few : kind;
}

/**
 * Take in the name of something in an archive that cannot be unpacked here (ArchiveName).
 * @param ud (void*) Contents
 * @param name (Str)
 * @param runs (bool)
 * @return (void)
 */
static void add_sealed(void* ud, Str name, bool runs) {
    content_add(ud, name, runs);
    if (is_pack(name))
        look_inside(ud, S(""), false);
}

/**
 * Look into an archive in a ZIP archive.
 * @param s (const Source*)
 * @param e (const char*) its entry in the directory, 46 bytes
 * @param c (Contents*)
 * @return (void)
 */
static void look_in_zip(const Source* s, const char* e, Contents* c) {
    if (!may_look(c))
        return look_inside(c, S(""), false);
    Buf b = {0}, plain = {0};
    u64 at = le(e + 42, 4), size = le(e + 20, 4);
    Str h   = source_read(s, at, 30, &b);
    u32 how = (u32)le(e + 10, 2);
    if (h.n < 30 || memcmp(h.p, "PK\3\4", 4) || le(e + 8, 2) & 1 || (how != 0 && how != 8)) {
        look_inside(c, S(""), false);
        return buf_free(&b);
    }
    at += 30 + le(h.p + 26, 2) + le(h.p + 28, 2);
    if (!how) {
        size_t n = (size_t)MIN(size, (u64)MIN(*c->spare, (size_t)PACK_MAX));
        *c->spare -= n;
        look_inside(c, source_read(s, at, n, &b), n == size);
        return buf_free(&b);
    }
    Inflater* z = inflater_new(INFLATE_RAW);
    bool extra  = false;
    int state   = 0;
    size_t most = MIN(*c->spare, (size_t)PACK_MAX);
    for (u64 k = 0; k < size && !state && plain.n < most; k += HEAD) {
        Str in = source_read(s, at + k, (size_t)MIN((u64)HEAD, size - k), &b);
        state  = in.n ? inflater_feed(z, in, &plain, &extra) : -1;
    }
    inflater_free(z);
    *c->spare -= MIN(*c->spare, plain.n);
    look_inside(c, buf_str(&plain), state == 1);
    buf_free(&plain);
    buf_free(&b);
}

/**
 * List the files of a ZIP archive by the directory at its end.
 * @param s (const Source*)
 * @param c (Contents*)
 * @return (bool) false when there is no such directory
 */
static bool list_zip(const Source* s, Contents* c) {
    Buf b       = {0};
    u64 size    = s->size;
    u64 start   = size > HEAD + 22 ? size - HEAD - 22 : 0;
    Str tail    = source_read(s, start, HEAD + 22, &b);
    size_t end  = tail.n;
    u64 dir_end = 0, dir_size = 0;
    for (end = tail.n >= 22 ? tail.n - 21 : 0; end-- > 0;)
        if (!memcmp(tail.p + end, "PK\5\6", 4)) {
            dir_end  = start + end;
            dir_size = le(tail.p + end + 12, 4);
            break;
        }
    if (dir_size == UINT32_MAX && end >= 20 && !memcmp(tail.p + end - 20, "PK\6\7", 4)) {
        dir_end = le(tail.p + end - 12, 8);
        Str big = source_read(s, dir_end, 56, &b);
        if (big.n < 56 || memcmp(big.p, "PK\6\6", 4))
            dir_end = 0;
        else
            dir_size = le(big.p + 40, 8);
    }
    bool ok = dir_end && dir_size <= dir_end;
    c->more |= dir_size > LIST_MAX;
    Str dir = ok ? source_read(s, dir_end - dir_size, MIN(dir_size, LIST_MAX), &b) : S("");
    while (dir.n >= 46 && !memcmp(dir.p, "PK\1\2", 4)) {
        size_t n = le(dir.p + 28, 2), rest = n + le(dir.p + 30, 2) + le(dir.p + 32, 2);
        bool unix_mode = dir.p[5] == 3 || dir.p[5] == 19;
        u32 mode       = unix_mode ? (u32)le(dir.p + 40, 2) : 0;
        Str name       = str_sub(dir, 46, 46 + n);
        content_add(c, name, mode >> 12 == 8 && (mode & 0111) != 0);
        if (is_pack(name))
            look_in_zip(s, dir.p, c);
        dir = str_sub(dir, 46 + rest, dir.n);
    }
    buf_free(&b);
    c->masked = ok && dir_size > 46 && !c->files;
    return ok && c->files;
}

/**
 * List the files of a ZIP archive piece by piece from its start, as programs do that do not look at
 * the list at its end.
 * @param text (Str) its first part
 * @param c (Contents*)
 * @return (void)
 */
static void list_from_start(Str text, Contents* c) {
    c->more = true;
    while (text.n >= 30 && !memcmp(text.p, "PK\3\4", 4)) {
        size_t n = le(text.p + 26, 2), extra = le(text.p + 28, 2);
        u64 packed = le(text.p + 18, 4);
        content_add(c, str_sub(text, 30, 30 + n), false);
        if (le(text.p + 6, 2) & 8 || packed >= text.n)
            break;
        text = str_sub(text, 30 + n + extra + packed, text.n);
    }
}

/**
 * Tell whether a block is the start of a file in a tar archive.
 * @param text (Str)
 * @return (bool)
 */
static bool is_tar(Str text) { return text.n >= 512 && !memcmp(text.p + 257, "ustar", 5); }

/**
 * Return the name that the text before a file in a tar archive gives it, in lines such as
 * "18 path=a/b.txt".
 * @param s (Str)
 * @return (Str) empty when it gives none
 */
static Str tar_path(Str s) {
    while (s.n) {
        size_t n = 0, i = 0;
        for (; i < s.n && ch_digit(s.p[i]) && n <= s.n; i++)
            n = n * 10 + (size_t)(s.p[i] - '0');
        if (n <= i || n > s.n)
            break;
        Str line = str_sub(s, i, n - 1);
        if (str_starts(line, S(" path=")))
            return str_sub(line, 6, line.n);
        s = str_sub(s, n, s.n);
    }
    return S("");
}

/**
 * List the files of a tar archive.
 * @param text (Str) its first part
 * @param c (Contents*)
 * @return (void)
 */
static void list_tar(Str text, Contents* c) {
    Str longer = {0};
    Buf joined = {0};
    while (is_tar(text)) {
        u64 size  = 0;
        char type = text.p[156];
        for (int i = 124; i < 136 && size < (u64)1 << 50; i++)
            if (text.p[i] >= '0' && text.p[i] <= '7')
                size = size * 8 + (u64)(text.p[i] - '0');
        Str body = str_sub(text, 512, 512 + (size_t)MIN(size, text.n));
        if (type == 'L')
            longer = str_n(body.p, strnlen(body.p, body.n));
        else if (type == 'x')
            longer = tar_path(body);
        else if (type == '0' || !type) {
            joined.n = 0;
            if (!longer.n && !text.p[262] && text.p[345]) {
                buf_puts(&joined, str_n(text.p + 345, strnlen(text.p + 345, 155)));
                buf_putc(&joined, '/');
            }
            buf_puts(&joined, longer.n ? longer : str_n(text.p, strnlen(text.p, 100)));
            content_add(c, buf_str(&joined), text.p[104] & 1 || text.p[103] & 1 || text.p[102] & 1);
            if (is_pack(buf_str(&joined)))
                look_inside(c, may_look(c) ? body : S(""), body.n == size);
            longer = (Str){0};
        }
        text = str_sub(text, 512 + (size_t)MIN((size + 511) / 512 * 512, (u64)text.n), text.n);
        c->more |= !text.n;
    }
    buf_free(&joined);
}

/**
 * List a tar archive that is compressed with gzip, as far as its first megabytes go.
 * @param s (const Source*)
 * @param c (Contents*)
 * @return (void)
 */
static void list_tar_gz(const Source* s, Contents* c) {
    Buf packed = {0}, text = {0};
    Inflater* z = inflater_new(INFLATE_GZIP);
    bool extra  = false;
    int state   = 0;
    size_t most = c->depth ? MIN(*c->spare, (size_t)LIST_MAX) : LIST_MAX;
    for (u64 at = 0; at < PACK_MAX && !state && text.n < most; at += HEAD) {
        Str in = source_read(s, at, HEAD, &packed);
        state  = in.n ? inflater_feed(z, in, &text, &extra) : -1;
        if (!at && text.n >= 512 && !is_tar(buf_str(&text)))
            break;
    }
    if (c->depth)
        *c->spare -= MIN(*c->spare, text.n);
    list_tar(buf_str(&text), c);
    c->more |= state != 1;
    inflater_free(z);
    buf_free(&packed);
    buf_free(&text);
}

/**
 * Tell whether an old Office document holds macros.
 * @param s (const Source*)
 * @param msi (bool*) it is a Windows installer
 * @return (bool)
 */
static bool ole_macros(const Source* s, bool* msi) {
    static const char mark[] = "_\0V\0B\0A\0_\0P\0R\0O\0J\0E\0C\0T\0";
    static const char root[] = "R\0o\0o\0t\0 \0E\0n\0t\0r\0y\0";
    static const char id[]   = "\x84\x10\x0C\0\0\0\0\0\xC0\0\0\0\0\0\0F";
    bool found               = false;
    Buf b                    = {0};
    for (u64 at = 0; at < OLE_MAX && !found; at += 1 << 20) {
        Str t = source_read(s, at, 1 << 20, &b);
        for (size_t i = 0; i + 128 <= t.n && !found; i += 128) {
            found = !memcmp(t.p + i, mark, sizeof mark - 1);
            if (!memcmp(t.p + i, root, sizeof root - 1))
                *msi = !memcmp(t.p + i + 80, id, sizeof id - 1);
        }
        if (t.n < 1 << 20)
            break;
    }
    buf_free(&b);
    return found;
}

/**
 * Return the kind that the first and last bytes of a file tell.
 * @param s (const Source*)
 * @param head (Str)
 * @return (FileKind)
 */
static FileKind kind_by_magic(const Source* s, Str head) {
    for (size_t i = 0; i < ARRAY_LEN(magic); i++)
        if (head.n >= (size_t)magic[i].at + magic[i].n &&
            !memcmp(head.p + magic[i].at, magic[i].bytes, magic[i].n))
            return magic[i].kind;
    if (head.n >= 8 && !memcmp(head.p, "\xCA\xFE\xBA\xBE", 4))
        return head.p[4] || head.p[5] || head.p[6] || (u8)head.p[7] >= 40 ? FK_JAVA : FK_PROGRAM;
    if (head.n >= 64 && !memcmp(head.p, "MZ", 2)) {
        u64 pe = le(head.p + 60, 4);
        return pe + 4 <= head.n && !memcmp(head.p + pe, "PE\0\0", 4) ? FK_WINDOWS : FK_PLAIN;
    }
    if (head.n >= 8 && !memcmp(head.p, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)) {
        bool msi    = false;
        bool macros = ole_macros(s, &msi);
        return msi ? FK_WINDOWS : macros ? FK_MACRO : FK_PLAIN;
    }
    if (str_find(head, S("<key>PayloadContent</key>")) >= 0 &&
        str_find(head, S("<key>PayloadType</key>")) >= 0)
        return FK_PROFILE;
    Buf b      = {0};
    Str end    = s->size >= 512 ? source_read(s, s->size - 512, 4, &b) : S("");
    bool image = str_eq(end, S("koly"));
    buf_free(&b);
    return image ? FK_DISK : FK_PLAIN;
}

/**
 * List an archive of any kind that we can read.
 * @param s (const Source*)
 * @param head (Str) its first part
 * @param c (Contents*)
 * @return (void)
 */
static void list_archive(const Source* s, Str head, Contents* c) {
    if (is_tar(head)) {
        Buf b = {0};
        list_tar(source_read(s, 0, (size_t)MIN(s->size, (u64)LIST_MAX), &b), c);
        c->more |= s->size > LIST_MAX;
        buf_free(&b);
    } else if (str_starts(head, S("\x1F\x8B")))
        list_tar_gz(s, c);
    else if (is_rar(head) || is_7z(head)) {
        ArchiveEnd end = is_7z(head) ? sevenz_list(s, add_sealed, c) : rar_list(s, add_sealed, c);
        c->locked |= end == ARCHIVE_HIDDEN;
        c->more |= end != ARCHIVE_ALL;
    } else {
        bool zip       = str_starts(head, S("PK\3\4"));
        Contents front = {.spare = c->spare, .depth = c->depth}, back = front;
        list_from_start(head, &front);
        bool listed = list_zip(s, &back);
        back.locked |= zip && back.masked;
        Contents* one = listed || back.locked ? &back : &front;
        one->more |= c->more && !listed;
        one->sure = one->sure ? one->sure : front.sure;
        one->few  = one->few ? one->few : front.few;
        *c        = *one;
    }
}

/**
 * Judge an archive by the names of what is in it.
 * @param s (const Source*)
 * @param head (Str)
 * @return (FileVerdict) of FK_PLAIN also when it is no archive that we can read
 */
static FileVerdict judge_archive(const Source* s, Str head) {
    size_t spare = LIST_MAX;
    Contents c   = {.spare = &spare};
    Source all   = *s;
    all.spare    = &spare;
    list_archive(&all, head, &c);
    if (c.locked)
        return (FileVerdict){.kind = FK_LOCKED};
    if (c.macros && c.office)
        return (FileVerdict){.kind = FK_MACRO};
    if (c.android || (c.java && !c.sure))
        return (FileVerdict){.kind = c.android ? FK_ANDROID : FK_JAVA};
    u8 kind = c.sure                                              ? c.sure
              : c.trick || (!c.more && c.files && c.files <= FEW) ? c.few
                                                                  : FK_PLAIN;
    return (FileVerdict){.kind = kind, .inside = kind != FK_PLAIN, .trick = c.trick && kind};
}

/**
 * Judge a file.
 * @param path (const char*)
 * @param sent (Str)
 * @param name (Str)
 * @return (FileVerdict) by the names alone when the file cannot be read
 */
FileVerdict file_judge(const char* path, Str sent, Str name) {
    FileVerdict v = {0};
    Buf b         = {0};
    OsStat st;
    Str ext          = ending_of(name);
    const Ending *by = ending_find(ext), *was = ending_find(ending_of(str_trim(sent)));
    by     = by ? by : was;
    int fd = os_open(path, OS_READ | OS_NOFOLLOW);
    if (fd >= 0 && os_stat_fd(fd, &st) && st.file) {
        Source s = {.fd = fd, .size = st.size};
        Str head = source_read(&s, 0, HEAD, &b);
        v.kind   = (u8)kind_by_magic(&s, head);
        if (v.kind == FK_PLAIN)
            v = judge_archive(&s, head);
    }
    if (fd >= 0)
        os_close(fd);
    buf_free(&b);
    bool sure = v.kind != FK_PLAIN && !v.inside;
    if (by && !sure && by->kind != FK_PLAIN)
        v = (FileVerdict){.kind = by->kind};
    if (sure && v.kind == FK_JAVA && !by)
        v.kind = FK_PLAIN;
    if (v.kind == FK_PLAIN)
        return v;
    bool posing = (sure || v.inside) && is_calm(ext);
    if (v.kind == FK_MACRO)
        posing = str_ieq(ext, S("docx")) || str_ieq(ext, S("xlsx")) || str_ieq(ext, S("pptx"));
    v.trick = posing                                            ? TRICK_CONTENT
              : v.trick || name_hides(sent) || name_hides(name) ? TRICK_NAME
                                                                : TRICK_NONE;
    return v;
}

/**
 * Append what a file is.
 * @param v (FileVerdict)
 * @param out (Buf*)
 * @return (void)
 */
void file_words(FileVerdict v, Buf* out) {
    Str some = str_c(texts[v.kind < FK__N ? v.kind : 0].some);
    if (v.inside) {
        buf_puts(out, tr_text(S("Archive with ")));
        buf_puts(out, tr_text(some));
        return;
    }
    if (words_language() != words_languages) {
        buf_puts(out, tr_text(some));
        return;
    }
    size_t sp = (size_t)str_find_ch(some, ' ') + 1;
    buf_putc(out, (char)(some.p[sp] - (some.p[sp] >= 'a' ? 32 : 0)));
    buf_puts(out, str_sub(some, sp + 1, some.n));
}

/**
 * Return a sentence about what a file could do, or about its trick.
 * @param v (FileVerdict)
 * @return (const char*)
 */
const char* file_hint(FileVerdict v) {
    if (v.trick == TRICK_CONTENT)
        return "It is not what its name says.";
    if (v.trick == TRICK_NAME)
        return "Its name was made to hide what it is.";
    const char* here = v.kind == FK_WINDOWS   ? "Windows"
                       : v.kind == FK_LINUX   ? "Linux"
                       : v.kind == FK_ANDROID ? "Android"
                                              : "";
    return texts[strcmp(here, os_brand.hint) && v.kind < FK__N ? v.kind : FK_PROGRAM].hint;
}
