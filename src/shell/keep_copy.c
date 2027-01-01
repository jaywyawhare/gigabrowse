#include "keep_copy.h"
#include "keep_index.h"
#include "image.h"
#include "os.h"
#include "pack.h"
#include "spaces.h"
#include <errno.h>
#include <stdio.h>

#define PLAIN "GBKEEP1\n"
#define SEALED "GBKEEPS\n"
#define ENDING ".copy"

enum { MARK = 8, SUM = 8, UNPACKED_MOST = 4 << 20 };

/**
 * Return the path of a copy.
 * @param k (const Keeps*)
 * @param file (u64)
 * @return (char*) the caller frees it
 */
char* keep_copy_path(const Keeps* k, u64 file) {
    char name[40];
    snprintf(name, sizeof name, "%016llx" ENDING, (unsigned long long)file);
    return keeps_path(k, name);
}

/**
 * Write or read the fields.
 * @param p (Pack*)
 * @param url (Str*)
 * @param c (KeepCopy*)
 * @return (void)
 */
static void pack_copy(Pack* p, Str* url, KeepCopy* c) {
    pack_text(p, url);
    pack_text(p, &c->title);
    pack_text(p, &c->byline);
    pack_text(p, &c->date);
    PACK_FLAG(p, c->article);
    PACK_FLAG(p, c->cut);
    pack_text(p, &c->text);
    pack_bytes(p, &c->picture);
    if (p->out ? c->space : p->in.n)
        pack_raw(p, &c->space, sizeof c->space);
}

/**
 * Write a copy as the bytes of its file.
 * @param k (const Keeps*)
 * @param x (const Keep*)
 * @param c (const KeepCopy*)
 * @param out (Buf*)
 * @return (bool) false when it has to be sealed and cannot be
 */
static bool encode(const Keeps* k, const Keep* x, const KeepCopy* c, Buf* out) {
    Buf plain = {0}, small = {0};
    KeepCopy w = *c;
    Str url    = str_c(x->url);
    w.space    = x->space;
    w.cut |= c->text.n > KEEP_TEXT_MOST;
    w.text = str_cut(c->text, KEEP_TEXT_MOST);
    if (w.picture.n > KEEP_PIC_MOST)
        w.picture = S("");
    pack_copy(&(Pack){.out = &plain}, &url, &w);
    deflate_raw(buf_str(&plain), &small);
    bool ok = true;
    if (x->space) {
        buf_puts(out, S(SEALED));
        ok = session_seal(k->dir, buf_str(&small), out);
    } else {
        buf_printf(out, PLAIN "%08x", (unsigned)(u32)stable_hash(buf_str(&small)));
        buf_puts(out, buf_str(&small));
    }
    buf_free(&plain);
    buf_free(&small);
    return ok;
}

/**
 * Read the bytes of a file.
 * @param dir (const char*) of the profile, whose key opens a sealed one; NULL: only plain ones
 * @param in (Str)
 * @param url (Str*)
 * @param out (KeepCopy*) empty; to be freed in any case
 * @return (bool)
 */
static bool decode(const char* dir, Str in, Str* url, KeepCopy* out) {
    Buf small = {0}, plain = {0};
    bool ok = false;
    if (dir && str_starts(in, S(SEALED)))
        ok = session_unseal(dir, str_sub(in, MARK, in.n), &small);
    else if (str_starts(in, S(PLAIN)) && in.n > MARK + SUM) {
        char sum[SUM + 1];
        const Str body = str_sub(in, MARK + SUM, in.n);
        snprintf(sum, sizeof sum, "%08x", (unsigned)(u32)stable_hash(body));
        ok = !memcmp(in.p + MARK, sum, SUM);
        buf_puts(&small, body);
    }
    if (ok && inflate_raw(buf_str(&small), &plain, UNPACKED_MOST)) {
        Pack p = {.in = buf_str(&plain), .mem = &out->mem};
        pack_copy(&p, url, out);
        if (str_starts(in, S(SEALED)) && !out->space)
            out->space = KEEP_SOME_LOCK;
        ok = !p.bad;
    } else
        ok = false;
    buf_free(&small);
    buf_free(&plain);
    return ok;
}

/**
 * Write a copy and the line about it.
 * @param k (Keeps*)
 * @param x (Keep*) of its table
 * @param c (const KeepCopy*)
 * @return (bool) false: there is none, or still the one before
 */
bool keep_copy_write(Keeps* k, Keep* x, const KeepCopy* c) {
    Buf b = {0};
    if (!k->dir || (!x->file && !keeps_put(k, x)))
        return false;
    char* path = keep_copy_path(k, x->file);
    bool ok    = encode(k, x, c, &b) && file_replace(path, buf_str(&b), true);
    if (ok) {
        x->copied = MAX(floor(wall_ms()), x->copied + 1);
        x->bytes  = (u32)b.n;
        index_put(k, x, c);
        ok = keeps_put(k, x);
    } else
        LOGW("keeps", "a copy could not be saved: %s", strerror(errno));
    free(path);
    buf_free(&b);
    return ok;
}

/**
 * Read a copy that is not sealed.
 * @param path (const char*)
 * @param out (KeepCopy*) written over; keep_copy_free
 * @return (bool)
 */
bool keep_copy_load(const char* path, KeepCopy* out) {
    Buf b   = {0};
    Str url = {0};
    *out    = (KeepCopy){0};
    bool ok = file_read(path, &b) && decode(NULL, buf_str(&b), &url, out);
    buf_free(&b);
    return ok;
}

/**
 * Read the copy of a page.
 * @param k (const Keeps*)
 * @param x (const Keep*)
 * @param out (KeepCopy*) written over; keep_copy_free
 * @return (bool)
 */
bool keep_copy_read(const Keeps* k, const Keep* x, KeepCopy* out) {
    Buf b   = {0};
    Str url = {0};
    *out    = (KeepCopy){0};
    if (!k->dir || !x->copied)
        return false;
    char* path    = keep_copy_path(k, x->file);
    const bool ok = file_read(path, &b) && decode(k->dir, buf_str(&b), &url, out);
    if (!ok)
        keep_copy_free(out);
    buf_free(&b);
    free(path);
    return ok;
}

/**
 * Free what a copy was read into.
 * @param c (KeepCopy*)
 * @return (void)
 */
void keep_copy_free(KeepCopy* c) {
    arena_free(&c->mem);
    *c = (KeepCopy){0};
}

/**
 * Delete the copy of a page.
 * @param k (const Keeps*)
 * @param x (Keep*)
 * @return (void)
 */
void keep_copy_drop(const Keeps* k, Keep* x) {
    if (k->dir && x->file) {
        char* path = keep_copy_path(k, x->file);
        os_remove(path);
        free(path);
    }
    x->copied = 0;
    x->bytes  = 0;
}

/**
 * Take up copies that the list does not name, because it was damaged or is gone.
 * @param k (Keeps*)
 * @return (void)
 */
void keep_copies_found(Keeps* k) {
    char* folder = keeps_path(k, "");
    OsDir* d     = os_dir_open(folder);
    bool news    = false;
    for (const char* name; (name = os_dir_next(d));) {
        char* end;
        const u64 file = strtoull(name, &end, 16);
        if (!file || strcmp(end, ENDING))
            continue;
        Buf b      = {0};
        Str url    = {0};
        KeepCopy c = {0};
        char* path = keep_copy_path(k, file);
        OsStat st  = {0};
        if (os_stat(path, &st) && file_read(path, &b) && decode(k->dir, buf_str(&b), &url, &c) &&
            url.n && !keeps_find(k, url)) {
            Keep* x   = keeps_get(k, url);
            x->file   = file;
            x->copied = x->when = floor(st.mtime * 1000);
            x->bytes            = (u32)st.size;
            x->kind             = c.article ? KEEP_ARTICLE : KEEP_PAGE;
            x->space            = c.space;
            x->doubt            = true;
            news                = true;
        }
        keep_copy_free(&c);
        buf_free(&b);
        free(path);
    }
    os_dir_close(d);
    free(folder);
    if (news)
        keeps_write(k);
}

/**
 * Return how much room all copies take.
 * @param k (const Keeps*)
 * @param n (size_t*) gets their number
 * @return (u64) bytes
 */
u64 keep_copies_size(const Keeps* k, size_t* n) {
    u64 all = 0;
    *n      = 0;
    for (size_t i = 0; i < k->all.n; i++) {
        *n += k->all.p[i]->copied > 0;
        all += k->all.p[i]->bytes;
    }
    return all;
}

/**
 * Delete all copies.
 * @param k (Keeps*)
 * @return (void)
 */
void keep_copies_delete(Keeps* k) {
    for (size_t i = 0; i < k->all.n; i++)
        keep_copy_drop(k, k->all.p[i]);
    index_drop(k);
    k->gen++;
    keeps_write(k);
}
