#include "idb.h"
#include "os.h"
#include <openssl/sha.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static VEC(Db*) dbs;

enum { ID_BYTES = 16 };

static Map kept;
static u64 last_id;
static const WebDbFiles* away;

/**
 * Take the lock that guards all databases; no JS may run and no JS value be made under it.
 * @return (void)
 */
void idb_lock(void) { pthread_mutex_lock(&mu); }

/**
 * Release the lock of idb_lock().
 * @return (void)
 */
void idb_unlock(void) { pthread_mutex_unlock(&mu); }

/**
 * Return a new id for a request, connection or transaction; call with the lock held.
 * @return (u64)
 */
u64 idb_id(void) { return ++last_id; }

/**
 * Copy s into a NUL-terminated string that the caller frees.
 * @param s (Str)
 * @return (Str)
 */
static Str copy(Str s) { return str_n(str_dupz(s), s.n); }

enum { CHUNK = 256 };

/**
 * Turn a position past the end of a chunk into the start of the next one.
 * @param t (const Tree*)
 * @param p (Pos)
 * @return (Pos)
 */
static Pos norm(const Tree* t, Pos p) {
    if (p.c < t->c.n && p.i >= t->c.p[p.c]->n) {
        p.c++;
        p.i = 0;
    }
    return p;
}

/**
 * Find the first entry with a key at or after key, by binary search.
 * @param t (const Tree*)
 * @param key (Str)
 * @return (Pos)
 */
Pos tree_seek(const Tree* t, Str key) {
    size_t lo = 0, hi = t->c.n;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (str_cmp(ent_key(t->c.p[m]->e[0]), key) <= 0)
            lo = m + 1;
        else
            hi = m;
    }
    if (!lo)
        return (Pos){0, 0};
    const Chunk* c = t->c.p[lo - 1];
    u32 a = 0, b = c->n;
    while (a < b) {
        u32 m = (a + b) / 2;
        if (str_cmp(ent_key(c->e[m]), key) < 0)
            a = m + 1;
        else
            b = m;
    }
    return norm(t, (Pos){lo - 1, a});
}

/**
 * Return the entry at p, or NULL past the end.
 * @param t (const Tree*)
 * @param p (Pos)
 * @return (Ent*)
 */
Ent* tree_at(const Tree* t, Pos p) {
    return p.c < t->c.n && p.i < t->c.p[p.c]->n ? t->c.p[p.c]->e[p.i] : NULL;
}

/**
 * Return the position after p.
 * @param t (const Tree*)
 * @param p (Pos)
 * @return (Pos)
 */
Pos tree_next(const Tree* t, Pos p) {
    p.i++;
    return norm(t, p);
}

/**
 * Move p one entry back; false at the start.
 * @param t (const Tree*)
 * @param p (Pos*)
 * @return (bool)
 */
bool tree_prev(const Tree* t, Pos* p) {
    if (p->i) {
        p->i--;
        return true;
    }
    if (!p->c)
        return false;
    p->c--;
    p->i = t->c.p[p->c]->n - 1;
    return true;
}

/**
 * Return the entry with exactly this key, or NULL.
 * @param t (const Tree*)
 * @param key (Str)
 * @return (Ent*)
 */
Ent* tree_get(const Tree* t, Str key) {
    Ent* e = tree_at(t, tree_seek(t, key));
    return e && str_eq(ent_key(e), key) ? e : NULL;
}

/**
 * Allocate an entry with copies of key and value; split is the length of the index key.
 * @param key (Str)
 * @param split (u32)
 * @param val (Str)
 * @return (Ent*)
 */
static Ent* ent_new(Str key, u32 split, Str val) {
    Ent* e   = xmalloc(sizeof *e + key.n + val.n);
    e->kn    = (u32)key.n;
    e->vn    = (u32)val.n;
    e->split = split;
    if (key.n)
        memcpy(e->b, key.p, key.n);
    if (val.n)
        memcpy(e->b + key.n, val.p, val.n);
    return e;
}

/**
 * Return the bytes an entry takes, which count towards the quota.
 * @param e (const Ent*)
 * @return (u64)
 */
static u64 weight(const Ent* e) { return sizeof *e + e->kn + e->vn; }

/**
 * Insert e, which the tree then owns; returns the entry it replaced, for the caller to free.
 * @param t (Tree*)
 * @param e (Ent*)
 * @return (Ent*)
 */
static Ent* tree_put(Tree* t, Ent* e) {
    Str key  = ent_key(e);
    Pos p    = tree_seek(t, key);
    Ent* old = tree_at(t, p);
    t->bytes += weight(e);
    if (old && str_eq(ent_key(old), key)) {
        t->c.p[p.c]->e[p.i] = e;
        t->bytes -= weight(old);
        return old;
    }
    t->count++;
    if (p.i == 0 && p.c) {
        p.c--;
        p.i = t->c.p[p.c]->n;
    }
    if (!t->c.n) {
        Chunk* n = xmalloc(sizeof *n);
        n->n     = 0;
        vec_push(&t->c, n);
    }
    Chunk* c = t->c.p[p.c];
    if (c->n == CHUNK) {
        Chunk* n = xmalloc(sizeof *n);
        u32 keep = p.c == t->c.n - 1 && p.i == CHUNK ? CHUNK : CHUNK / 2;
        n->n     = CHUNK - keep;
        memcpy(n->e, c->e + keep, n->n * sizeof *n->e);
        c->n = keep;
        vec_insert(&t->c, p.c + 1, n);
        if (p.i > keep || keep == CHUNK) {
            p.i -= keep;
            c = n;
        }
    }
    memmove(c->e + p.i + 1, c->e + p.i, (c->n - p.i) * sizeof *c->e);
    c->e[p.i] = e;
    c->n++;
    return NULL;
}

/**
 * Take out the entry with this key and return it, for the caller to free; NULL if missing.
 * @param t (Tree*)
 * @param key (Str)
 * @return (Ent*)
 */
static Ent* tree_take(Tree* t, Str key) {
    Pos p  = tree_seek(t, key);
    Ent* e = tree_at(t, p);
    if (!e || !str_eq(ent_key(e), key))
        return NULL;
    Chunk* c = t->c.p[p.c];
    memmove(c->e + p.i, c->e + p.i + 1, (c->n - p.i - 1) * sizeof *c->e);
    if (!--c->n) {
        free(c);
        vec_remove(&t->c, p.c);
    }
    t->count--;
    t->bytes -= weight(e);
    return e;
}

/**
 * Free all entries of a tree.
 * @param t (Tree*)
 * @return (void)
 */
static void tree_clear(Tree* t) {
    for (size_t i = 0; i < t->c.n; i++) {
        for (u32 k = 0; k < t->c.p[i]->n; k++)
            free(t->c.p[i]->e[k]);
        free(t->c.p[i]);
    }
    vec_free(&t->c);
    t->count = t->bytes = 0;
}

/**
 * Free the strings of a key path.
 * @param k (KeyPath*)
 * @return (void)
 */
static void kp_free(KeyPath* k) {
    for (size_t i = 0; i < k->p.n; i++)
        free((char*)k->p.p[i].p);
    vec_free(&k->p);
}

/**
 * Drop a reference to an index, from any thread; the last one frees it.
 * @param ix (Index*)
 * @return (void)
 */
void idb_index_unref(Index* ix) {
    if (atomic_fetch_sub(&ix->refs, 1) != 1)
        return;
    tree_clear(&ix->t);
    tree_clear(&ix->rev);
    kp_free(&ix->kp);
    free((char*)ix->name.p);
    free(ix);
}

/**
 * Drop a reference to an object store, from any thread; the last one frees it.
 * @param s (Store*)
 * @return (void)
 */
void idb_store_unref(Store* s) {
    if (atomic_fetch_sub(&s->refs, 1) != 1)
        return;
    for (size_t i = 0; i < s->ix.n; i++)
        idb_index_unref(s->ix.p[i]);
    vec_free(&s->ix);
    tree_clear(&s->t);
    kp_free(&s->kp);
    free((char*)s->name.p);
    free(s);
}

/**
 * Return the object store with this name, or NULL.
 * @param db (Db*)
 * @param name (Str)
 * @return (Store*)
 */
Store* idb_store_find(Db* db, Str name) {
    for (size_t i = 0; i < db->stores.n; i++)
        if (str_eq(db->stores.p[i]->name, name))
            return db->stores.p[i];
    return NULL;
}

/**
 * Return the index with this name, or NULL.
 * @param s (Store*)
 * @param name (Str)
 * @return (Index*)
 */
Index* idb_index_find(Store* s, Str name) {
    for (size_t i = 0; i < s->ix.n; i++)
        if (str_eq(s->ix.p[i]->name, name))
            return s->ix.p[i];
    return NULL;
}

/**
 * Drop the database's references to all its stores.
 * @param db (Db*)
 * @return (void)
 */
static void drop_stores(Db* db) {
    for (size_t i = 0; i < db->stores.n; i++)
        idb_store_unref(db->stores.p[i]);
    vec_free(&db->stores);
}

static const char MAGIC[] = "CBIDB01\n";

/**
 * Return the CRC-32 (IEEE) of s; call with the lock held.
 * @param s (Str)
 * @return (u32)
 */
static u32 crc(Str s) {
    static u32 tab[256];
    if (!tab[1])
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
            tab[i] = c;
        }
    u32 c = ~0u;
    for (size_t i = 0; i < s.n; i++)
        c = tab[(c ^ (u8)s.p[i]) & 255] ^ c >> 8;
    return ~c;
}

/**
 * Write a 32-bit number.
 * @param b (Buf*)
 * @param v (u32)
 * @return (void)
 */
static void p32(Buf* b, u32 v) { buf_put(b, &v, 4); }

/**
 * Write a 64-bit number.
 * @param b (Buf*)
 * @param v (u64)
 * @return (void)
 */
static void p64(Buf* b, u64 v) { buf_put(b, &v, 8); }

/**
 * Write a string with its length before it.
 * @param b (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void pstr(Buf* b, Str s) {
    p32(b, (u32)s.n);
    buf_puts(b, s);
}

/**
 * Write a key path.
 * @param b (Buf*)
 * @param k (const KeyPath*)
 * @return (void)
 */
static void pkp(Buf* b, const KeyPath* k) {
    buf_putc(b, (char)(k->set | k->array << 1));
    p32(b, (u32)k->p.n);
    for (size_t i = 0; i < k->p.n; i++)
        pstr(b, k->p.p[i]);
}

typedef struct In {
    Str s;
    bool bad;
} In;

/**
 * Read n bytes; past the end the input turns bad and out is zeros.
 * @param r (In*)
 * @param out (void*)
 * @param n (size_t)
 * @return (void)
 */
static void take(In* r, void* out, size_t n) {
    if (r->s.n < n) {
        r->bad = true;
        memset(out, 0, n);
        r->s.n = 0;
        return;
    }
    memcpy(out, r->s.p, n);
    r->s = str_sub(r->s, n, r->s.n);
}

/**
 * Read a 32-bit number.
 * @param r (In*)
 * @return (u32)
 */
static u32 g32(In* r) {
    u32 v;
    take(r, &v, 4);
    return v;
}

/**
 * Read a 64-bit number.
 * @param r (In*)
 * @return (u64)
 */
static u64 g64(In* r) {
    u64 v;
    take(r, &v, 8);
    return v;
}

/**
 * Read a byte.
 * @param r (In*)
 * @return (u8)
 */
static u8 g8(In* r) {
    u8 v;
    take(r, &v, 1);
    return v;
}

/**
 * Read n bytes as a string borrowed from the input; "" and bad past the end.
 * @param r (In*)
 * @param n (u32)
 * @return (Str)
 */
static Str gbytes(In* r, u32 n) {
    if (n > r->s.n) {
        r->bad = true;
        return S("");
    }
    Str v = str_sub(r->s, 0, n);
    r->s  = str_sub(r->s, n, r->s.n);
    return v;
}

/**
 * Read a string written by pstr(), borrowed from the input.
 * @param r (In*)
 * @return (Str)
 */
static Str gstr(In* r) { return gbytes(r, g32(r)); }

/**
 * Read a key path into k, with copies of its strings.
 * @param r (In*)
 * @param k (KeyPath*)
 * @return (void)
 */
static void gkp(In* r, KeyPath* k) {
    u8 f     = g8(r);
    k->set   = f & 1;
    k->array = f >> 1 & 1;
    u32 n    = g32(r);
    for (u32 i = 0; i < n && !r->bad; i++)
        vec_push(&k->p, copy(gstr(r)));
    if (k->set && !k->p.n)
        r->bad = true;
}

/**
 * Write the schema record: names, version, stores and indexes.
 * @param db (const Db*)
 * @param b (Buf*)
 * @return (void)
 */
static void schema_out(const Db* db, Buf* b) {
    buf_putc(b, 'S');
    pstr(b, db->origin);
    pstr(b, db->name);
    p64(b, db->version);
    p32(b, db->next_tree);
    p32(b, (u32)db->stores.n);
    for (size_t i = 0; i < db->stores.n; i++) {
        const Store* s = db->stores.p[i];
        p32(b, s->t.id);
        pstr(b, s->name);
        pkp(b, &s->kp);
        buf_putc(b, s->autoinc);
        buf_put(b, &s->gen, 8);
        p32(b, (u32)s->ix.n);
        for (size_t k = 0; k < s->ix.n; k++) {
            const Index* x = s->ix.p[k];
            p32(b, x->t.id);
            pstr(b, x->name);
            pkp(b, &x->kp);
            buf_putc(b, (char)(x->unique | x->multi << 1));
        }
    }
}

/**
 * Read the start of a schema record; false when it is none.
 * @param r (In*)
 * @param origin (Str*)
 * @param name (Str*)
 * @param version (u64*)
 * @return (bool)
 */
static bool schema_head(In* r, Str* origin, Str* name, u64* version) {
    if (g8(r) != 'S')
        r->bad = true;
    *origin  = gstr(r);
    *name    = gstr(r);
    *version = g64(r);
    return !r->bad;
}

/**
 * Read a schema record into an empty database; false when damaged or of another database.
 * @param db (Db*)
 * @param r (In*)
 * @return (bool)
 */
static bool schema_in(Db* db, In* r) {
    Str o, n;
    if (!schema_head(r, &o, &n, &db->version) || !str_eq(o, db->origin) || !str_eq(n, db->name))
        return false;
    db->next_tree = g32(r);
    u32 ns        = g32(r);
    for (u32 i = 0; i < ns && !r->bad; i++) {
        Store* s = xcalloc(1, sizeof *s);
        s->refs  = 1;
        vec_push(&db->stores, s);
        s->t.id = g32(r);
        s->name = copy(gstr(r));
        gkp(r, &s->kp);
        s->autoinc = g8(r);
        take(r, &s->gen, 8);
        u32 nx = g32(r);
        for (u32 k = 0; k < nx && !r->bad; k++) {
            Index* x = xcalloc(1, sizeof *x);
            x->refs  = 1;
            x->ready = true;
            vec_push(&s->ix, x);
            x->t.id = g32(r);
            x->name = copy(gstr(r));
            gkp(r, &x->kp);
            u8 f      = g8(r);
            x->unique = f & 1;
            x->multi  = f >> 1 & 1;
        }
    }
    return !r->bad;
}

/**
 * Find the tree with this id, and the store and index (NULL for the store itself) it is in.
 * @param db (Db*)
 * @param id (u32)
 * @param st (Store**)
 * @param ix (Index**)
 * @return (Tree*)
 */
static Tree* tree_by_id(Db* db, u32 id, Store** st, Index** ix) {
    for (size_t i = 0; i < db->stores.n; i++) {
        *st = db->stores.p[i];
        *ix = NULL;
        if ((*st)->t.id == id)
            return &(*st)->t;
        for (size_t k = 0; k < (*st)->ix.n; k++)
            if ((*st)->ix.p[k]->t.id == id) {
                *ix = (*st)->ix.p[k];
                return &(*ix)->t;
            }
    }
    return NULL;
}

/**
 * Build the key of an index's reverse tree: primary key, then index key.
 * @param key (Str)
 * @param split (u32)
 * @param out (Buf*)
 * @return (void)
 */
static void rev_key(Str key, u32 split, Buf* out) {
    out->n = 0;
    buf_puts(out, str_sub(key, split, key.n));
    buf_puts(out, str_sub(key, 0, split));
}

/**
 * Apply a transaction record: puts, deletes and key generator values.
 * @param db (Db*)
 * @param r (In*)
 * @return (void)
 */
static void entries_in(Db* db, In* r) {
    Buf rk = {0};
    while (r->s.n && !r->bad) {
        u8 op = g8(r);
        Store* s;
        Index* ix;
        Tree* t = tree_by_id(db, g32(r), &s, &ix);
        if (op == 'G') {
            f64 g;
            take(r, &g, 8);
            if (t && !r->bad)
                s->gen = g;
            continue;
        }
        u32 split = g32(r);
        Str key = gstr(r), val = op == 'P' ? gstr(r) : S("");
        if (r->bad || !t || split > key.n)
            continue;
        free(op == 'P' ? tree_put(t, ent_new(key, split, val)) : tree_take(t, key));
        if (!ix)
            continue;
        rev_key(key, split, &rk);
        free(op == 'P' ? tree_put(&ix->rev, ent_new(buf_str(&rk), (u32)(key.n - split), S("")))
                       : tree_take(&ix->rev, buf_str(&rk)));
    }
    buf_free(&rk);
}

/**
 * Append the hash of a string, for the name of a file.
 * @param s (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void put_hash(Str s, Buf* out) {
    u8 h[SHA256_DIGEST_LENGTH];
    SHA256((const u8*)(s.n ? s.p : ""), s.n, h);
    for (int i = 0; i < ID_BYTES; i++)
        buf_printf(out, "%02x", h[i]);
}

/**
 * Write the path of a database file from hashes of its origin and its name.
 * @param dir (Str) of the profile
 * @param origin (Str)
 * @param id (Str) the hash of the name
 * @param path (Buf*) gets a NUL at its end
 * @return (bool) false: that is no hash
 */
bool web_idb_path(Str dir, Str origin, Str id, Buf* path) {
    for (size_t i = 0; i < id.n; i++)
        if (!strchr("0123456789abcdef", id.p[i]) || !id.p[i])
            return false;
    if (id.n != 2 * ID_BYTES)
        return false;
    buf_printf(path, STR_FMT "/idb/", STR_ARG(dir));
    put_hash(origin, path);
    buf_printf(path, "-" STR_FMT ".db", STR_ARG(id));
    buf_putc(path, 0);
    return true;
}

/**
 * Set the file path of a database from hashes of origin and name; none without a profile.
 * @param db (Db*)
 * @return (void)
 */
static void db_path(Db* db) {
    Buf b = {0}, id = {0};
    if ((!db->dir.n && !away) || db->path.p)
        return;
    put_hash(db->name, &id);
    if (away)
        buf_puts(&b, buf_str(&id));
    else
        web_idb_path(db->dir, db->origin, buf_str(&id), &b);
    db->path = copy(str_sub(buf_str(&b), 0, away ? b.n : b.n - 1));
    buf_free(&b);
    buf_free(&id);
}

/**
 * Append a file to out until it holds about max bytes; false when it cannot be opened.
 * @param path (const char*)
 * @param max (size_t)
 * @param out (Buf*)
 * @return (bool)
 */
static bool slurp(const char* path, size_t max, Buf* out) {
    int fd = os_open(path, OS_READ);
    if (fd < 0)
        return false;
    char tmp[65536];
    for (ptrdiff_t n; out->n < max && (n = os_read(fd, tmp, sizeof tmp)) > 0;)
        buf_put(out, tmp, (size_t)n);
    os_close(fd);
    return true;
}

/**
 * The next record: false at the end, or where the file is damaged.
 * @param f (Str*)
 * @param payload (Str*)
 * @return (bool)
 */
static bool record(Str* f, Str* payload) {
    u32 n, c;
    if (f->n < 8)
        return false;
    memcpy(&n, f->p, 4);
    memcpy(&c, f->p + 4, 4);
    if (n > f->n - 8)
        return false;
    *payload = str_sub(*f, 8, 8 + (size_t)n);
    if (crc(*payload) != c)
        return false;
    *f = str_sub(*f, 8 + (size_t)n, f->n);
    return true;
}

/**
 * Add up the bytes of all entries, for the quota; call with the lock held.
 * @param db (Db*)
 * @return (void)
 */
void idb_count_bytes(Db* db) {
    db->bytes = 0;
    for (size_t i = 0; i < db->stores.n; i++) {
        db->bytes += db->stores.p[i]->t.bytes;
        for (size_t k = 0; k < db->stores.p[i]->ix.n; k++)
            db->bytes += db->stores.p[i]->ix.p[k]->t.bytes;
    }
}

/**
 * Append the key in `kept` for a host.
 * @param dir (Str)
 * @param host (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void kept_key(Str dir, Str host, Buf* out) {
    buf_printf(out, STR_FMT "\n" STR_FMT, STR_ARG(dir), STR_ARG(host));
}

/**
 * Tell whether what a storage key has may be in files: the user has been to its site, or it is no
 * website's.
 * @param dir (Str) of the profile
 * @param origin (Str) the storage key
 * @return (bool)
 */
static bool site_kept(Str dir, Str origin) {
    Buf host = {0}, key = {0};
    net_keep_host(origin, &host);
    kept_key(dir, buf_str(&host), &key);
    bool ok = !host.n || map_has(&kept, buf_str(&key));
    buf_free(&host);
    buf_free(&key);
    return ok;
}

/**
 * The same for others than databases.
 * @param dir (Str) of the profile
 * @param origin (Str) the storage key
 * @return (bool)
 */
bool web_idb_may_keep(Str dir, Str origin) {
    idb_lock();
    bool ok = site_kept(dir, origin);
    idb_unlock();
    return ok;
}

/**
 * Tell whether a database may have a file.
 * @param db (const Db*)
 * @return (bool)
 */
static bool may_keep(const Db* db) { return away || site_kept(db->dir, db->origin); }

/**
 * Read a database from its file, once; a missing or damaged one does not exist.
 * @param db (Db*)
 * @return (void)
 */
static void load(Db* db) {
    if (db->loaded)
        return;
    db->loaded = true;
    db_path(db);
    Buf b = {0};
    if (!db->path.p ||
        !(away ? away->read(db->origin, db->path, &b) : slurp(db->path.p, SIZE_MAX, &b))) {
        db->held = db->path.p && !may_keep(db);
        buf_free(&b);
        return;
    }
    Str f        = buf_str(&b), rec;
    size_t total = f.n;
    if (f.n > 8 && !memcmp(f.p, MAGIC, 8)) {
        f    = str_sub(f, 8, f.n);
        In r = {.bad = true};
        if (record(&f, &rec)) {
            r          = (In){rec, false};
            db->exists = schema_in(db, &r);
        }
        while (db->exists && record(&f, &rec)) {
            r = (In){rec, false};
            if (g8(&r) == 'T')
                entries_in(db, &r);
        }
    }
    if (!db->exists) {
        drop_stores(db);
        db->version   = 0;
        db->next_tree = 0;
    }
    db->file_size = total - f.n;
    idb_count_bytes(db);
    buf_free(&b);
}

typedef struct Sink {
    FILE* f;
    Buf mem;
    u64 n;
} Sink;

/**
 * Write bytes.
 * @param o (Sink*)
 * @param p (const void*)
 * @param n (size_t)
 * @return (bool)
 */
static bool put_bytes(Sink* o, const void* p, size_t n) {
    o->n += n;
    if (o->f)
        return fwrite(p, 1, n, o->f) == n;
    buf_put(&o->mem, p, n);
    return true;
}

/**
 * Write a record: its size, its checksum and its bytes.
 * @param o (Sink*)
 * @param s (Str)
 * @return (bool)
 */
static bool put_record(Sink* o, Str s) {
    u32 h[2] = {(u32)s.n, crc(s)};
    return s.n < UINT32_MAX && put_bytes(o, h, 8) && put_bytes(o, s.p, s.n);
}

/**
 * Append the put of an entry to a transaction record.
 * @param b (Buf*)
 * @param t (const Tree*)
 * @param e (const Ent*)
 * @return (void)
 */
static void put_op(Buf* b, const Tree* t, const Ent* e) {
    buf_putc(b, 'P');
    p32(b, t->id);
    p32(b, e->split);
    pstr(b, ent_key(e));
    pstr(b, ent_val(e));
}

/**
 * Open the file that is to take the place of the one of a database.
 * @param db (const Db*)
 * @param path (Buf*) gets its path, with a NUL
 * @return (FILE*) or NULL
 */
static FILE* new_file(const Db* db, Buf* path) {
    buf_printf(path, STR_FMT "/idb", STR_ARG(db->dir));
    buf_putc(path, 0);
    os_make_dir(path->p);
    path->n = 0;
    buf_printf(path, STR_FMT ".new", STR_ARG(db->path));
    buf_putc(path, 0);
    return fopen(path->p, "wb");
}

/**
 * Put what was written in the place of the file of a database.
 * @param db (const Db*)
 * @param path (const char*) of the new file
 * @param bytes (Str) what is in it, when files are kept elsewhere
 * @param ok (bool) false: it is of no use
 * @return (bool)
 */
static bool replace_file(const Db* db, const char* path, Str bytes, bool ok) {
    if (away) {
        if (ok)
            away->write(db->origin, db->path, 0, bytes);
        return ok;
    }
    if (ok && os_rename(path, db->path.p))
        return true;
    os_remove(path);
    return false;
}

/**
 * Write the whole database to a new file and rename it over the old one; false when it failed.
 * @param db (Db*)
 * @return (bool)
 */
static bool snapshot(Db* db) {
    if (!db->path.p)
        return true;
    Buf b = {0}, tmp = {0};
    Sink to = {.f = away ? NULL : new_file(db, &tmp)};
    bool ok = (away || to.f) && put_bytes(&to, MAGIC, 8);
    if (ok) {
        schema_out(db, &b);
        ok = put_record(&to, buf_str(&b));
    }
    b.n = 0;
    for (size_t i = 0; ok && i < db->stores.n; i++) {
        Store* s = db->stores.p[i];
        for (size_t k = 0; ok && k <= s->ix.n; k++) {
            const Tree* t = k ? &s->ix.p[k - 1]->t : &s->t;
            for (size_t c = 0; ok && c < t->c.n; c++)
                for (u32 j = 0; ok && j < t->c.p[c]->n; j++) {
                    if (!b.n)
                        buf_putc(&b, 'T');
                    put_op(&b, t, t->c.p[c]->e[j]);
                    if (b.n > 1u << 20) {
                        ok  = put_record(&to, buf_str(&b));
                        b.n = 0;
                    }
                }
        }
    }
    if (ok && b.n)
        ok = put_record(&to, buf_str(&b));
    if (to.f && fclose(to.f))
        ok = false;
    ok = replace_file(db, tmp.p, buf_str(&to.mem), ok);
    if (ok)
        db->file_size = to.n;
    buf_free(&to.mem);
    buf_free(&b);
    buf_free(&tmp);
    return ok;
}

enum {
    U_ENT,
    U_GEN,
    U_NEW_STORE,
    U_DROP_STORE,
    U_NAME_STORE,
    U_NEW_INDEX,
    U_DROP_INDEX,
    U_NAME_INDEX
};

/**
 * Tell whether no other transaction than t has written; a snapshot would hold what it has not
 * committed.
 * @param db (const Db*)
 * @param t (const Tx*) or NULL
 * @return (bool)
 */
static bool is_alone(const Db* db, const Tx* t) {
    for (size_t i = 0; i < db->txs.n; i++)
        if (db->txs.p[i] != t && db->txs.p[i]->started && db->txs.p[i]->mode != TX_RO)
            return false;
    return true;
}

/**
 * Put a record at the end of the file of a database.
 * @param db (const Db*)
 * @param s (Str)
 * @return (bool) false when that failed
 */
static bool append(const Db* db, Str s) {
    Sink to = {.f = away ? NULL : fopen(db->path.p, "r+b")};
    bool ok = away || (to.f && !fseek(to.f, (long)db->file_size, SEEK_SET));
    ok      = ok && put_record(&to, s);
    if (to.f && fclose(to.f))
        ok = false;
    if (ok && away)
        away->write(db->origin, db->path, db->file_size, buf_str(&to.mem));
    buf_free(&to.mem);
    return ok;
}

/**
 * Write what t changed, as a record at the end of the file or a new snapshot; false: failed.
 * @param db (Db*)
 * @param t (Tx*)
 * @return (bool)
 */
static bool journal(Db* db, Tx* t) {
    if (!db->path.p || !t->undo.n)
        return true;
    bool alone = is_alone(db, t);
    if (db->held && (!alone || !may_keep(db)))
        return true;
    db->held = false;
    if (alone &&
        (t->mode == TX_CHANGE || !db->file_size || db->file_size > 2 * db->bytes + (4u << 20)))
        return snapshot(db);
    Buf b = {0};
    buf_putc(&b, 'T');
    for (size_t i = 0; i < t->undo.n; i++) {
        const Undo* u = &t->undo.p[i];
        if (u->kind == U_GEN) {
            buf_putc(&b, 'G');
            p32(&b, u->s->t.id);
            buf_put(&b, &u->s->gen, 8);
            continue;
        }
        if (u->kind != U_ENT || !u->t->id)
            continue;
        const Ent* e = tree_get(u->t, buf_str(&u->key));
        if (e)
            put_op(&b, u->t, e);
        else {
            buf_putc(&b, 'D');
            p32(&b, u->t->id);
            p32(&b, u->split);
            pstr(&b, buf_str(&u->key));
        }
    }
    const bool ok = append(db, buf_str(&b));
    if (ok)
        db->file_size += b.n + 8;
    buf_free(&b);
    return ok;
}

/**
 * Cut the number of its browser off a storage key when a profile directory tells browsers apart.
 * @param dir (Str)
 * @param key (Str*)
 * @return (void)
 */
static void disk_key(Str dir, Str* key) {
    if (dir.n)
        net_key_serial(key);
}

/**
 * Return the database of this profile, origin and name, listed but not yet loaded when new.
 * @param dir (Str)
 * @param origin (Str)
 * @param name (Str)
 * @return (Db*)
 */
Db* idb_db(Str dir, Str origin, Str name) {
    disk_key(dir, &origin);
    for (size_t i = 0; i < dbs.n; i++)
        if (str_eq(dbs.p[i]->name, name) && str_eq(dbs.p[i]->origin, origin) &&
            str_eq(dbs.p[i]->dir, dir))
            return dbs.p[i];
    Db* db     = xcalloc(1, sizeof *db);
    db->dir    = copy(dir);
    db->origin = copy(origin);
    db->name   = copy(name);
    vec_push(&dbs, db);
    return db;
}

/**
 * Free a database that nobody uses, unless it exists in memory only.
 * @param db (Db*)
 * @return (void)
 */
static void db_rest(Db* db) {
    if (db->queue.n || db->conns.n || db->txs.n || (db->exists && (!db->path.p || db->held)))
        return;
    for (size_t i = 0; i < dbs.n; i++)
        if (dbs.p[i] == db) {
            vec_remove(&dbs, i);
            break;
        }
    if (!dbs.n)
        vec_free(&dbs);
    drop_stores(db);
    free((char*)db->dir.p);
    free((char*)db->origin.p);
    free((char*)db->name.p);
    free((char*)db->path.p);
    vec_free(&db->conns);
    vec_free(&db->queue);
    vec_free(&db->txs);
    free(db);
}

typedef struct Note {
    IdbMsg m;
    u64 id, a, b;
    bool has;
} Note;

/**
 * Hand a message of the store to the API, on its owner's thread; frees p.
 * @param w (Web*)
 * @param p (void*)
 * @return (void)
 */
static void note_run(Web* w, void* p) {
    Note n = *(Note*)p;
    free(p);
    idb_told(w, n.m, n.id, n.a, n.b, n.has);
}

/**
 * Post a message for request, connection or transaction id to an inbox; NULL is ignored.
 * @param in (WebInbox*)
 * @param m (IdbMsg)
 * @param id (u64)
 * @param a (u64)
 * @param b (u64)
 * @param has (bool)
 * @return (void)
 */
static void tell(WebInbox* in, IdbMsg m, u64 id, u64 a, u64 b, bool has) {
    if (!in)
        return;
    Note* n = xmalloc(sizeof *n);
    *n      = (Note){m, id, a, b, has};
    web_inbox_post(in, 0, note_run, free, n);
}

/**
 * Add a connection to db for the owner of r; free it with idb_conn_free().
 * @param db (Db*)
 * @param r (OpenReq*)
 * @return (Conn*)
 */
Conn* idb_conn_new(Db* db, OpenReq* r) {
    Conn* c = xcalloc(1, sizeof *c);
    c->id   = idb_id();
    c->db   = db;
    c->w    = r->w;
    c->in   = web_inbox_ref(r->in);
    vec_push(&db->conns, c);
    return c;
}

/**
 * Take a closed connection off its database once its last transaction is over.
 * @param c (Conn*)
 * @return (void)
 */
static void conn_gone(Conn* c) {
    if (!c->closing || c->ntx || c->gone)
        return;
    c->gone = true;
    Db* db  = c->db;
    for (size_t i = 0; i < db->conns.n; i++)
        if (db->conns.p[i] == c) {
            vec_remove(&db->conns, i);
            break;
        }
    if (c->owes && db->queue.n)
        db->queue.p[0]->acks--;
    c->owes = false;
    idb_advance(db);
}

/**
 * "Close a database connection": it goes when its transactions are over.
 * @param c (Conn*)
 * @return (void)
 */
void idb_conn_close(Conn* c) {
    c->closing = true;
    conn_gone(c);
}

/**
 * Make a transaction of connection c; fill in its scope and call idb_tx_queue().
 * @param c (Conn*)
 * @param mode (int)
 * @return (Tx*)
 */
Tx* idb_tx_new(Conn* c, int mode) {
    Tx* t   = xcalloc(1, sizeof *t);
    t->id   = idb_id();
    t->db   = c->db;
    t->conn = c;
    t->mode = mode;
    c->ntx++;
    return t;
}

/**
 * Tell whether two transactions may not run at the same time.
 * @param a (const Tx*)
 * @param b (const Tx*)
 * @return (bool)
 */
static bool overlap(const Tx* a, const Tx* b) {
    if (a->mode == TX_CHANGE || b->mode == TX_CHANGE)
        return true;
    if (a->mode == TX_RO && b->mode == TX_RO)
        return false;
    for (size_t i = 0; i < a->scope.n; i++)
        for (size_t k = 0; k < b->scope.n; k++)
            if (a->scope.p[i] == b->scope.p[k])
                return true;
    return false;
}

/**
 * Start every transaction that no earlier one with an overlapping scope holds up.
 * @param db (Db*)
 * @return (void)
 */
static void start_txs(Db* db) {
    for (size_t i = 0; i < db->txs.n; i++) {
        Tx* t     = db->txs.p[i];
        bool wait = t->started;
        for (size_t k = 0; k < i && !wait; k++)
            wait = overlap(t, db->txs.p[k]);
        if (!wait) {
            t->started = true;
            t->from    = db->bytes;
            tell(t->conn->in, MSG_TX_START, t->id, 0, 0, false);
        }
    }
}

/**
 * Queue a transaction; its owner hears MSG_TX_START when it may run.
 * @param t (Tx*)
 * @return (void)
 */
void idb_tx_queue(Tx* t) {
    vec_push(&t->db->txs, t);
    start_txs(t->db);
}

/**
 * Free an undo entry and drop its references.
 * @param u (Undo*)
 * @return (void)
 */
static void undo_free(Undo* u) {
    free(u->e);
    buf_free(&u->key);
    free((char*)u->name.p);
    if (u->ix)
        idb_index_unref(u->ix);
    else if (u->s)
        idb_store_unref(u->s);
}

/**
 * Free a transaction and start those that waited for it.
 * @param t (Tx*)
 * @return (void)
 */
static void tx_over(Tx* t) {
    Db* db  = t->db;
    Conn* c = t->conn;
    for (size_t i = 0; i < t->undo.n; i++)
        undo_free(&t->undo.p[i]);
    vec_free(&t->undo);
    vec_free(&t->scope);
    for (size_t i = 0; i < db->txs.n; i++)
        if (db->txs.p[i] == t) {
            vec_remove(&db->txs, i);
            break;
        }
    free(t);
    c->ntx--;
    idb_count_bytes(db);
    start_txs(db);
    conn_gone(c);
}

/**
 * Write a transaction to disk and end it; false: not written, the caller has to abort it.
 * @param t (Tx*)
 * @return (bool)
 */
bool idb_tx_commit(Tx* t) {
    idb_count_bytes(t->db);
    if (!journal(t->db, t))
        return false;
    tx_over(t);
    return true;
}

/**
 * Take back all changes of a transaction and end it.
 * @param t (Tx*)
 * @return (void)
 */
void idb_tx_abort(Tx* t) {
    idb_undo_to(t, 0);
    if (t->mode == TX_CHANGE) {
        t->db->version = t->old_version;
        t->db->exists  = t->was_there;
    }
    tx_over(t);
}

/**
 * Append an undo entry that holds a reference to its index, or else its store.
 * @param t (Tx*)
 * @param kind (int)
 * @param s (Store*)
 * @param ix (Index*)
 * @return (Undo*)
 */
static Undo* log_undo(Tx* t, int kind, Store* s, Index* ix) {
    vec_push(&t->undo, (Undo){.kind = (u8)kind, .s = s, .ix = ix});
    if (ix)
        atomic_fetch_add(&ix->refs, 1);
    else if (s)
        atomic_fetch_add(&s->refs, 1);
    return &vec_last(&t->undo);
}

/**
 * Store a value under key in a tree, as part of t.
 * @param t (Tx*)
 * @param tree (Tree*)
 * @param key (Str)
 * @param split (u32)
 * @param val (Str)
 * @return (void)
 */
void idb_put(Tx* t, Tree* tree, Str key, u32 split, Str val) {
    Undo* u  = log_undo(t, U_ENT, NULL, NULL);
    u->t     = tree;
    u->split = split;
    buf_puts(&u->key, key);
    u->e = tree_put(tree, ent_new(key, split, val));
}

/**
 * Delete the entry with this key, as part of t; false when there is none.
 * @param t (Tx*)
 * @param tree (Tree*)
 * @param key (Str)
 * @return (bool)
 */
bool idb_del(Tx* t, Tree* tree, Str key) {
    if (!tree_get(tree, key))
        return false;
    Undo* u = log_undo(t, U_ENT, NULL, NULL);
    u->t    = tree;
    buf_puts(&u->key, key);
    u->e     = tree_take(tree, key);
    u->split = u->e->split;
    return true;
}

/**
 * Set the current number of a store's key generator, as part of t.
 * @param t (Tx*)
 * @param s (Store*)
 * @param gen (f64)
 * @return (void)
 */
void idb_set_gen(Tx* t, Store* s, f64 gen) {
    log_undo(t, U_GEN, s, NULL)->gen = s->gen;
    s->gen                           = gen;
}

/**
 * Create an object store, as part of t; the caller sets key path and autoinc.
 * @param t (Tx*)
 * @param name (Str)
 * @return (Store*)
 */
Store* idb_store_new(Tx* t, Str name) {
    Store* s = xcalloc(1, sizeof *s);
    s->refs  = 1;
    s->name  = copy(name);
    s->gen   = 1;
    s->t.id  = ++t->db->next_tree;
    vec_push(&t->db->stores, s);
    log_undo(t, U_NEW_STORE, s, NULL);
    return s;
}

/**
 * Take a store off its database, without dropping the reference.
 * @param db (Db*)
 * @param s (Store*)
 * @return (void)
 */
static void unlist_store(Db* db, Store* s) {
    for (size_t i = 0; i < db->stores.n; i++)
        if (db->stores.p[i] == s) {
            vec_remove(&db->stores, i);
            return;
        }
}

/**
 * Take an index off its store, without dropping the reference.
 * @param s (Store*)
 * @param x (Index*)
 * @return (void)
 */
static void unlist_index(Store* s, Index* x) {
    for (size_t i = 0; i < s->ix.n; i++)
        if (s->ix.p[i] == x) {
            vec_remove(&s->ix, i);
            return;
        }
}

/**
 * Delete an object store, as part of t. The undo entry has a reference of its own.
 * @param t (Tx*)
 * @param s (Store*)
 * @return (void)
 */
void idb_store_drop(Tx* t, Store* s) {
    log_undo(t, U_DROP_STORE, s, NULL);
    s->dead = true;
    unlist_store(t->db, s);
    idb_store_unref(s);
}

/**
 * Rename an object store, as part of t.
 * @param t (Tx*)
 * @param s (Store*)
 * @param name (Str)
 * @return (void)
 */
void idb_store_rename(Tx* t, Store* s, Str name) {
    log_undo(t, U_NAME_STORE, s, NULL)->name = s->name;
    s->name                                  = copy(name);
}

/**
 * Create an index, as part of t; the caller fills in key path and flags.
 * @param t (Tx*)
 * @param s (Store*)
 * @param name (Str)
 * @return (Index*)
 */
Index* idb_index_new(Tx* t, Store* s, Str name) {
    Index* x = xcalloc(1, sizeof *x);
    x->refs  = 1;
    x->name  = copy(name);
    x->t.id  = ++t->db->next_tree;
    vec_push(&s->ix, x);
    log_undo(t, U_NEW_INDEX, s, x);
    return x;
}

/**
 * Delete an index, as part of t; API objects may still refer to it as dead.
 * @param t (Tx*)
 * @param s (Store*)
 * @param x (Index*)
 * @return (void)
 */
void idb_index_drop(Tx* t, Store* s, Index* x) {
    log_undo(t, U_DROP_INDEX, s, x);
    x->dead = true;
    unlist_index(s, x);
    idb_index_unref(x);
}

/**
 * Rename an index, as part of t.
 * @param t (Tx*)
 * @param s (Store*)
 * @param x (Index*)
 * @param name (Str)
 * @return (void)
 */
void idb_index_rename(Tx* t, Store* s, Index* x, Str name) {
    log_undo(t, U_NAME_INDEX, s, x)->name = x->name;
    x->name                               = copy(name);
}

/**
 * Take back the changes of t down to the first `mark` undo entries, newest first.
 * @param t (Tx*)
 * @param mark (size_t)
 * @return (void)
 */
void idb_undo_to(Tx* t, size_t mark) {
    while (t->undo.n > mark) {
        Undo u = vec_pop(&t->undo);
        switch (u.kind) {
        case U_ENT:
            free(u.e ? tree_put(u.t, u.e) : tree_take(u.t, buf_str(&u.key)));
            u.e = NULL;
            break;
        case U_GEN:
            u.s->gen = u.gen;
            break;
        case U_NEW_STORE:
            u.s->dead = true;
            unlist_store(t->db, u.s);
            idb_store_unref(u.s);
            break;
        case U_DROP_STORE:
            u.s->dead = false;
            atomic_fetch_add(&u.s->refs, 1);
            vec_push(&t->db->stores, u.s);
            break;
        case U_NAME_STORE:
            free((char*)u.s->name.p);
            u.s->name = u.name;
            u.name    = (Str){0};
            break;
        case U_NEW_INDEX:
            u.ix->dead = true;
            unlist_index(u.s, u.ix);
            idb_index_unref(u.ix);
            break;
        case U_DROP_INDEX:
            u.ix->dead = false;
            atomic_fetch_add(&u.ix->refs, 1);
            vec_push(&u.s->ix, u.ix);
            break;
        case U_NAME_INDEX:
            free((char*)u.ix->name.p);
            u.ix->name = u.name;
            u.name     = (Str){0};
            break;
        }
        undo_free(&u);
    }
}

enum { STAGE_OVER = 4 };

/**
 * Take the finished first request off the queue of a database.
 * @param db (Db*)
 * @return (void)
 */
static void pop(Db* db) {
    db->queue.p[0]->stage = STAGE_OVER;
    vec_remove(&db->queue, 0);
}

/**
 * Move the open and delete requests of a database on as far as its connections allow.
 * @param db (Db*)
 * @return (void)
 */
void idb_advance(Db* db) {
    while (db->queue.n) {
        OpenReq* r = db->queue.p[0];
        load(db);
        if (r->stage == 0) {
            u64 v          = r->has_version ? r->version : db->exists ? db->version : 1;
            r->old_version = db->version;
            r->version     = v;
            if (!r->del && db->exists && db->version > v) {
                tell(r->in, MSG_VERSION_ERROR, r->id, 0, 0, false);
                pop(db);
                continue;
            }
            if (!r->del && db->exists && db->version == v) {
                r->conn = idb_conn_new(db, r);
                tell(r->in, MSG_OPENED, r->id, 0, 0, false);
                pop(db);
                continue;
            }
            r->stage = 1;
            for (size_t i = 0; i < db->conns.n; i++) {
                Conn* c = db->conns.p[i];
                if (c->closing)
                    continue;
                if (c->resting) {
                    c->closing = c->gone = true;
                    vec_remove(&db->conns, i--);
                    continue;
                }
                c->owes = true;
                r->acks++;
                tell(c->in, MSG_VERSIONCHANGE, c->id, db->version, v, !r->del);
            }
        }
        if (r->stage == 1) {
            if (r->acks > 0)
                return;
            r->stage = 2;
            if (db->conns.n)
                tell(r->in, MSG_BLOCKED, r->id, db->version, r->version, !r->del);
        }
        if (r->stage == 2) {
            if (db->conns.n)
                return;
            if (r->del) {
                if (away)
                    away->drop(db->origin, db->path);
                else if (db->path.p)
                    os_remove(db->path.p);
                drop_stores(db);
                db->exists    = false;
                db->version   = 0;
                db->file_size = 0;
                db->next_tree = 0;
                db->bytes     = 0;
                tell(r->in, MSG_DELETED, r->id, r->old_version, 0, false);
                pop(db);
                if (!r->in)
                    free(r);
                continue;
            }
            r->stage           = 3;
            r->conn            = idb_conn_new(db, r);
            r->tx              = idb_tx_new(r->conn, TX_CHANGE);
            r->tx->started     = true;
            r->tx->from        = db->bytes;
            r->tx->old_version = db->version;
            r->tx->was_there   = db->exists;
            log_undo(r->tx, U_GEN + 100, NULL, NULL);
            vec_push(&db->txs, r->tx);
            db->version = r->version;
            db->exists  = true;
            tell(r->in, MSG_UPGRADE, r->id, r->old_version, r->version, true);
        }
        return;
    }
    db_rest(db);
}

/**
 * Queue a request to open or delete db; its owner hears of the outcome through its inbox.
 * @param db (Db*)
 * @param r (OpenReq*)
 * @return (void)
 */
void idb_open(Db* db, OpenReq* r) {
    r->db = db;
    vec_push(&db->queue, r);
    if (db->queue.n == 1)
        idb_advance(db);
}

/**
 * End and free a request, with the transaction and connection its owner did not take.
 * @param r (OpenReq*)
 * @return (void)
 */
void idb_open_over(OpenReq* r) {
    if (r->tx)
        idb_tx_abort(r->tx);
    if (r->conn) {
        idb_conn_close(r->conn);
        idb_conn_free(r->conn);
    }
    if (r->stage != STAGE_OVER) {
        Db* db = r->db;
        for (size_t i = 0; i < db->queue.n; i++)
            if (db->queue.p[i] == r) {
                vec_remove(&db->queue, i);
                if (!i)
                    for (size_t k = 0; k < db->conns.n; k++)
                        db->conns.p[k]->owes = false;
                break;
            }
        idb_advance(db);
    }
    web_inbox_unref(r->in);
    free(r);
}

/**
 * Note that `versionchange` was delivered, which a waiting request may need to go on.
 * @param c (Conn*)
 * @return (void)
 */
void idb_conn_ack(Conn* c) {
    if (c->gone || !c->owes)
        return;
    c->owes = false;
    if (c->db->queue.n)
        c->db->queue.p[0]->acks--;
    idb_advance(c->db);
}

/**
 * Free a connection that is gone.
 * @param c (Conn*)
 * @return (void)
 */
void idb_conn_free(Conn* c) {
    web_inbox_unref(c->in);
    free(c);
}

/**
 * Let databases below a host be files from now on, and write those that had to wait.
 * @param dir (Str) of the profile
 * @param host (Str)
 * @return (void)
 */
void web_idb_keep(Str dir, Str host) {
    static char yes;
    Buf key = {0};
    kept_key(dir, host, &key);
    idb_lock();
    if (dir.n && !map_has(&kept, buf_str(&key))) {
        map_set(&kept, buf_str(&key), &yes);
        for (size_t i = 0; i < dbs.n; i++) {
            Db* db = dbs.p[i];
            if (db->held && is_alone(db, NULL) && may_keep(db))
                db->held = db->exists && !snapshot(db);
        }
    }
    idb_unlock();
    buf_free(&key);
}

/**
 * Forget the hosts whose databases are files in a profile: new databases wait again.
 * @param dir (Str) of the profile
 * @return (void)
 */
void web_idb_forget(Str dir) {
    idb_lock();
    Map left = {0};
    for (size_t i = 0; i < kept.cap; i++) {
        Str key = kept.ents[i].key;
        if (kept.ents[i].used && !(str_starts(key, dir) && key.n > dir.n && key.p[dir.n] == '\n'))
            map_set(&left, key, kept.ents[i].val);
    }
    map_free(&kept);
    kept = left;
    idb_unlock();
}

typedef void FileFn(void* ud, Str name, u64 version, u64 size);

/**
 * Tell whether a file begins as one that has a database of an origin.
 * @param bytes (Str)
 * @param origin (Str)
 * @return (bool)
 */
bool web_idb_is_of(Str bytes, Str origin) {
    Str f = str_sub(bytes, 8, bytes.n), rec, o, name;
    u64 v;
    if (bytes.n <= 8 || memcmp(bytes.p, MAGIC, 8) || !record(&f, &rec))
        return false;
    In r = {rec, false};
    return schema_head(&r, &o, &name, &v) && str_eq(o, origin);
}

/**
 * Tell where the first record of a file ends.
 * @param bytes (Str) that it begins with
 * @return (size_t) 0: there is none
 */
size_t web_idb_head(Str bytes) {
    Str f = str_sub(bytes, 8, bytes.n), rec;
    if (bytes.n <= 8 || memcmp(bytes.p, MAGIC, 8) || !record(&f, &rec))
        return 0;
    return bytes.n - f.n;
}

/**
 * Call fn for a file if it has a database of an origin.
 * @param head (Str) what it begins with
 * @param size (u64)
 * @param origin (Str)
 * @param fn (FileFn*)
 * @param ud (void*)
 * @return (void)
 */
static void tell_file(Str head, u64 size, Str origin, FileFn* fn, void* ud) {
    Str f = str_sub(head, 8, head.n), rec, o, name;
    u64 v;
    if (!web_idb_is_of(head, origin) || !record(&f, &rec))
        return;
    In r = {rec, false};
    if (schema_head(&r, &o, &name, &v))
        fn(ud, name, v, size);
}

/**
 * Call fn for each database file of an origin that another process has.
 * @param origin (Str)
 * @param fn (FileFn*)
 * @param ud (void*)
 * @return (void)
 */
static void files_away(Str origin, FileFn* fn, void* ud) {
    Buf all = {0};
    away->list(origin, &all);
    In r = {buf_str(&all), false};
    while (r.s.n && !r.bad) {
        const u64 size = g64(&r);
        const Str head = gstr(&r);
        if (!r.bad)
            tell_file(head, size, origin, fn, ud);
    }
    buf_free(&all);
}

/**
 * Call fn for each database file of an origin.
 * @param dir (Str)
 * @param origin (Str)
 * @param fn (FileFn*)
 * @param ud (void*)
 * @return (void)
 */
static void files_of(Str dir, Str origin, FileFn* fn, void* ud) {
    if (away)
        files_away(origin, fn, ud);
    if (!dir.n)
        return;
    Buf d = {0}, prefix = {0};
    put_hash(origin, &prefix);
    buf_putc(&prefix, '-');
    buf_printf(&d, STR_FMT "/idb", STR_ARG(dir));
    buf_putc(&d, 0);
    OsDir* dp = os_dir_open(d.p);
    for (const char* file; (file = os_dir_next(dp));) {
        const Str n = str_c(file);
        OsStat st;
        if (!str_starts(n, buf_str(&prefix)) || !str_ends(n, S(".db")))
            continue;
        Buf p = {0}, b = {0};
        buf_printf(&p, "%s/%s", d.p, file);
        buf_putc(&p, 0);
        slurp(p.p, 1u << 20, &b);
        if (os_stat(p.p, &st))
            tell_file(buf_str(&b), st.size, origin, fn, ud);
        buf_free(&p);
        buf_free(&b);
    }
    os_dir_close(dp);
    buf_free(&d);
    buf_free(&prefix);
}

/**
 * Append the id of a file.
 * @param ud (void*) Buf
 * @param name (Str)
 * @param v (u64)
 * @param size (u64)
 * @return (void)
 */
static void add_id(void* ud, Str name, u64 v, u64 size) {
    UNUSED(v);
    UNUSED(size);
    put_hash(name, ud);
}

/**
 * Append the ids of the files of an origin that another process has.
 * @param origin (Str)
 * @param out (Buf*)
 * @return (void)
 */
void web_idb_ids(Str origin, Buf* out) { files_away(origin, add_id, out); }

/**
 * Keep the files of all databases in another process from now on.
 * @param f (const WebDbFiles*) borrowed
 * @return (void)
 */
void web_idb_elsewhere(const WebDbFiles* f) { away = f; }

/**
 * Prepare for a thread with a worker that may use the databases of a key.
 * @param key (Str)
 * @return (void)
 */
void web_idb_before_thread(Str key) {
    if (away)
        away->before_thread(key);
}

/**
 * Add a database to the DbInfos at ud, unless one with this name is there.
 * @param ud (void*)
 * @param name (Str)
 * @param v (u64)
 * @param size (u64)
 * @return (void)
 */
static void add_info(void* ud, Str name, u64 v, u64 size) {
    DbInfos* l = ud;
    UNUSED(size);
    for (size_t i = 0; i < l->n; i++)
        if (str_eq(l->p[i].name, name))
            return;
    vec_push(l, (DbInfo){copy(name), v});
}

/**
 * List the databases of an origin, in memory and on disk; the caller frees the names.
 * @param dir (Str)
 * @param origin (Str)
 * @param out (DbInfos*)
 * @return (void)
 */
void idb_list(Str dir, Str origin, DbInfos* out) {
    disk_key(dir, &origin);
    for (size_t i = 0; i < dbs.n; i++) {
        Db* d = dbs.p[i];
        if (!d->exists || !str_eq(d->origin, origin) || !str_eq(d->dir, dir))
            continue;
        u64 v = d->version;
        for (size_t k = 0; k < d->txs.n; k++)
            if (d->txs.p[k]->mode == TX_CHANGE)
                v = d->txs.p[k]->was_there ? d->txs.p[k]->old_version : 0;
        if (v)
            add_info(out, d->name, v, 0);
    }
    files_of(dir, origin, add_info, out);
}

/**
 * Add the size of a file to the u64 at ud.
 * @param ud (void*)
 * @param name (Str)
 * @param v (u64)
 * @param size (u64)
 * @return (void)
 */
static void add_size(void* ud, Str name, u64 v, u64 size) {
    UNUSED(name);
    UNUSED(v);
    *(u64*)ud += size;
}

/**
 * Return the bytes an origin uses: on disk, or in memory without a profile.
 * @param dir (Str)
 * @param origin (Str)
 * @return (u64)
 */
u64 idb_usage(Str dir, Str origin) {
    u64 n = 0;
    disk_key(dir, &origin);
    files_of(dir, origin, add_size, &n);
    for (size_t i = 0; i < dbs.n; i++)
        if (str_eq(dbs.p[i]->origin, origin) && str_eq(dbs.p[i]->dir, dir) &&
            ((!dir.n && !away) || dbs.p[i]->held))
            n += dbs.p[i]->bytes;
    return n;
}

/**
 * Return the bytes that the other databases of the origin of db use.
 * @param db (const Db*)
 * @return (u64)
 */
u64 idb_others(const Db* db) {
    u64 all = idb_usage(db->dir, db->origin), own = 0;
    if (db->held || (!db->dir.n && !away))
        own = db->bytes;
    else
        own = db->file_size;
    return all > own ? all - own : 0;
}

/**
 * Return the bytes that the databases of an origin use, for others that share the quota.
 * @param dir (Str)
 * @param origin (Str)
 * @return (u64)
 */
u64 web_idb_usage(Str dir, Str origin) {
    idb_lock();
    u64 n = idb_usage(dir, origin);
    idb_unlock();
    return n;
}

/**
 * Delete the open databases of a site; they go when the pages that have them open close them, as
 * after deleteDatabase().
 * @param dir (Str)
 * @param serial (u32) of the browser
 * @param site (Str)
 * @return (void)
 */
static void drop_open(Str dir, u32 serial, Str site) {
    VEC(Db*) mine = {0};
    for (size_t i = 0; i < dbs.n; i++)
        if (str_eq(dbs.p[i]->dir, dir) && web_key_in(dbs.p[i]->origin, serial, site))
            vec_push(&mine, dbs.p[i]);
    for (size_t i = 0; i < mine.n; i++) {
        OpenReq* r = xcalloc(1, sizeof *r);
        r->id      = idb_id();
        r->del     = true;
        idb_open(mine.p[i], r);
    }
    vec_free(&mine);
}

/**
 * Read whose database a file holds from its beginning alone, as it may be large or damaged.
 * @param path (const char*)
 * @param b (Buf*) empty; holds what origin points into
 * @param origin (Str*)
 * @return (bool)
 */
static bool file_origin(const char* path, Buf* b, Str* origin) {
    slurp(path, 1, b);
    if (b->n <= 16 || memcmp(b->p, MAGIC, 8))
        return false;
    In r    = {str_sub(buf_str(b), 16, b->n), false};
    r.bad   = g8(&r) != 'S';
    *origin = gstr(&r);
    return !r.bad;
}

/**
 * Add up the database files of a site, or of every site when it is empty; drop deletes those too
 * that no page has open.
 * @param dir (Str) profile directory
 * @param site (Str)
 * @param drop (bool) call with the lock held, else any thread may ask
 * @return (u64) bytes
 */
static u64 site_files(Str dir, Str site, bool drop) {
    u64 sum = 0;
    Buf d   = {0};
    buf_printf(&d, STR_FMT "/idb", STR_ARG(dir));
    buf_putc(&d, 0);
    OsDir* dp = os_dir_open(d.p);
    for (const char* file; (file = os_dir_next(dp));) {
        if (!str_ends(str_c(file), S(".db")))
            continue;
        Buf p = {0}, head = {0};
        Str origin;
        buf_printf(&p, "%s/%s", d.p, file);
        buf_putc(&p, 0);
        if (file_origin(p.p, &head, &origin) ? net_key_of_site(origin, site) : !site.n) {
            OsStat st;
            sum += os_stat(p.p, &st) ? st.size : 0;
            bool used = false;
            for (size_t i = 0; drop && i < dbs.n && !used; i++)
                used = dbs.p[i]->path.p && !strcmp(dbs.p[i]->path.p, p.p);
            if (drop && !used)
                os_remove(p.p);
        }
        buf_free(&head);
        buf_free(&p);
    }
    os_dir_close(dp);
    buf_free(&d);
    return sum;
}

/**
 * Add up the databases of a site, or of every site when it is empty; drop deletes them too.
 * @param dir (Str) profile directory; empty: those in memory
 * @param serial (u32) of the browser
 * @param site (Str)
 * @param drop (bool)
 * @return (u64) bytes
 */
u64 web_idb_site(Str dir, u32 serial, Str site, bool drop) {
    if (dir.n && !drop)
        return site_files(dir, site, false);
    u64 sum = 0;
    idb_lock();
    if (!dir.n)
        for (size_t i = 0; i < dbs.n; i++)
            if (!dbs.p[i]->dir.n && web_key_in(dbs.p[i]->origin, serial, site))
                sum += dbs.p[i]->bytes;
    if (drop)
        drop_open(dir, dir.n ? 0 : serial, site);
    if (dir.n)
        sum += site_files(dir, site, drop);
    idb_unlock();
    return sum;
}
