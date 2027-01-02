#include "vault.h"
#include "os.h"
#include "otp.h"
#include <math.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <time.h>

#define LOGINS_MAX 20000
#define USER_LONGEST 2000
#define PASS_LONGEST 4000
#define NOTE_LONGEST 20000
#define TEXT_MAX (64u << 20)
#define SERIES_MS 6e5

typedef enum {
    F_KEY,
    F_ORIGIN,
    F_USER,
    F_PASS,
    F_NOTE,
    F_OLD,
    F_MADE,
    F_USED,
    F_CHANGED,
    F_CODE,
    F_KNOWN,
    F_MAX = 16
} VaultField;

typedef struct Entry {
    Str f[F_MAX];
    int n;
} Entry;

typedef struct Book {
    Buf text;
    VEC(Entry) logins;
    VEC(Str) rest;
    VEC(Str) never;
    Arena extra;
} Book;

static VEC(Login) logins;
static VEC(char*) nevers;
static VEC(Str) removed;
static char* folder;
static bool tried;
static SecretState state;
static u32 gen;
f64 vault_limits[4] = {6e4, 5 * 6e4, 36e5, INFINITY};
static f64 open_since;

/**
 * Free a buffer that held a secret, overwritten.
 * @param b (Buf*)
 * @return (void)
 */
void secret_free(Buf* b) {
    if (b->p)
        OPENSSL_cleanse(b->p, b->cap);
    buf_free(b);
}

/**
 * Free the secrets of a login.
 * @param s (LoginSecret*)
 * @return (void)
 */
void login_secret_free(LoginSecret* s) {
    secret_free(&s->data);
    *s = (LoginSecret){0};
}

/**
 * Free a book with all that is in it.
 * @param b (Book*)
 * @return (void)
 */
static void book_free(Book* b) {
    secret_free(&b->text);
    vec_free(&b->logins);
    vec_free(&b->rest);
    vec_free(&b->never);
    arena_free(&b->extra);
}

/**
 * Return the number that a login has as long as its site and name stay the same.
 * @param origin (Str)
 * @param user (Str)
 * @return (u64)
 */
static u64 login_id(Str origin, Str user) {
    Buf b = {0};
    buf_printf(&b, STR_FMT "\n" STR_FMT, STR_ARG(origin), STR_ARG(user));
    const u64 id = stable_hash(buf_str(&b));
    buf_free(&b);
    return id ? id : 1;
}

/**
 * Parse a moment; 0 when it is none that a calendar can show.
 * @param s (Str) NUL- or tab-terminated, as all fields are
 * @return (f64)
 */
static f64 moment(Str s) {
    char t[32];
    snprintf(t, sizeof t, STR_FMT, STR_ARG(str_sub(s, 0, 31)));
    const f64 v = strtod(t, NULL);
    return v > 0 && v < 253402214400000.0 ? v : 0;
}

/**
 * Tell whether a line has all that a login needs: a site, a name and a password.
 * @param line (Str) as it is in the store, where a tab only ever ends a field
 * @return (bool)
 */
static bool is_login(Str line) {
    size_t tabs = 0;
    for (size_t i = 0; i < line.n; i++)
        if (line.p[i] == '\\')
            i++;
        else
            tabs += line.p[i] == '\t';
    return tabs >= F_PASS && str_starts(line, S("login\t")) && line.p[6] != '\t';
}

/**
 * Take the text of the store apart.
 * @param b (Book*) with its text
 * @return (bool) false when it is not such a text
 */
static bool book_parse(Book* b) {
    size_t pos = 0;
    if (!b->text.n)
        return true;
    if (!str_starts(buf_str(&b->text), S("vault\t")))
        return false;
    while (pos < b->text.n) {
        const Str left     = str_sub(buf_str(&b->text), pos, b->text.n);
        const ptrdiff_t nl = str_find_ch(left, '\n');
        const Str line     = nl < 0 ? left : str_sub(left, 0, (size_t)nl);
        Entry e            = {0};
        if (is_login(line) && b->logins.n < LOGINS_MAX) {
            e.n = next_rec(&b->text, &pos, e.f, F_MAX);
            vec_push(&b->logins, e);
            continue;
        }
        if (str_starts(line, S("never\t"))) {
            if (next_rec(&b->text, &pos, e.f, 2) == 2)
                vec_push(&b->never, e.f[1]);
            continue;
        }
        if (line.n && !str_starts(line, S("vault\t")))
            vec_push(&b->rest, line);
        pos += line.n + 1;
    }
    return true;
}

/**
 * Return the name under which the passwords are kept: the folder of the profile.
 * @return (const char*)
 */
static const char* store_name(void) { return folder ? folder : "in memory"; }

/**
 * Compare two logins by site, without the scheme and www, and then by name.
 * @param pa (const void*)
 * @param pb (const void*)
 * @return (int)
 */
static int by_site(const void* pa, const void* pb) {
    const Login *a = pa, *b = pb;
    Str x = url_host_of(str_c(a->origin)), y = url_host_of(str_c(b->origin));
    if (str_starts(x, S("www.")))
        x = str_sub(x, 4, x.n);
    if (str_starts(y, S("www.")))
        y = str_sub(y, 4, y.n);
    int c = str_cmp(x, y);
    c     = c ? c : strcmp(a->origin, b->origin);
    return c ? c : strcmp(a->user, b->user);
}

/**
 * Forget the index.
 * @return (void)
 */
static void index_drop(void) {
    for (size_t i = 0; i < logins.n; i++) {
        free(logins.p[i].origin);
        free(logins.p[i].user);
    }
    for (size_t i = 0; i < nevers.n; i++)
        free(nevers.p[i]);
    logins.n = nevers.n = 0;
}

/**
 * Make the index anew.
 * @param b (const Book*)
 * @return (void)
 */
static void index_book(const Book* b) {
    index_drop();
    for (size_t i = 0; i < b->logins.n; i++) {
        const Str* f = b->logins.p[i].f;
        vec_push(&logins, (Login){.id      = login_id(f[F_ORIGIN], f[F_USER]),
                                  .line    = i,
                                  .origin  = str_dupz(f[F_ORIGIN]),
                                  .user    = str_dupz(f[F_USER]),
                                  .made    = moment(f[F_MADE]),
                                  .used    = moment(f[F_USED]),
                                  .changed = moment(f[F_CHANGED]),
                                  .code    = f[F_CODE].n > 0});
    }
    for (size_t i = 0; i < b->never.n; i++)
        vec_push(&nevers, str_dupz(b->never.p[i]));
    if (logins.n)
        qsort(logins.p, logins.n, sizeof *logins.p, by_site);
    gen++;
}

/**
 * Read the store and take it apart.
 * @param b (Book*) empty; free it with book_free
 * @return (SecretState) SECRET_OK also when there is nothing yet
 */
static SecretState fetch(Book* b) {
    const SecretState s = secret_read(store_name(), &b->text);
    if (s == SECRET_NONE)
        return SECRET_OK;
    return s == SECRET_OK && !book_parse(b) ? SECRET_FAILED : s;
}

/**
 * Return whether the store could be read.
 * @return (SecretState)
 */
SecretState vault_state(void) {
    if (tried)
        return state;
    Book b = {0};
    tried  = true;
    state  = fetch(&b);
    if (state == SECRET_OK)
        index_book(&b);
    book_free(&b);
    return state;
}

/**
 * Have the store read again, after it was refused.
 * @return (void)
 */
void vault_retry(void) { tried = false; }

/**
 * Read all logins.
 * @param b (Book*) empty; free it with book_free
 * @return (bool)
 */
static bool book_read(Book* b) { return vault_state() == SECRET_OK && fetch(b) == SECRET_OK; }

/**
 * Put the text together and store it.
 * @param b (const Book*)
 * @return (bool)
 */
static bool book_write(const Book* b) {
    size_t need = 64;
    for (size_t i = 0; i < b->logins.n; i++)
        for (int k = 0; k < b->logins.p[i].n; k++)
            need += 2 * b->logins.p[i].f[k].n + 2;
    for (size_t i = 0; i < b->never.n; i++)
        need += 2 * b->never.p[i].n + 8;
    for (size_t i = 0; i < b->rest.n; i++)
        need += b->rest.p[i].n + 1;
    if (need > 2 * (size_t)TEXT_MAX)
        return false;
    Buf t = {0};
    buf_reserve(&t, need);
    put_rec(&t, 2, (Str[]){S("vault"), S("1")});
    for (size_t i = 0; i < b->logins.n; i++)
        put_rec(&t, b->logins.p[i].n, b->logins.p[i].f);
    for (size_t i = 0; i < b->never.n; i++)
        put_rec(&t, 2, (Str[]){S("never"), b->never.p[i]});
    for (size_t i = 0; i < b->rest.n; i++) {
        buf_puts(&t, b->rest.p[i]);
        buf_putc(&t, '\n');
    }
    const bool ok = secret_write(store_name(), buf_str(&t)) == SECRET_OK;
    secret_free(&t);
    if (ok)
        index_book(b);
    return ok;
}

/**
 * Return the number of accounts.
 * @return (size_t)
 */
size_t vault_count(void) { return vault_state() == SECRET_OK ? logins.n : 0; }

/**
 * Return the i-th account in the order of the sites; borrowed until the next change.
 * @param i (size_t)
 * @return (const Login*)
 */
const Login* vault_at(size_t i) { return i < logins.n ? &logins.p[i] : NULL; }

/**
 * Return an account by its number, or NULL.
 * @param id (u64)
 * @return (const Login*)
 */
const Login* vault_find(u64 id) {
    for (size_t i = 0; i < logins.n; i++)
        if (logins.p[i].id == id)
            return &logins.p[i];
    return NULL;
}

/**
 * List the accounts of exactly this origin, the one used last first.
 * @param origin (Str)
 * @param out (const Login**)
 * @param max (size_t)
 * @return (size_t) how many there are, which can be more than max
 */
size_t vault_for(Str origin, const Login** out, size_t max) {
    size_t n = 0, all = 0;
    for (size_t i = 0; origin.n && i < vault_count(); i++) {
        const Login* l = &logins.p[i];
        if (!str_eq(str_c(l->origin), origin))
            continue;
        all++;
        size_t at = n;
        while (at > 0 && out[at - 1]->used < l->used)
            at--;
        if (at == max)
            continue;
        n = MIN(n + 1, max);
        memmove(out + at + 1, out + at, (n - at - 1) * sizeof *out);
        out[at] = l;
    }
    return all;
}

/**
 * Return a number that is another one after every change.
 * @return (u32)
 */
u32 vault_gen(void) { return gen; }

/**
 * Tell whether an account may be filled at an origin: it was saved there, or on the same host when
 * that had no encryption.
 * @param l (const Login*)
 * @param origin (Str)
 * @return (bool)
 */
bool vault_serves(const Login* l, Str origin) {
    const Str was = str_c(l->origin);
    if (str_eq(was, origin))
        return true;
    if (!str_starts(origin, S("https://")) || !str_starts(was, S("http://")))
        return false;
    const Str host = str_sub(origin, 8, origin.n);
    return str_eq(host, str_sub(was, 7, was.n)) && str_eq(url_host_of(origin), host);
}

/**
 * List the accounts that may be filled at an origin, those of its own first.
 * @param origin (Str)
 * @param out (const Login**)
 * @param max (size_t)
 * @return (size_t) how many there are, which can be more than max
 */
size_t vault_serving(Str origin, const Login** out, size_t max) {
    size_t n = vault_for(origin, out, max);
    if (!str_starts(origin, S("https://")))
        return n;
    for (size_t i = 0; i < vault_count(); i++) {
        const Login* l = &logins.p[i];
        if (str_eq(str_c(l->origin), origin) || !vault_serves(l, origin) ||
            vault_find(login_id(origin, str_c(l->user))))
            continue;
        if (n < max)
            out[n] = l;
        n++;
    }
    return n;
}

/**
 * Find the account of the same site on http that has a name and a password.
 * @param origin (Str) of the encrypted site
 * @param user (Str)
 * @param pass (Str)
 * @return (u64) 0: there is none
 */
u64 vault_outdated(Str origin, Str user, Str pass) {
    if (!str_starts(origin, S("https://")) || !user.n)
        return 0;
    for (size_t i = 0; i < vault_count(); i++) {
        const Login* l = &logins.p[i];
        if (!str_eq(str_c(l->origin), origin) && vault_serves(l, origin) &&
            str_eq(str_c(l->user), user))
            return vault_judge(str_c(l->origin), user, pass) == VAULT_SAME ? l->id : 0;
    }
    return 0;
}

/**
 * Tell whether passwords are given out only after a proof: none was given, or it is too long ago.
 * @return (bool)
 */
bool vault_locked(void) {
    const f64 past  = wall_ms() - open_since;
    const f64 limit = vault_limits[MIN(app.prof.set.vault_lock, 3)];
    if (open_since && (past < 0 || past > limit))
        open_since = 0;
    return !open_since;
}

/**
 * Give no more passwords out without a proof.
 * @return (void)
 */
void vault_lock(void) {
    if (open_since)
        gen++;
    open_since = 0;
}

/**
 * Lock it when its time is over.
 * @return (f64) ms until then, INFINITY when it is locked or stays open
 */
f64 vault_pump(void) {
    if (!open_since)
        return INFINITY;
    const f64 left = open_since + vault_limits[MIN(app.prof.set.vault_lock, 3)] - wall_ms();
    if (left > 0)
        return left;
    vault_lock();
    return INFINITY;
}

/**
 * Have the user prove that the Mac is theirs, in any case.
 * @param why (const char*) goes on after "GigaBrowse is trying to"
 * @return (bool)
 */
bool vault_prove(const char* why) {
    static bool watching;
    if (!secret_owner(tr(why)))
        return false;
    if (!watching)
        secret_watch_lock(vault_lock);
    watching = true;
    if (!open_since)
        gen++;
    open_since = wall_ms();
    return true;
}

/**
 * Have the user prove that the Mac is theirs unless they just did.
 * @param why (const char*)
 * @return (bool)
 */
bool vault_unlock(const char* why) { return !vault_locked() || vault_prove(why); }

/**
 * Find a login in a book.
 * @param b (Book*)
 * @param origin (Str)
 * @param user (Str)
 * @return (Entry*) or NULL
 */
static Entry* entry_of(Book* b, Str origin, Str user) {
    for (size_t i = 0; i < b->logins.n; i++)
        if (str_eq(b->logins.p[i].f[F_ORIGIN], origin) && str_eq(b->logins.p[i].f[F_USER], user))
            return &b->logins.p[i];
    return NULL;
}

/**
 * Find a login in a book by its number.
 * @param b (Book*)
 * @param id (u64)
 * @return (Entry*) or NULL
 */
static Entry* entry_by_id(Book* b, u64 id) {
    const Login* l = vault_find(id);
    return l ? entry_of(b, str_c(l->origin), str_c(l->user)) : NULL;
}

/**
 * Read the password and the note of an account; the lock starts to count anew.
 * @param id (u64)
 * @param out (LoginSecret*) free it with login_secret_free
 * @return (bool) false when it is locked, or gone
 */
bool vault_secret(u64 id, LoginSecret* out) {
    *out = (LoginSecret){0};
    if (vault_locked())
        return false;
    Book b         = {0};
    const Entry* e = book_read(&b) ? entry_by_id(&b, id) : NULL;
    if (e) {
        const Str *p = &e->f[F_PASS], *n = &e->f[F_NOTE], *o = &e->f[F_OLD], *c = &e->f[F_CODE];
        buf_reserve(&out->data, p->n + n->n + o->n + c->n + 4);
        buf_puts(&out->data, *p);
        buf_putc(&out->data, 0);
        buf_puts(&out->data, *n);
        buf_putc(&out->data, 0);
        buf_puts(&out->data, *o);
        buf_putc(&out->data, 0);
        buf_puts(&out->data, *c);
        buf_putc(&out->data, 0);
        out->pass  = str_n(out->data.p, p->n);
        out->note  = str_n(out->pass.p + p->n + 1, n->n);
        out->old   = str_n(out->note.p + n->n + 1, o->n);
        out->code  = str_n(out->old.p + o->n + 1, c->n);
        open_since = wall_ms();
    }
    book_free(&b);
    return e != NULL;
}

/**
 * Hand all accounts with their passwords to a function, for a file.
 * @param each (void (*)(void* ud, const LoginRow* r))
 * @param ud (void*)
 * @return (bool) false when it is locked, or the store cannot be read
 */
bool vault_each(void (*each)(void* ud, const LoginRow* r), void* ud) {
    if (vault_locked())
        return false;
    Book b        = {0};
    const bool ok = book_read(&b);
    for (size_t i = 0; ok && i < b.logins.n; i++) {
        const Str* f = b.logins.p[i].f;
        each(ud, &(LoginRow){.url     = f[F_ORIGIN],
                             .user    = f[F_USER],
                             .pass    = f[F_PASS],
                             .note    = f[F_NOTE],
                             .made    = moment(f[F_MADE]),
                             .used    = moment(f[F_USED]),
                             .changed = moment(f[F_CHANGED]),
                             .old     = f[F_OLD],
                             .code    = f[F_CODE]});
    }
    book_free(&b);
    return ok;
}

/**
 * Write a moment into a field of an entry.
 * @param b (Book*)
 * @param e (Entry*)
 * @param f (VaultField)
 * @param when (f64) wall_ms
 * @return (void)
 */
static void set_moment(Book* b, Entry* e, VaultField f, f64 when) {
    e->f[f] = arena_printf(&b->extra, "%.0f", when);
    e->n    = MAX(e->n, (int)f + 1);
}

/**
 * Tell whether strings are such as can be kept.
 * @param origin (Str)
 * @param user (Str)
 * @param pass (Str)
 * @return (bool)
 */
static bool keepable(Str origin, Str user, Str pass) {
    return str_starts(origin, S("http")) && origin.n < LOGIN_ORIGIN && user.n <= USER_LONGEST &&
           pass.n && pass.n <= PASS_LONGEST;
}

/**
 * Give an entry another password and keep the one it had.
 * @param b (Book*)
 * @param e (Entry*)
 * @param pass (Str)
 * @return (void)
 */
static void set_pass(Book* b, Entry* e, Str pass) {
    if (str_eq(e->f[F_PASS], pass))
        return;
    if (!e->f[F_OLD].n || fabs(wall_ms() - moment(e->f[F_CHANGED])) > SERIES_MS)
        e->f[F_OLD] = e->f[F_PASS];
    e->f[F_PASS] = pass;
    set_moment(b, e, F_CHANGED, wall_ms());
}

/**
 * Append an entry.
 * @param b (Book*)
 * @param r (const LoginRow*) url is an origin; borrowed until the book is written
 * @return (bool) false when there are too many
 */
static bool add_entry(Book* b, const LoginRow* r) {
    if (b->logins.n >= LOGINS_MAX)
        return false;
    Entry e       = {.n = F_KNOWN};
    e.f[F_KEY]    = S("login");
    e.f[F_ORIGIN] = r->url;
    e.f[F_USER]   = r->user;
    e.f[F_PASS]   = r->pass;
    e.f[F_NOTE]   = r->note;
    set_moment(b, &e, F_MADE, r->made);
    set_moment(b, &e, F_USED, r->used);
    set_moment(b, &e, F_CHANGED, r->changed);
    e.f[F_CODE] = r->code;
    vec_push(&b->logins, e);
    return true;
}

/**
 * Tell what a password that has just worked is to what is kept.
 * @param origin (Str)
 * @param user (Str) empty when the page did not ask for it
 * @param pass (Str)
 * @return (VaultVerdict)
 */
VaultVerdict vault_judge(Str origin, Str user, Str pass) {
    Book b         = {0};
    VaultVerdict v = VAULT_NEW;
    if (!keepable(origin, user, pass) || !book_read(&b))
        v = VAULT_NEVER;
    for (size_t i = 0; i < nevers.n; i++)
        if (str_eq(str_c(nevers.p[i]), origin))
            v = VAULT_NEVER;
    size_t here = 0, lone = 0;
    for (size_t i = 0; v == VAULT_NEW && i < b.logins.n; i++) {
        const Str* f = b.logins.p[i].f;
        if (!str_eq(f[F_ORIGIN], origin))
            continue;
        here++;
        if (!str_eq(f[F_PASS], pass))
            continue;
        if (f[F_USER].n && (!user.n || str_eq(f[F_USER], user)))
            v = VAULT_SAME;
        lone += !f[F_USER].n;
    }
    if (v == VAULT_NEW && lone)
        v = user.n ? VAULT_NAMELESS : here > lone ? VAULT_CHANGED : VAULT_SAME;
    else if (v == VAULT_NEW && (user.n ? entry_of(&b, origin, user) != NULL : here > 0))
        v = VAULT_CHANGED;
    book_free(&b);
    return v;
}

/**
 * Keep the password of an account: a new one, or the new password of one that is there.
 * @param origin (Str)
 * @param user (Str)
 * @param pass (Str)
 * @return (bool)
 */
bool vault_put(Str origin, Str user, Str pass) {
    Book b = {0};
    if (!keepable(origin, user, pass) || !book_read(&b)) {
        book_free(&b);
        return false;
    }
    const f64 now = wall_ms();
    Entry *e = entry_of(&b, origin, user), *nameless = user.n ? entry_of(&b, origin, S("")) : NULL;
    if (nameless && !str_eq(nameless->f[F_PASS], pass))
        nameless = NULL;
    bool ok = true;
    if (e) {
        set_pass(&b, e, pass);
        set_moment(&b, e, F_USED, now);
        if (nameless)
            vec_remove(&b.logins, (size_t)(nameless - b.logins.p));
    } else if (nameless)
        nameless->f[F_USER] = user;
    else
        ok = add_entry(&b, &(LoginRow){.url     = origin,
                                       .user    = user,
                                       .pass    = pass,
                                       .made    = now,
                                       .used    = now,
                                       .changed = now});
    ok = ok && book_write(&b);
    book_free(&b);
    return ok;
}

/**
 * Move an account that was saved without encryption to the encrypted site of the same host, with
 * its note and all.
 * @param id (u64)
 * @return (bool) false when it is gone or for https already, or that site has one with this name
 */
bool vault_upgrade(u64 id) {
    Book b   = {0};
    Entry* e = book_read(&b) ? entry_by_id(&b, id) : NULL;
    bool ok  = e && str_starts(e->f[F_ORIGIN], S("http://"));
    if (ok) {
        const Str was = e->f[F_ORIGIN],
                  now = arena_printf(&b.extra, "https://" STR_FMT, STR_ARG(str_sub(was, 7, was.n)));
        ok = keepable(now, e->f[F_USER], e->f[F_PASS]) && !entry_of(&b, now, e->f[F_USER]);
        e->f[F_ORIGIN] = ok ? now : was;
    }
    if (ok) {
        set_moment(&b, e, F_USED, wall_ms());
        ok = book_write(&b);
    }
    book_free(&b);
    return ok;
}

/**
 * Note that an account was used.
 * @param id (u64)
 * @return (void)
 */
void vault_used(u64 id) {
    Login* l      = (Login*)vault_find(id);
    const f64 now = wall_ms(), was = l ? l->used : now;
    if (!l)
        return;
    l->used = now;
    if (now - was < 36e5 && now >= was)
        return;
    Book b   = {0};
    Entry* e = book_read(&b) ? entry_by_id(&b, id) : NULL;
    if (e) {
        set_moment(&b, e, F_USED, now);
        book_write(&b);
    }
    book_free(&b);
}

/**
 * Change all of an account, or add one.
 * @param id (u64) 0: a new one
 * @param origin (Str)
 * @param user (Str)
 * @param pass (Str)
 * @param note (Str)
 * @param now (u64*) its number from now on; may be NULL
 * @return (bool) false when it is locked, another account of this site has the name, or something
 * is too long
 */
bool vault_edit(u64 id, Str origin, Str user, Str pass, Str note, u64* now) {
    Book b = {0};
    if (vault_locked() || !keepable(origin, user, pass) || note.n > NOTE_LONGEST ||
        !book_read(&b)) {
        book_free(&b);
        return false;
    }
    Entry *e = id ? entry_by_id(&b, id) : NULL, *other = entry_of(&b, origin, user);
    bool ok = (e || !id) && (!other || other == e);
    if (ok && !e) {
        const f64 t        = wall_ms();
        const LoginRow row = {origin, user, pass, note, .made = t, .changed = t};
        ok                 = add_entry(&b, &row);
    } else if (ok) {
        e->f[F_ORIGIN] = origin;
        e->f[F_USER]   = user;
        e->f[F_NOTE]   = note;
        e->n           = MAX(e->n, F_NOTE + 1);
        set_pass(&b, e, pass);
    }
    const u64 is = login_id(origin, user);
    ok           = ok && book_write(&b);
    book_free(&b);
    if (ok && now)
        *now = is;
    return ok;
}

/**
 * Keep a key for one-time codes with an account, or take it away.
 * @param id (u64)
 * @param code (Str) the key or its link; empty: none
 * @return (bool) false when it is locked, or the key is none
 */
bool vault_code(u64 id, Str code) {
    Book b = {0};
    code   = str_trim(code);
    if (vault_locked() || (code.n && !otp_known(code)))
        return false;
    Entry* e        = book_read(&b) ? entry_by_id(&b, id) : NULL;
    const bool same = e && str_eq(e->f[F_CODE], code);
    if (e) {
        e->f[F_CODE] = code;
        e->n         = MAX(e->n, (int)F_CODE + 1);
    }
    const bool ok = same || (e && book_write(&b));
    book_free(&b);
    return ok;
}

/**
 * Keep that a code which goes by use has been used: the next one differs.
 * @param id (u64)
 * @param code (Str) the key or link that the code was made from
 * @return (void)
 */
void vault_code_used(u64 id, Str code) {
    Buf next = {0};
    if (otp_next(code, &next))
        vault_code(id, buf_str(&next));
    secret_free(&next);
}

/**
 * Forget the account that was removed last.
 * @return (void)
 */
static void drop_removed(void) {
    const Str line = vec_pop(&removed);
    OPENSSL_cleanse((char*)line.p, line.n);
    free((char*)line.p);
}

/**
 * Remove an account; vault_undo brings it back.
 * @param id (u64)
 * @return (bool)
 */
bool vault_remove(u64 id) {
    Book b   = {0};
    Entry* e = book_read(&b) ? entry_by_id(&b, id) : NULL;
    bool ok  = false;
    if (e) {
        Buf line    = {0};
        size_t need = 1;
        for (int i = 0; i < e->n; i++)
            need += 2 * e->f[i].n + 1;
        buf_reserve(&line, need);
        put_rec(&line, e->n, e->f);
        vec_push(&removed, str_n(str_dupz(buf_str(&line)), line.n));
        secret_free(&line);
        vec_remove(&b.logins, (size_t)(e - b.logins.p));
        ok = book_write(&b);
        if (!ok)
            drop_removed();
    }
    book_free(&b);
    return ok;
}

/**
 * Bring back the account that was removed last, unless one with its name was added since.
 * @return (bool) false when there is none, or the store does not take it: then it is kept for
 * another try
 */
bool vault_undo(void) {
    Book b     = {0};
    Buf line   = {0};
    Entry e    = {0};
    size_t pos = 0;
    if (!removed.n)
        return false;
    const Str was = vec_last(&removed);
    buf_reserve(&line, was.n + 1);
    buf_puts(&line, was);
    e.n     = next_rec(&line, &pos, e.f, F_MAX);
    bool ok = book_read(&b);
    if (ok && !entry_of(&b, e.f[F_ORIGIN], e.f[F_USER])) {
        vec_push(&b.logins, e);
        ok = book_write(&b);
    }
    book_free(&b);
    secret_free(&line);
    if (ok)
        drop_removed();
    return ok;
}

/**
 * Forget what vault_undo would bring back.
 * @return (void)
 */
void vault_forget_undo(void) {
    while (removed.n)
        drop_removed();
}

/**
 * Have a site never asked about again, or take that back.
 * @param origin (Str)
 * @param on (bool)
 * @return (bool) false when it could not be written down
 */
bool vault_never(Str origin, bool on) {
    Book b  = {0};
    bool ok = book_read(&b);
    if (ok) {
        for (size_t i = b.never.n; i-- > 0;)
            if (str_eq(b.never.p[i], origin))
                vec_remove(&b.never, i);
        if (on)
            vec_push(&b.never, origin);
        ok = book_write(&b);
    }
    book_free(&b);
    return ok;
}

/**
 * List the sites that are never asked about.
 * @param out (const char* const**) borrowed until the next change
 * @return (size_t)
 */
size_t vault_nevers(const char* const** out) {
    const size_t n = vault_state() == SECRET_OK ? nevers.n : 0;
    *out           = (const char* const*)nevers.p;
    return n;
}

/**
 * Compare a row of a file with the account that is here already.
 * @param e (Entry*)
 * @param r (const LoginRow*)
 * @param out (VaultCount*)
 * @return (void)
 */
static void meet(Entry* e, const LoginRow* r, VaultCount* out) {
    if (r->code.n && !e->f[F_CODE].n) {
        e->f[F_CODE] = r->code;
        e->n         = MAX(e->n, (int)F_CODE + 1);
        out->codes++;
    }
    if (str_eq(e->f[F_PASS], r->pass) || str_eq(e->f[F_OLD], r->pass))
        out->known++;
    else if (e->f[F_OLD].n)
        out->clash++;
    else {
        e->f[F_OLD] = r->pass;
        e->n        = MAX(e->n, (int)F_OLD + 1);
        out->differ++;
    }
}

/**
 * Add accounts from a file.
 * @param rows (const LoginRow*) with addresses of any kind
 * @param n (size_t)
 * @param out (VaultCount*)
 * @return (bool) false when nothing could be stored
 */
bool vault_add(const LoginRow* rows, size_t n, VaultCount* out) {
    Book b = {0};
    *out   = (VaultCount){0};
    if (!book_read(&b)) {
        book_free(&b);
        return false;
    }
    Map have = {0};
    char key[24];
    for (size_t i = 0; i < b.logins.n; i++) {
        const Str* f = b.logins.p[i].f;
        snprintf(key, sizeof key, "%llx", (unsigned long long)login_id(f[F_ORIGIN], f[F_USER]));
        map_set(&have, str_c(key), (void*)(i + 1));
    }
    for (size_t i = 0; i < n; i++) {
        LoginRow r = rows[i];
        Url u      = {0};
        Buf origin = {0};
        if (url_parse(r.url, NULL, &u) && str_starts(u.href, S("http")))
            url_origin(&u, &origin);
        url_free(&u);
        r.url = arena_str(&b.extra, buf_str(&origin));
        buf_free(&origin);
        snprintf(key, sizeof key, "%llx", (unsigned long long)login_id(r.url, r.user));
        const size_t at = (size_t)map_get(&have, str_c(key));
        if (!r.url.n)
            out->no_site++;
        else if (!keepable(r.url, r.user, r.pass))
            out->no_pass++;
        else if (at)
            meet(&b.logins.p[at - 1], &r, out);
        else if (add_entry(&b, &r)) {
            out->added++;
            out->codes += r.code.n > 0;
            map_set(&have, str_c(key), (void*)b.logins.n);
        } else
            out->full++;
    }
    map_free(&have);
    const bool ok = !(out->added + out->differ + out->codes) || book_write(&b);
    book_free(&b);
    return ok;
}

/**
 * Take over accounts as another device of the user has them.
 * @param rows (const LoginRow*) url is an origin; without a password the account goes
 * @param n (size_t)
 * @return (bool) false when it is locked, or could not be stored
 */
bool vault_merge(const LoginRow* rows, size_t n) {
    if (vault_locked())
        return false;
    Book b  = {0};
    bool ok = book_read(&b);
    for (size_t i = 0; ok && i < n; i++) {
        const LoginRow* r = &rows[i];
        Entry* e          = entry_of(&b, r->url, r->user);
        if (!r->pass.n) {
            if (e)
                vec_remove(&b.logins, (size_t)(e - b.logins.p));
            continue;
        }
        if (!keepable(r->url, r->user, r->pass) || r->note.n > NOTE_LONGEST)
            continue;
        if (!e && !add_entry(&b, r))
            continue;
        e            = e ? e : &vec_last(&b.logins);
        e->f[F_PASS] = r->pass;
        e->f[F_NOTE] = r->note;
        e->f[F_OLD]  = r->old;
        if (r->code.p) {
            e->f[F_CODE] = r->code;
            e->n         = MAX(e->n, (int)F_CODE + 1);
        }
        e->n = MAX(e->n, (int)F_OLD + 1);
        set_moment(&b, e, F_USED, MAX(r->used, moment(e->f[F_USED])));
        set_moment(&b, e, F_CHANGED, r->changed);
    }
    ok = ok && book_write(&b);
    book_free(&b);
    return ok;
}

typedef struct Same {
    Str pass, origin;
    Login* login;
} Same;

/**
 * Compare two logins by password.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_pass(const void* a, const void* b) {
    return str_cmp(((const Same*)a)->pass, ((const Same*)b)->pass);
}

/**
 * Tell whether two origins belong to one site, where the same password is no surprise.
 * @param a (Str)
 * @param b (Str)
 * @return (bool)
 */
static bool one_site(Str a, Str b) {
    Url x = {0}, y = {0};
    const bool same = url_parse(a, NULL, &x) && url_parse(b, NULL, &y) && url_near(&x, &y);
    url_free(&x);
    url_free(&y);
    return same;
}

/**
 * Note for the logins of one password on how many other sites it is used.
 * @param s (const Same*)
 * @param n (size_t)
 * @return (void)
 */
static void note_reuse(const Same* s, size_t n) {
    enum { LOOK = 200 };

    for (size_t i = 0; n > 1 && i < n; i++) {
        int others = 0;
        for (size_t k = 0; k < MIN(n, (size_t)LOOK); k++)
            others += k != i && !one_site(s[i].origin, s[k].origin);
        s[i].login->reused = others;
    }
}

/**
 * Find out which passwords are weak and which are used for several sites.
 * @return (void)
 */
void vault_check(void) {
    Book b = {0};
    if (!book_read(&b)) {
        book_free(&b);
        return;
    }
    VEC(Same) all = {0};
    for (size_t i = 0; i < logins.n; i++) {
        Login* l     = &logins.p[i];
        const Str* f = l->line < b.logins.n ? b.logins.p[l->line].f : NULL;
        if (!f)
            continue;
        l->weak   = pass_bits(f[F_PASS], f[F_USER], url_host_of(f[F_ORIGIN])) < PASS_WEAK;
        l->reused = 0;
        vec_push(&all, (Same){f[F_PASS], f[F_ORIGIN], l});
    }
    if (all.n)
        qsort(all.p, all.n, sizeof *all.p, by_pass);
    for (size_t i = 0, k; i < all.n; i = k) {
        for (k = i + 1; k < all.n && str_eq(all.p[k].pass, all.p[i].pass);)
            k++;
        note_reuse(&all.p[i], k - i);
    }
    vec_free(&all);
    book_free(&b);
}

/**
 * Use the passwords of a profile from now on; they are read when they are first needed.
 * @param dir (const char*) its folder
 * @return (void)
 */
void vault_open(const char* dir) {
    Buf full = {0};
    vault_close();
    if (os_full_path(dir, &full))
        folder = str_dupz(str_c(full.p));
    buf_free(&full);
}

/**
 * Forget everything that is in memory, when the profile is closed.
 * @return (void)
 */
void vault_close(void) {
    vault_forget_undo();
    secret_uncopy();
    index_drop();
    vec_free(&logins);
    vec_free(&nevers);
    vec_free(&removed);
    free(folder);
    folder     = NULL;
    tried      = false;
    open_since = 0;
}
