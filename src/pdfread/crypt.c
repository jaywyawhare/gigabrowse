#include "internal.h"
#include <openssl/evp.h>
#include <openssl/rand.h>

typedef enum { METHOD_NONE, METHOD_RC4, METHOD_AES128, METHOD_AES256 } Method;

struct Crypt {
    Obj dict;
    int v, r, bits;
    u8 o[48], u[48], oe[32], ue[32];
    i32 p;
    bool metadata, ready;
    Str id;
    Method strings, streams;
    u8 key[32];
    int nkey;
};

static const u8 pad[32] = {0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E,
                           0x56, 0xFF, 0xFA, 0x01, 0x08, 0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68,
                           0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A};

/**
 * Encrypt or decrypt in place with RC4.
 * @param key (const u8*)
 * @param nkey (int)
 * @param p (u8*)
 * @param n (size_t)
 * @return (void)
 */
static void rc4(const u8* key, int nkey, u8* p, size_t n) {
    u8 s[256];
    for (int i = 0; i < 256; i++)
        s[i] = (u8)i;
    for (int i = 0, j = 0; i < 256; i++) {
        j    = (j + s[i] + key[i % nkey]) & 255;
        u8 t = s[i];
        s[i] = s[j];
        s[j] = t;
    }
    u8 a = 0, b = 0;
    for (size_t i = 0; i < n; i++) {
        a += 1;
        b += s[a];
        u8 t = s[a];
        s[a] = s[b];
        s[b] = t;
        p[i] ^= s[(u8)(s[a] + s[b])];
    }
}

/**
 * Hash the parts one after the other.
 * @param md (const EVP_MD*)
 * @param parts (const Str*)
 * @param n (int)
 * @param out (u8*)
 * @return (void)
 */
static void digest(const EVP_MD* md, const Str* parts, int n, u8* out) {
    EVP_MD_CTX* c = EVP_MD_CTX_new();
    EVP_DigestInit_ex(c, md, NULL);
    for (int i = 0; i < n; i++)
        EVP_DigestUpdate(c, parts[i].p, parts[i].n);
    EVP_DigestFinal_ex(c, out, NULL);
    EVP_MD_CTX_free(c);
}

/**
 * Run AES in CBC mode over whole blocks.
 * @param key (const u8*)
 * @param nkey (int)
 * @param iv (const u8*)
 * @param in (const u8*)
 * @param n (size_t)
 * @param out (u8*)
 * @param encrypt (bool)
 * @return (void)
 */
static void aes(const u8* key, int nkey, const u8* iv, const u8* in, size_t n, u8* out,
                bool encrypt) {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int got           = 0;
    EVP_CipherInit_ex(c, nkey == 32 ? EVP_aes_256_cbc() : EVP_aes_128_cbc(), NULL, key, iv,
                      encrypt);
    EVP_CIPHER_CTX_set_padding(c, 0);
    EVP_CipherUpdate(c, out, &got, in, (int)(n & ~(size_t)15));
    EVP_CIPHER_CTX_free(c);
}

/**
 * Borrow raw memory as a Str.
 * @param p (const void*)
 * @param n (size_t)
 * @return (Str)
 */
static Str bytes(const void* p, size_t n) { return str_n(p, n); }

/**
 * Compute the file key of revisions 2 to 4 from a padded password (algorithm 2).
 * @param c (const Crypt*)
 * @param pw (const u8[32])
 * @param key (u8*)
 * @return (void)
 */
static void key_from(const Crypt* c, const u8 pw[32], u8* key) {
    u8 h[16], p[4] = {(u8)c->p, (u8)(c->p >> 8), (u8)(c->p >> 16), (u8)(c->p >> 24)};
    static const u8 ones[4] = {255, 255, 255, 255};
    Str parts[]             = {bytes(pw, 32), bytes(c->o, 32), bytes(p, 4), c->id, bytes(ones, 4)};
    digest(EVP_md5(), parts, c->r >= 4 && !c->metadata ? 5 : 4, h);
    for (int i = 0; i < 50 && c->r >= 3; i++) {
        Str again = bytes(h, (size_t)c->nkey);
        digest(EVP_md5(), &again, 1, h);
    }
    memcpy(key, h, (size_t)c->nkey);
}

/**
 * Check a key of revisions 2 to 4 against U (algorithms 4 to 6).
 * @param c (const Crypt*)
 * @param key (const u8*)
 * @return (bool)
 */
static bool key_fits(const Crypt* c, const u8* key) {
    u8 h[32];
    if (c->r == 2) {
        memcpy(h, pad, 32);
        rc4(key, c->nkey, h, 32);
        return !memcmp(h, c->u, 32);
    }
    Str parts[] = {bytes(pad, 32), c->id};
    digest(EVP_md5(), parts, 2, h);
    for (int i = 0; i < 20; i++) {
        u8 k[16];
        for (int j = 0; j < c->nkey; j++)
            k[j] = key[j] ^ (u8)i;
        rc4(k, c->nkey, h, 16);
    }
    return !memcmp(h, c->u, 16);
}

/**
 * Cut or fill a password to 32 bytes.
 * @param pw (Str)
 * @param out (u8[32])
 * @return (void)
 */
static void pad_password(Str pw, u8 out[32]) {
    size_t n = MIN(pw.n, 32);
    if (n)
        memcpy(out, pw.p, n);
    memcpy(out + n, pad, 32 - n);
}

/**
 * Get the user's password out of O with that of the owner (algorithm 7).
 * @param c (const Crypt*)
 * @param pw (Str)
 * @param out (u8[32])
 * @return (void)
 */
static void owner_to_user(const Crypt* c, Str pw, u8 out[32]) {
    u8 h[16], p[32];
    pad_password(pw, p);
    Str part = bytes(p, 32);
    digest(EVP_md5(), &part, 1, h);
    for (int i = 0; i < 50 && c->r >= 3; i++) {
        part = bytes(h, 16);
        digest(EVP_md5(), &part, 1, h);
    }
    memcpy(out, c->o, 32);
    for (int i = c->r == 2 ? 0 : 19; i >= 0; i--) {
        u8 k[16];
        for (int j = 0; j < c->nkey; j++)
            k[j] = h[j] ^ (u8)i;
        rc4(k, c->nkey, out, 32);
    }
}

/**
 * Hash of revisions 5 and 6 (algorithm 2.B). user: the U entry when it is the owner's password.
 * @param r (int)
 * @param pw (Str)
 * @param salt (const u8*)
 * @param user (Str)
 * @param out (u8[32])
 * @return (void)
 */
static void hash_r6(int r, Str pw, const u8* salt, Str user, u8 out[32]) {
    u8 k[64];
    size_t nk   = 32;
    Str parts[] = {pw, bytes(salt, 8), user};
    digest(EVP_sha256(), parts, 3, k);
    Buf a = {0}, e = {0};
    for (int i = 0; r >= 6 && i < 1000; i++) {
        a.n = e.n = 0;
        for (int j = 0; j < 64; j++) {
            buf_puts(&a, pw);
            buf_put(&a, k, nk);
            buf_puts(&a, user);
        }
        buf_reserve(&e, a.n);
        aes(k, 16, k + 16, (const u8*)a.p, a.n, (u8*)e.p, true);
        int mod = 0;
        for (int j = 0; j < 16; j++)
            mod += (u8)e.p[j];
        const EVP_MD* md[] = {EVP_sha256(), EVP_sha384(), EVP_sha512()};
        Str all            = bytes(e.p, a.n);
        digest(md[mod % 3], &all, 1, k);
        nk = 32 + 16 * (size_t)(mod % 3);
        if (i >= 63 && (u8)e.p[a.n - 1] <= i - 31)
            break;
    }
    buf_free(&a);
    buf_free(&e);
    memcpy(out, k, 32);
}

/**
 * Try a password of revisions 5 and 6 as that of the user, then of the owner.
 * @param c (Crypt*)
 * @param pw (Str)
 * @return (bool)
 */
static bool try_r6(Crypt* c, Str pw) {
    static const u8 zero[16] = {0};
    u8 h[32];
    pw = str_sub(pw, 0, 127);
    for (int owner = 0; owner < 2; owner++) {
        const u8* check = owner ? c->o : c->u;
        Str user        = owner ? bytes(c->u, 48) : (Str){"", 0};
        hash_r6(c->r, pw, check + 32, user, h);
        if (memcmp(h, check, 32))
            continue;
        hash_r6(c->r, pw, check + 40, user, h);
        aes(h, 32, zero, owner ? c->oe : c->ue, 32, c->key, false);
        return true;
    }
    return false;
}

/**
 * Try a password; true when it opens the file.
 * @param d (PdfFile*)
 * @param password (Str)
 * @return (bool)
 */
bool crypt_try(PdfFile* d, Str password) {
    Crypt* c = d->crypt;
    if (!c)
        return true;
    if (c->ready)
        return true;
    if (c->r >= 5)
        return c->ready = try_r6(c, password);
    u8 p[32];
    for (int owner = 0; owner < 2 && !c->ready; owner++) {
        if (owner)
            owner_to_user(c, password, p);
        else
            pad_password(password, p);
        key_from(c, p, c->key);
        c->ready = key_fits(c, c->key);
    }
    return c->ready;
}

/**
 * Copy a string of the encryption dictionary into a field of fixed size.
 * @param d (PdfFile*)
 * @param e (Obj)
 * @param key (const char*)
 * @param out (u8*)
 * @param n (size_t)
 * @return (void)
 */
static void copy_field(PdfFile* d, Obj e, const char* key, u8* out, size_t n) {
    Str s = obj_str(pdf_get(d, e, key));
    if (s.n)
        memcpy(out, s.p, MIN(s.n, n));
}

/**
 * Find the method of a crypt filter.
 * @param d (PdfFile*)
 * @param e (Obj)
 * @param name (Str)
 * @param nkey (int*)
 * @return (Method)
 */
static Method filter_method(PdfFile* d, Obj e, Str name, int* nkey) {
    if (!name.n || str_eq(name, S("Identity")))
        return METHOD_NONE;
    char z[128];
    snprintf(z, sizeof z, STR_FMT, STR_ARG(str_sub(name, 0, 100)));
    Obj f = pdf_get(d, pdf_get(d, e, "CF"), z), m = pdf_get(d, f, "CFM");
    int len = obj_int(pdf_get(d, f, "Length"), 0);
    if (obj_is(m, "AESV3"))
        return METHOD_AES256;
    if (obj_is(m, "AESV2")) {
        *nkey = 16;
        return METHOD_AES128;
    }
    if (!obj_is(m, "V2"))
        return METHOD_NONE;
    if (len >= 40)
        len /= 8;
    if (len >= 5 && len <= 16)
        *nkey = len;
    return METHOD_RC4;
}

/**
 * Read the encryption dictionary, if any.
 * @param d (PdfFile*)
 * @return (bool) false: a kind of encryption nobody here knows
 */
bool crypt_open(PdfFile* d) {
    Obj e = pdf_get(d, d->trailer, "Encrypt");
    if (e.kind != PO_DICT)
        return true;
    Crypt* c    = xcalloc(1, sizeof *c);
    d->crypt    = c;
    c->dict     = e;
    c->v        = obj_int(pdf_get(d, e, "V"), 0);
    c->r        = obj_int(pdf_get(d, e, "R"), 0);
    c->p        = (i32)(i64)obj_num(pdf_get(d, e, "P"), 0);
    c->nkey     = CLAMP(obj_int(pdf_get(d, e, "Length"), 40) / 8, 5, 16);
    Obj meta    = pdf_get(d, e, "EncryptMetadata");
    c->metadata = meta.kind != PO_BOOL || meta.b;
    c->id       = obj_str(pdf_at(d, pdf_get(d, d->trailer, "ID"), 0));
    copy_field(d, e, "O", c->o, 48);
    copy_field(d, e, "U", c->u, 48);
    copy_field(d, e, "OE", c->oe, 32);
    copy_field(d, e, "UE", c->ue, 32);
    if (c->v == 1)
        c->nkey = 5;
    c->strings = c->streams = METHOD_RC4;
    if (c->v >= 4) {
        c->nkey    = 16;
        c->strings = filter_method(d, e, obj_str(pdf_get(d, e, "StrF")), &c->nkey);
        c->streams = filter_method(d, e, obj_str(pdf_get(d, e, "StmF")), &c->nkey);
    }
    if (c->r >= 5)
        c->nkey = 32;

    for (u32 i = 0; i < d->nx; i++)
        d->x[i].obj = NULL;
    return obj_is(pdf_get(d, e, "Filter"), "Standard") && c->v >= 1 && c->v <= 5 && c->v != 3 &&
           c->r >= 2 && c->r <= 6;
}

/**
 * Tell whether strings and streams have to be decrypted and can be.
 * @param d (const PdfFile*)
 * @return (bool)
 */
bool crypt_ready(const PdfFile* d) { return d->crypt && d->crypt->ready; }

/**
 * Derive the key that the strings and streams of one object are encrypted with.
 * @param c (const Crypt*)
 * @param m (Method)
 * @param nkey (int) of the file key
 * @param num (u32)
 * @param gen (u32)
 * @param key (u8*) 32 bytes
 * @return (int) its length
 */
static int object_key(const Crypt* c, Method m, int nkey, u32 num, u32 gen, u8* key) {
    if (m == METHOD_AES256) {
        memcpy(key, c->key, 32);
        return 32;
    }
    u8 more[9] = {(u8)num, (u8)(num >> 8), (u8)(num >> 16), (u8)gen, (u8)(gen >> 8), 's', 'A', 'l',
                  'T'},
       h[16];
    Str parts[] = {bytes(c->key, (size_t)nkey), bytes(more, m == METHOD_AES128 ? 9 : 5)};
    digest(EVP_md5(), parts, 2, h);
    memcpy(key, h, 16);
    return MIN(nkey + 5, 16);
}

/**
 * Append a string or stream of a new object of generation 0, encrypted as the file is.
 * @param d (const PdfFile*) unlocked
 * @param num (u32)
 * @param stream (bool)
 * @param in (Str)
 * @param out (Buf*)
 * @return (bool) false when there are no random numbers
 */
bool crypt_seal(const PdfFile* d, u32 num, bool stream, Str in, Buf* out) {
    const Crypt* c = d->crypt;
    Method m       = stream ? c->streams : c->strings;
    if (m == METHOD_NONE) {
        buf_puts(out, in);
        return true;
    }
    u8 key[32], iv[16];
    int nkey = object_key(c, m, c->nkey, num, 0, key);
    if (m == METHOD_RC4) {
        size_t at = out->n;
        buf_puts(out, in);
        rc4(key, nkey, (u8*)out->p + at, in.n);
        return true;
    }
    if (RAND_bytes(iv, sizeof iv) != 1)
        return false;
    Buf full = {0};
    buf_puts(&full, in);
    int fill = 16 - (int)(in.n & 15);
    for (int i = 0; i < fill; i++)
        buf_putc(&full, (char)fill);
    buf_put(out, iv, 16);
    buf_reserve(out, full.n);
    aes(key, nkey, iv, (const u8*)full.p, full.n, (u8*)out->p + out->n, true);
    out->n += full.n;
    buf_free(&full);
    return true;
}

/**
 * Decrypt with the key of one object.
 * @param c (const Crypt*)
 * @param m (Method)
 * @param nkey (int)
 * @param num (u32)
 * @param gen (u32)
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void decrypt(const Crypt* c, Method m, int nkey, u32 num, u32 gen, Str in, Buf* out) {
    u8 key[32];
    if (m == METHOD_NONE) {
        buf_puts(out, in);
        return;
    }
    nkey = object_key(c, m, nkey, num, gen, key);
    if (m == METHOD_RC4) {
        size_t at = out->n;
        buf_puts(out, in);
        rc4(key, nkey, (u8*)out->p + at, in.n);
        return;
    }
    if (in.n < 32 || in.n > INT32_MAX)
        return;
    size_t n = (in.n - 16) & ~(size_t)15;
    buf_reserve(out, n);
    u8* o = (u8*)out->p + out->n;
    aes(key, nkey, (const u8*)in.p, (const u8*)in.p + 16, n, o, false);
    int fill = o[n - 1];
    out->n += fill >= 1 && fill <= 16 ? n - (size_t)fill : n;
}

/**
 * Append a string of an object, decrypted.
 * @param d (const PdfFile*)
 * @param num (u32)
 * @param gen (u32)
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
void crypt_string(const PdfFile* d, u32 num, u32 gen, Str in, Buf* out) {
    decrypt(d->crypt, d->crypt->strings, d->crypt->nkey, num, gen, in, out);
}

/**
 * Append the bytes of a stream, decrypted unless they never were encrypted.
 * @param d (PdfFile*)
 * @param s (const StreamObj*)
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
void crypt_stream(PdfFile* d, const StreamObj* s, Str in, Buf* out) {
    const Crypt* c = d->crypt;
    Obj type       = obj_raw(*s->dict, "Type");
    bool clear     = s->plain || obj_is(type, "XRef") || (!c->metadata && obj_is(type, "Metadata"));
    Method m       = clear ? METHOD_NONE : c->streams;
    int nkey       = c->nkey;

    Obj f = pdf_get(d, *s->dict, "Filter"), parms = pdf_get(d, *s->dict, "DecodeParms");
    if (f.kind == PO_ARRAY)
        f = pdf_at(d, f, 0);
    if (parms.kind == PO_ARRAY)
        parms = pdf_at(d, parms, 0);
    if (!clear && obj_is(f, "Crypt"))
        m = filter_method(d, c->dict, obj_str(pdf_get(d, parms, "Name")), &nkey);
    decrypt(c, m, nkey, s->num, s->gen, in, out);
}
