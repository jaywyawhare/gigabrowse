#include "../src/image/checksum.h"
#include "../src/shell/shell.h"
#include "image.h"
#include "os.h"
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>
#include <openssl/x509.h>
#include <stdio.h>

#define NONE 0xffffffffu
#define NAMESPACE "http://schemas.android.com/apk/res/android"

/**
 * Append a number, the low byte first.
 * @param b (Buf*)
 * @param v (u64)
 * @param bytes (int)
 * @return (void)
 */
static void put_le(Buf* b, u64 v, int bytes) {
    for (int i = 0; i < bytes; i++)
        buf_putc(b, (char)(v >> 8 * i));
}

/**
 * Write a number over what is there.
 * @param b (Buf*)
 * @param at (size_t)
 * @param v (u32)
 * @return (void)
 */
static void set_le(Buf* b, size_t at, u32 v) {
    for (int i = 0; i < 4; i++)
        b->p[at + (size_t)i] = (char)(v >> 8 * i);
}

enum {
    CHUNK_STRINGS  = 0x0001,
    CHUNK_TABLE    = 0x0002,
    CHUNK_XML      = 0x0003,
    CHUNK_NS       = 0x0100,
    CHUNK_NS_END   = 0x0101,
    CHUNK_TAG      = 0x0102,
    CHUNK_TAG_END  = 0x0103,
    CHUNK_IDS      = 0x0180,
    CHUNK_PACKAGE  = 0x0200,
    CHUNK_TYPE     = 0x0201,
    CHUNK_TYPESPEC = 0x0202
};

typedef enum {
    V_REF   = 0x01,
    V_TEXT  = 0x03,
    V_INT   = 0x10,
    V_FLAGS = 0x11,
    V_BOOL  = 0x12,
    V_COLOR = 0x1c
} ValueType;

typedef enum {
    A_THEME,
    A_LABEL,
    A_ICON,
    A_NAME,
    A_HAS_CODE,
    A_EXPORTED,
    A_LAUNCH_MODE,
    A_CONFIG_CHANGES,
    A_VALUE,
    A_MIME_TYPE,
    A_SCHEME,
    A_DRAWABLE,
    A_MIN_SDK,
    A_VERSION_CODE,
    A_VERSION_NAME,
    A_INPUT_MODE,
    A_TARGET_SDK,
    A_ALLOW_BACKUP,
    A_SUPPORTS_RTL,
    A_DOCUMENT_MODE,
    A_MAX_RECENTS,
    A_EXTRACT_LIBS,
    A_RESIZEABLE,
    A_PIP,
    A_HEAP_TAGS,
    A_REQUIRED,
    A_PACKAGE,
    A__N
} AttrName;

static const struct {
    const char* name;
    u32 id;
} attr_names[A__N] = {{"theme", 0x01010000},
                      {"label", 0x01010001},
                      {"icon", 0x01010002},
                      {"name", 0x01010003},
                      {"hasCode", 0x0101000c},
                      {"exported", 0x01010010},
                      {"launchMode", 0x0101001d},
                      {"configChanges", 0x0101001f},
                      {"value", 0x01010024},
                      {"mimeType", 0x01010026},
                      {"scheme", 0x01010027},
                      {"drawable", 0x01010199},
                      {"minSdkVersion", 0x0101020c},
                      {"versionCode", 0x0101021b},
                      {"versionName", 0x0101021c},
                      {"windowSoftInputMode", 0x0101022b},
                      {"targetSdkVersion", 0x01010270},
                      {"allowBackup", 0x01010280},
                      {"supportsRtl", 0x010103af},
                      {"documentLaunchMode", 0x01010445},
                      {"maxRecents", 0x01010446},
                      {"extractNativeLibs", 0x010104ea},
                      {"resizeableActivity", 0x010104f6},
                      {"supportsPictureInPicture", 0x010104f7},
                      {"allowNativeHeapPointerTagging", 0x01010612},
                      {"required", 0x0101028e},
                      {"package", 0}};

typedef struct XmlAttr {
    AttrName name;
    ValueType type;
    u32 number;
    const char* text;
} XmlAttr;

#define ATTRS 9

typedef struct XmlTag {
    int depth;
    const char* name;
    XmlAttr attrs[ATTRS];
    int n;
} XmlTag;

#define TEXT(a, s) {(a), V_TEXT, 0, (s)}
#define NUM(a, v) {(a), V_INT, (v), NULL}
#define BITS(a, v) {(a), V_FLAGS, (v), NULL}
#define YES(a) {(a), V_BOOL, NONE, NULL}
#define NO(a) {(a), V_BOOL, 0, NULL}
#define REF(a, v) {(a), V_REF, (v), NULL}

enum { RES_ICON = 0x7f010000, RES_ART, RES_GROUND };

enum {
    THEME_PLAIN     = 0x01030129,
    ADJUST_RESIZE   = 0x10,
    DOCUMENT_ALWAYS = 2,

    CHANGES = 0x0004 | 0x0008 | 0x0010 | 0x0020 | 0x0040 | 0x0080 | 0x0100 | 0x0200 | 0x0400 |
        0x0800 | 0x1000 | 0x2000 | 0x4000 | 0x40000000
};

#define VERSION_CODE 100

// clang-format off
static const XmlTag manifest[] = {
    {0, "manifest", {NUM(A_VERSION_CODE, VERSION_CODE), TEXT(A_VERSION_NAME, APP_VERSION),
                     TEXT(A_PACKAGE, APP_ID)}, 3},
    {1, "uses-sdk", {NUM(A_MIN_SDK, 30), NUM(A_TARGET_SDK, 34)}, 2},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.INTERNET")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.VIBRATE")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.ACCESS_NETWORK_STATE")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.CAMERA")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.RECORD_AUDIO")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.ACCESS_FINE_LOCATION")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.ACCESS_COARSE_LOCATION")}, 1},
    {1, "uses-permission", {TEXT(A_NAME, "android.permission.POST_NOTIFICATIONS")}, 1},
    {1, "uses-feature", {TEXT(A_NAME, "android.hardware.camera"), NO(A_REQUIRED)}, 2},
    {1, "uses-feature", {TEXT(A_NAME, "android.hardware.microphone"), NO(A_REQUIRED)}, 2},
    {1, "uses-feature", {TEXT(A_NAME, "android.hardware.location"), NO(A_REQUIRED)}, 2},
    {1, "queries", {{0}}, 0},
    {2, "intent", {{0}}, 0},
    {3, "action", {TEXT(A_NAME, "android.intent.action.VIEW")}, 1},
    {3, "data", {TEXT(A_SCHEME, "mailto")}, 1},
    {2, "intent", {{0}}, 0},
    {3, "action", {TEXT(A_NAME, "android.intent.action.VIEW")}, 1},
    {3, "data", {TEXT(A_SCHEME, "tel")}, 1},
    {2, "intent", {{0}}, 0},
    {3, "action", {TEXT(A_NAME, "android.intent.action.VIEW")}, 1},
    {3, "data", {TEXT(A_SCHEME, "sms")}, 1},
    {2, "intent", {{0}}, 0},
    {3, "action", {TEXT(A_NAME, "android.intent.action.VIEW")}, 1},
    {3, "data", {TEXT(A_SCHEME, "geo")}, 1},
    {2, "intent", {{0}}, 0},
    {3, "action", {TEXT(A_NAME, "android.intent.action.VIEW")}, 1},
    {3, "data", {TEXT(A_SCHEME, "market")}, 1},
    {1, "application", {TEXT(A_LABEL, APP_NAME), REF(A_ICON, RES_ICON), NO(A_HAS_CODE),
                        NO(A_ALLOW_BACKUP), YES(A_SUPPORTS_RTL), YES(A_EXTRACT_LIBS),
                        YES(A_RESIZEABLE), NO(A_HEAP_TAGS)}, 8},
    {2, "activity", {REF(A_THEME, THEME_PLAIN), TEXT(A_NAME, "android.app.NativeActivity"),
                     YES(A_EXPORTED), BITS(A_CONFIG_CHANGES, CHANGES),
                     BITS(A_INPUT_MODE, ADJUST_RESIZE), NUM(A_DOCUMENT_MODE, DOCUMENT_ALWAYS),
                     NUM(A_MAX_RECENTS, 1), YES(A_PIP)}, 8},
    {3, "meta-data", {TEXT(A_NAME, "android.app.lib_name"), TEXT(A_VALUE, APP_PROGRAM)}, 2},
    {3, "intent-filter", {{0}}, 0},
    {4, "action", {TEXT(A_NAME, "android.intent.action.MAIN")}, 1},
    {4, "category", {TEXT(A_NAME, "android.intent.category.LAUNCHER")}, 1},
    {4, "category", {TEXT(A_NAME, "android.intent.category.APP_BROWSER")}, 1},
    {3, "intent-filter", {{0}}, 0},
    {4, "action", {TEXT(A_NAME, "android.intent.action.VIEW")}, 1},
    {4, "category", {TEXT(A_NAME, "android.intent.category.DEFAULT")}, 1},
    {4, "category", {TEXT(A_NAME, "android.intent.category.BROWSABLE")}, 1},
    {4, "data", {TEXT(A_SCHEME, "http")}, 1},
    {4, "data", {TEXT(A_SCHEME, "https")}, 1},
    {3, "intent-filter", {{0}}, 0},
    {4, "action", {TEXT(A_NAME, "android.intent.action.SEND")}, 1},
    {4, "category", {TEXT(A_NAME, "android.intent.category.DEFAULT")}, 1},
    {4, "data", {TEXT(A_MIME_TYPE, "text/plain")}, 1},
    {3, "intent-filter", {{0}}, 0},
    {4, "action", {TEXT(A_NAME, "android.intent.action.WEB_SEARCH")}, 1},
    {4, "category", {TEXT(A_NAME, "android.intent.category.DEFAULT")}, 1},
};

static const XmlTag icon[] = {
    {0, "adaptive-icon", {{0}}, 0},
    {1, "background", {REF(A_DRAWABLE, RES_GROUND)}, 1},
    {1, "foreground", {REF(A_DRAWABLE, RES_ART)}, 1},
};
// clang-format on

typedef VEC(const char*) Names;

/**
 * Return the number of a string, which is added when it is new.
 * @param l (Names*)
 * @param s (const char*)
 * @return (u32)
 */
static u32 name_no(Names* l, const char* s) {
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->p[i], s))
            return (u32)i;
    vec_push(l, s);
    return (u32)l->n - 1;
}

/**
 * Append strings, all of ASCII, as a chunk.
 * @param l (const Names*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_strings(const Names* l, Buf* out) {
    enum { HEAD = 28 };

    Buf text = {0}, at = {0};
    for (size_t i = 0; i < l->n; i++) {
        put_le(&at, text.n, 4);
        put_le(&text, strlen(l->p[i]), 2);
        for (const char* p = l->p[i]; *p; p++)
            put_le(&text, (u8)*p, 2);
        put_le(&text, 0, 2);
    }
    while (text.n % 4)
        buf_putc(&text, 0);
    put_le(out, CHUNK_STRINGS, 2);
    put_le(out, HEAD, 2);
    put_le(out, HEAD + at.n + text.n, 4);
    put_le(out, l->n, 4);
    put_le(out, 0, 4);
    put_le(out, 0, 4);
    put_le(out, HEAD + at.n, 4);
    put_le(out, 0, 4);
    buf_puts(out, buf_str(&at));
    buf_puts(out, buf_str(&text));
    buf_free(&at);
    buf_free(&text);
}

/**
 * Append the head of a part of a document.
 * @param out (Buf*)
 * @param kind (int)
 * @param size (u32) of what follows the head
 * @return (void)
 */
static void put_node(Buf* out, int kind, u32 size) {
    enum { HEAD = 16 };

    put_le(out, (u64)kind, 2);
    put_le(out, HEAD, 2);
    put_le(out, HEAD + size, 4);
    put_le(out, 1, 4);
    put_le(out, NONE, 4);
}

/**
 * Append the beginning of an element.
 * @param t (const XmlTag*)
 * @param names (Names*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_tag(const XmlTag* t, Names* names, Buf* out) {
    enum { ATTR = 20 };

    put_node(out, CHUNK_TAG, (u32)(ATTR + ATTR * t->n));
    put_le(out, NONE, 4);
    put_le(out, name_no(names, t->name), 4);
    put_le(out, ATTR, 2);
    put_le(out, ATTR, 2);
    put_le(out, (u64)t->n, 2);
    put_le(out, 0, 6);
    for (int i = 0; i < t->n; i++) {
        const XmlAttr* a = &t->attrs[i];
        const u32 v      = a->type == V_TEXT ? name_no(names, a->text) : a->number;
        put_le(out, a->name == A_PACKAGE ? NONE : name_no(names, NAMESPACE), 4);
        put_le(out, (u64)a->name, 4);
        put_le(out, a->type == V_TEXT ? v : NONE, 4);
        put_le(out, 8, 2);
        put_le(out, 0, 1);
        put_le(out, a->type, 1);
        put_le(out, v, 4);
    }
}

/**
 * Append the end of an element or of the namespace.
 * @param out (Buf*)
 * @param kind (int)
 * @param a (u32)
 * @param b (u32)
 * @return (void)
 */
static void put_pair(Buf* out, int kind, u32 a, u32 b) {
    put_node(out, kind, 8);
    put_le(out, a, 4);
    put_le(out, b, 4);
}

/**
 * Write a document in its binary form.
 * @param tags (const XmlTag*)
 * @param n (int)
 * @param out (Buf*)
 * @return (void)
 */
static void put_document(const XmlTag* tags, int n, Buf* out) {
    Names names = {0};
    Buf body = {0}, head = {0};
    for (int i = 0; i < A__N; i++)
        vec_push(&names, attr_names[i].name);
    const u32 space = name_no(&names, NAMESPACE), prefix = name_no(&names, "android");
    put_pair(&body, CHUNK_NS, prefix, space);
    for (int i = 0; i < n; i++) {
        put_tag(&tags[i], &names, &body);
        const int next = i + 1 < n ? tags[i + 1].depth : 0;
        for (int depth = tags[i].depth, k = i; depth >= next; depth--) {
            while (tags[k].depth != depth)
                k--;
            put_pair(&body, CHUNK_TAG_END, NONE, name_no(&names, tags[k].name));
        }
        if (i + 1 == n)
            break;
    }
    put_pair(&body, CHUNK_NS_END, prefix, space);
    put_strings(&names, &head);
    put_le(&head, CHUNK_IDS, 2);
    put_le(&head, 8, 2);
    put_le(&head, 8 + 4 * A_PACKAGE, 4);
    for (int i = 0; i < A_PACKAGE; i++)
        put_le(&head, attr_names[i].id, 4);
    put_le(out, CHUNK_XML, 2);
    put_le(out, 8, 2);
    put_le(out, 8 + head.n + body.n, 4);
    buf_puts(out, buf_str(&head));
    buf_puts(out, buf_str(&body));
    buf_free(&head);
    buf_free(&body);
    vec_free(&names);
}

/**
 * Write the table of the resources: the icon, what it consists of, and where they are.
 * @param out (Buf*)
 * @return (void)
 */
static void put_table(Buf* out) {
    enum { PACKAGE_HEAD = 288, CONFIG = 64, TYPE_HEAD = 20 + CONFIG, ENTRY = 16, ENTRIES = 3 };

    static const char* const keys[ENTRIES] = {"icon", "art", "ground"};
    static const u32 ground                = 0xff202124;
    Names files = {0}, types = {0}, names = {0};
    Buf pool = {0}, type_pool = {0}, key_pool = {0}, rest = {0};
    vec_push(&files, "res/icon.xml");
    vec_push(&files, "res/art.png");
    vec_push(&types, "mipmap");
    for (int i = 0; i < ENTRIES; i++)
        vec_push(&names, keys[i]);
    put_strings(&files, &pool);
    put_strings(&types, &type_pool);
    put_strings(&names, &key_pool);
    put_le(&rest, CHUNK_TYPESPEC, 2);
    put_le(&rest, 16, 2);
    put_le(&rest, 16 + 4 * ENTRIES, 4);
    put_le(&rest, 1, 4);
    put_le(&rest, ENTRIES, 4);
    put_le(&rest, 0, 4);
    put_le(&rest, 0, 8);
    put_le(&rest, CHUNK_TYPE, 2);
    put_le(&rest, TYPE_HEAD, 2);
    put_le(&rest, TYPE_HEAD + (4 + ENTRY) * ENTRIES, 4);
    put_le(&rest, 1, 4);
    put_le(&rest, ENTRIES, 4);
    put_le(&rest, TYPE_HEAD + 4 * ENTRIES, 4);
    put_le(&rest, CONFIG, 4);
    for (int i = 4; i < CONFIG; i++)
        buf_putc(&rest, 0);
    for (int i = 0; i < ENTRIES; i++)
        put_le(&rest, (u64)(ENTRY * i), 4);
    for (int i = 0; i < ENTRIES; i++) {
        const bool file = i < (int)files.n;
        put_le(&rest, 8, 2);
        put_le(&rest, 0, 2);
        put_le(&rest, (u64)i, 4);
        put_le(&rest, 8, 2);
        put_le(&rest, 0, 1);
        put_le(&rest, file ? V_TEXT : V_COLOR, 1);
        put_le(&rest, file ? (u32)i : ground, 4);
    }
    const u32 package = (u32)(PACKAGE_HEAD + type_pool.n + key_pool.n + rest.n);
    put_le(out, CHUNK_TABLE, 2);
    put_le(out, 12, 2);
    put_le(out, 12 + pool.n + package, 4);
    put_le(out, 1, 4);
    buf_puts(out, buf_str(&pool));
    put_le(out, CHUNK_PACKAGE, 2);
    put_le(out, PACKAGE_HEAD, 2);
    put_le(out, package, 4);
    put_le(out, RES_ICON >> 24, 4);
    for (size_t i = 0; i < 128; i++)
        put_le(out, i < strlen(APP_ID) ? (u8)APP_ID[i] : 0, 2);
    put_le(out, PACKAGE_HEAD, 4);
    put_le(out, types.n, 4);
    put_le(out, PACKAGE_HEAD + type_pool.n, 4);
    put_le(out, names.n, 4);
    put_le(out, 0, 4);
    buf_puts(out, buf_str(&type_pool));
    buf_puts(out, buf_str(&key_pool));
    buf_puts(out, buf_str(&rest));
    buf_free(&pool);
    buf_free(&type_pool);
    buf_free(&key_pool);
    buf_free(&rest);
    vec_free(&files);
    vec_free(&types);
    vec_free(&names);
}

/**
 * Draw the icon.
 * @param out (Buf*) a PNG
 * @return (void)
 */
static void put_art(Buf* out) {
    enum { SIZE = 432, INNER = 336 };

    Surface* s = surface_new(SIZE, SIZE);
    if (!s)
        return;
    Canvas* c        = canvas_new(s);
    const f32 margin = (f32)(SIZE - INNER) / 2;
    canvas_set_transform(c, (Mat){1, 0, 0, 1, margin, margin});
    ui_app_icon(c, INNER);
    canvas_free(c);
    png_encode(s, out);
    surface_free(s);
}

/**
 * Append what the head of a file and its line in the list have in common.
 * @param b (Buf*)
 * @param data (Str) the file
 * @param packed (size_t) bytes; the same as data.n when it is stored
 * @param name (Str)
 * @param pad (size_t)
 * @return (void)
 */
static void put_facts(Buf* b, Str data, size_t packed, Str name, size_t pad) {
    enum { VERSION = 20, DEFLATED = 8, NEW_YEAR_1980 = 1 << 5 | 1 };

    put_le(b, VERSION, 2);
    put_le(b, 0, 2);
    put_le(b, packed == data.n ? 0 : DEFLATED, 2);
    put_le(b, 0, 2);
    put_le(b, NEW_YEAR_1980, 2);
    put_le(b, crc32_ieee(0, data.p, data.n), 4);
    put_le(b, packed, 4);
    put_le(b, data.n, 4);
    put_le(b, name.n, 2);
    put_le(b, pad, 2);
}

/**
 * Add a file to the archive; one that is stored begins at a multiple of 4, as the system wants.
 * @param zip (Buf*)
 * @param list (Buf*) the directory of the archive
 * @param name (Str)
 * @param data (Str)
 * @param pack (bool)
 * @return (void)
 */
static void add(Buf* zip, Buf* list, Str name, Str data, bool pack) {
    enum { HEAD = 30 };

    Buf packed   = {0};
    const u32 at = (u32)zip->n;
    if (pack)
        deflate_raw(data, &packed);
    if (!pack || packed.n >= data.n) {
        packed.n = 0;
        buf_puts(&packed, data);
    }
    const size_t pad = (4 - (at + HEAD + name.n) % 4) % 4;
    buf_puts(zip, S("PK\3\4"));
    put_facts(zip, data, packed.n, name, pad);
    buf_puts(zip, name);
    put_le(zip, 0, (int)pad);
    buf_puts(zip, buf_str(&packed));
    buf_puts(list, S("PK\1\2"));
    put_le(list, 20, 2);
    put_facts(list, data, packed.n, name, 0);
    put_le(list, 0, 2);
    put_le(list, 0, 2);
    put_le(list, 0, 2);
    put_le(list, 0, 4);
    put_le(list, at, 4);
    buf_puts(list, name);
    buf_free(&packed);
}

/**
 * Append data with its length before it.
 * @param out (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void put_sized(Buf* out, Str s) {
    put_le(out, s.n, 4);
    buf_puts(out, s);
}

/**
 * Append the sums of the pieces of a part of the package, of a megabyte each.
 * @param part (Str)
 * @param sums (Buf*)
 * @return (u32) how many
 */
static u32 sum_pieces(Str part, Buf* sums) {
    enum { PIECE = 1 << 20 };

    u32 n = 0;
    for (size_t at = 0; at < part.n; at += PIECE, n++) {
        const Str piece = str_sub(part, at, at + PIECE);
        Buf b           = {0};
        u8 sum[SHA256_DIGEST_LENGTH];
        buf_putc(&b, (char)0xa5);
        put_sized(&b, piece);
        SHA256((const u8*)b.p, b.n, sum);
        buf_puts(sums, str_n((const char*)sum, sizeof sum));
        buf_free(&b);
    }
    return n;
}

/**
 * Get the key to sign with and its certificate from a file, or make both.
 * @param path (const char*)
 * @param cert (X509**)
 * @return (EVP_PKEY*) NULL when that failed
 */
static EVP_PKEY* get_key(const char* path, X509** cert) {
    EVP_PKEY* key = NULL;
    *cert         = NULL;
    FILE* f       = fopen(path, "rb");
    if (f) {
        key   = PEM_read_PrivateKey(f, NULL, NULL, NULL);
        *cert = PEM_read_X509(f, NULL, NULL, NULL);
        fclose(f);
        return *cert ? key : NULL;
    }

    enum { YEARS = 30 };

    key             = EVP_EC_gen("P-256");
    X509* x         = X509_new();
    X509_NAME* name = X509_NAME_new();
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const u8*)APP_NAME, -1, -1, 0);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_set_version(x, X509_VERSION_3);
    X509_gmtime_adj(X509_getm_notBefore(x), 0);
    X509_time_adj_ex(X509_getm_notAfter(x), YEARS * 365, 0, NULL);
    X509_set_subject_name(x, name);
    X509_set_issuer_name(x, name);
    X509_NAME_free(name);
    X509_set_pubkey(x, key);
    const int fd = os_open(path, OS_WRITE | OS_CREATE | OS_NEW);
    f            = fd >= 0 ? fdopen(fd, "wb") : NULL;
    bool ok      = f && key && X509_sign(x, key, EVP_sha256()) > 0 &&
                   PEM_write_PrivateKey(f, key, NULL, NULL, 0, NULL, NULL) && PEM_write_X509(f, x);
    if (f)
        ok = fclose(f) == 0 && ok;
    *cert = x;
    return ok ? key : NULL;
}

/**
 * Append a signature of data.
 * @param key (EVP_PKEY*)
 * @param data (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool sign(EVP_PKEY* key, Str data, Buf* out) {
    EVP_MD_CTX* c = EVP_MD_CTX_new();
    u8 sig[256];
    size_t n      = sizeof sig;
    const bool ok = EVP_DigestSignInit(c, NULL, EVP_sha256(), NULL, key) == 1 &&
                    EVP_DigestSign(c, sig, &n, (const u8*)data.p, data.n) == 1;
    EVP_MD_CTX_free(c);
    if (ok)
        buf_puts(out, str_n((const char*)sig, n));
    return ok;
}

/**
 * Make the block with the signature, which stands between the files and their list.
 * @param key (EVP_PKEY*)
 * @param cert (X509*)
 * @param sum (Str) of the package
 * @param out (Buf*)
 * @return (bool)
 */
static bool put_signature(EVP_PKEY* key, X509* cert, Str sum, Buf* out) {
    enum { ECDSA_SHA256 = 0x0201, SCHEME_2 = 0x7109871a };

    u8 *der = NULL, *spki = NULL;
    const int nder = i2d_X509(cert, &der), nspki = i2d_PUBKEY(key, &spki);
    Buf one = {0}, data = {0}, sig = {0}, sigs = {0}, signer = {0}, list = {0};
    put_le(&one, ECDSA_SHA256, 4);
    put_sized(&one, sum);
    put_le(&data, one.n + 4, 4);
    put_sized(&data, buf_str(&one));
    put_le(&data, (u64)nder + 4, 4);
    put_sized(&data, str_n((const char*)der, (size_t)nder));
    put_le(&data, 0, 4);
    const bool ok = nder > 0 && nspki > 0 && sign(key, buf_str(&data), &sig);
    put_le(&sigs, ECDSA_SHA256, 4);
    put_sized(&sigs, buf_str(&sig));
    put_sized(&signer, buf_str(&data));
    put_le(&signer, sigs.n + 4, 4);
    put_sized(&signer, buf_str(&sigs));
    put_sized(&signer, str_n((const char*)spki, (size_t)MAX(0, nspki)));
    put_le(&list, signer.n + 4, 4);
    put_sized(&list, buf_str(&signer));
    const u64 size = 8 + 4 + list.n + 8 + 16;
    put_le(out, size, 8);
    put_le(out, 4 + list.n, 8);
    put_le(out, SCHEME_2, 4);
    buf_puts(out, buf_str(&list));
    put_le(out, size, 8);
    buf_puts(out, S("APK Sig Block 42"));
    Buf* const all[] = {&one, &data, &sig, &sigs, &signer, &list};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        buf_free(all[i]);
    OPENSSL_free(der);
    OPENSSL_free(spki);
    return ok;
}

/**
 * Put the files, the signature and the list together.
 * @param files (Buf*) grows to the package
 * @param list (const Buf*)
 * @param n (int) files
 * @param key_path (const char*)
 * @return (bool)
 */
static bool finish(Buf* files, const Buf* list, int n, const char* key_path) {
    enum { LIST_AT = 16 };

    Buf end = {0}, sums = {0}, all = {0}, block = {0};
    u8 sum[SHA256_DIGEST_LENGTH];
    X509* cert;
    EVP_PKEY* key = get_key(key_path, &cert);
    buf_puts(&end, S("PK\5\6"));
    put_le(&end, 0, 4);
    put_le(&end, (u64)n, 2);
    put_le(&end, (u64)n, 2);
    put_le(&end, list->n, 4);
    put_le(&end, files->n, 4);
    put_le(&end, 0, 2);
    u32 pieces = sum_pieces(buf_str(files), &sums);
    pieces += sum_pieces(buf_str(list), &sums);
    pieces += sum_pieces(buf_str(&end), &sums);
    buf_putc(&all, 0x5a);
    put_le(&all, pieces, 4);
    buf_puts(&all, buf_str(&sums));
    SHA256((const u8*)all.p, all.n, sum);
    const bool ok = key && put_signature(key, cert, str_n((const char*)sum, sizeof sum), &block);
    buf_puts(files, buf_str(&block));
    set_le(&end, LIST_AT, (u32)files->n);
    buf_puts(files, buf_str(list));
    buf_puts(files, buf_str(&end));
    buf_free(&end);
    buf_free(&sums);
    buf_free(&all);
    buf_free(&block);
    X509_free(cert);
    EVP_PKEY_free(key);
    return ok;
}

/**
 * Tell which folder of the package a program for Android belongs in.
 * @param elf (Str)
 * @return (const char*) NULL when it is none that we make
 */
static const char* abi_of(Str elf) {
    enum { MACHINE_AT = 18, X86_64 = 62, ARM64 = 183 };

    if (elf.n < 64 || memcmp(elf.p, "\177ELF\2\1", 6) != 0)
        return NULL;
    const int machine = (u8)elf.p[MACHINE_AT] | (u8)elf.p[MACHINE_AT + 1] << 8;
    return machine == ARM64 ? "arm64-v8a" : machine == X86_64 ? "x86_64" : NULL;
}

/**
 * Make the package.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const char* const names[] = {"lib" APP_PROGRAM ".so", "libbrowser_child.so",
                                        "libbrowser_child-jit.so", "libbrowser_child-gpu.so",
                                        "libbrowser_child-net.so"};
    Buf file[ARRAY_LEN(names)]       = {0};
    Buf zip = {0}, list = {0}, xml = {0}, art = {0}, icon_xml = {0}, table = {0};
    char path[1200];
    int n = 4;
    if (argc != 8 || strlen(argv[7]) > 1000) {
        fprintf(stderr,
                "usage: pack_apk LIBRARY CHILD CHILD_JIT CHILD_GPU CHILD_NET KEY DIRECTORY\n");
        return 2;
    }
    put_document(manifest, ARRAY_LEN(manifest), &xml);
    put_document(icon, ARRAY_LEN(icon), &icon_xml);
    put_table(&table);
    put_art(&art);
    add(&zip, &list, S("AndroidManifest.xml"), buf_str(&xml), true);
    add(&zip, &list, S("resources.arsc"), buf_str(&table), false);
    add(&zip, &list, S("res/icon.xml"), buf_str(&icon_xml), true);
    add(&zip, &list, S("res/art.png"), buf_str(&art), false);
    for (size_t i = 0; i < ARRAY_LEN(names); i++, n++) {
        const char* abi = file_read(argv[1 + i], &file[i]) ? abi_of(buf_str(&file[i])) : NULL;
        if (!abi || strcmp(abi, abi_of(buf_str(&file[0]))) != 0) {
            fprintf(stderr, "pack_apk: %s is not there, or not for Android\n", argv[1 + i]);
            return 1;
        }
        snprintf(path, sizeof path, "lib/%s/%s", abi, names[i]);
        add(&zip, &list, str_c(path), buf_str(&file[i]), true);
    }
    if (!finish(&zip, &list, n, argv[6])) {
        fprintf(stderr, "pack_apk: %s has no key to sign with\n", argv[6]);
        return 1;
    }
    os_make_dirs(argv[7]);
    snprintf(path, sizeof path, "%s/" APP_PROGRAM "-" APP_VERSION "-android-%s.apk", argv[7],
             abi_of(buf_str(&file[0])));
    if (!file_write(path, buf_str(&zip))) {
        fprintf(stderr, "pack_apk: cannot write %s\n", path);
        return 1;
    }
    printf("%s\n", path);
    Buf* const all[] = {&zip,     &list,    &xml,     &art,     &icon_xml, &table,
                        &file[0], &file[1], &file[2], &file[3], &file[4]};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        buf_free(all[i]);
    return 0;
}
