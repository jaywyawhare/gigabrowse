#include "autofill.h"
#include "translate.h"
#include "keeps.h"
#include "os.h"
#include "passkeys.h"
#include "marks.h"
#include "searches.h"
#include "shelf.h"
#include "vault.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#define HIST_MAX 20000
#define URL_KEEP 4096

/**
 * Append a field of a record with tab, newline and backslash escaped.
 * @param b (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void put_field(Buf* b, Str s) {
    for (size_t i = 0; i < s.n; i++)
        switch (s.p[i]) {
        case '\t':
            buf_puts(b, S("\\t"));
            break;
        case '\n':
            buf_puts(b, S("\\n"));
            break;
        case '\\':
            buf_puts(b, S("\\\\"));
            break;
        case '\0':
            break;
        default:
            buf_putc(b, s.p[i]);
        }
}

/**
 * Append a line of n fields joined by tabs.
 * @param b (Buf*)
 * @param n (int)
 * @param f (const Str*)
 * @return (void)
 */
void put_rec(Buf* b, int n, const Str* f) {
    for (int i = 0; i < n; i++) {
        if (i)
            buf_putc(b, '\t');
        put_field(b, f[i]);
    }
    buf_putc(b, '\n');
}

/**
 * Split the next line in place into at most max fields, without NUL bytes, which would end them
 * early later on; return their number, 0 at the end.
 * @param file (Buf*)
 * @param pos (size_t*)
 * @param f (Str*)
 * @param max (int)
 * @return (int)
 */
int next_rec(Buf* file, size_t* pos, Str* f, int max) {
    while (*pos < file->n) {
        char *p = file->p + *pos, *e = memchr(p, '\n', file->n - *pos);
        if (!e)
            e = file->p + file->n;
        *pos = (size_t)(e - file->p) + 1;
        if (p == e)
            continue;
        int n   = 0;
        char *w = p, *start = p;
        for (; p <= e; p++) {
            if (p == e || *p == '\t') {
                if (n < max)
                    f[n++] = str_n(start, (size_t)(w - start));
                if (p == e)
                    break;
                start = w = p + 1;
            } else if (*p == '\\' && p + 1 < e && p[1]) {
                p++;
                *w++ = *p == 't' ? '\t' : *p == 'n' ? '\n' : *p;
            } else if (*p)
                *w++ = *p;
        }
        return n;
    }
    return 0;
}

/**
 * Parse a number; 0 when it is not a finite one.
 * @param s (Str)
 * @return (f64)
 */
f64 to_num(Str s) {
    char t[40];
    size_t n = MIN(s.n, sizeof t - 1);
    if (n)
        memcpy(t, s.p, n);
    t[n]  = 0;
    f64 v = strtod(t, NULL);
    return isfinite(v) ? v : 0;
}

/**
 * Parse a moment in wall_ms, clamped to the years that a calendar can show.
 * @param s (Str)
 * @return (f64)
 */
f64 to_wall_ms(Str s) { return CLAMP(to_num(s), 0, 253402214400000.0); }

/**
 * Parse an integer, clamped to two billion either way.
 * @param s (Str)
 * @return (int)
 */
static int to_int(Str s) { return (int)CLAMP(to_num(s), -2e9, 2e9); }

/**
 * Read an id that sync.h gives.
 * @param s (Str) hexadecimal digits
 * @return (u64) 0 for none
 */
u64 id_of(Str s) {
    u64 v = 0;
    for (size_t i = 0; i < s.n && i < 16 && ch_hex(s.p[i]) >= 0; i++)
        v = v << 4 | (u64)ch_hex(s.p[i]);
    return v;
}

/**
 * Append a line with an id, unless there is none.
 * @param b (Buf*)
 * @param name (Str)
 * @param id (u64)
 * @return (void)
 */
static void put_id(Buf* b, Str name, u64 id) {
    char t[20];
    snprintf(t, sizeof t, "%llx", (unsigned long long)id);
    if (id)
        put_rec(b, 2, (Str[]){name, str_c(t)});
}

/**
 * Write a number without decimals, at most 1e18 either way, to t, which has 32 bytes; return it.
 * @param t (char*)
 * @param v (f64)
 * @return (Str)
 */
static Str num_str(char* t, f64 v) {
    return str_n(t, (size_t)snprintf(t, 32, "%.0f", CLAMP(v, -1e18, 1e18)));
}

/**
 * Return the path of a file in the profile directory; the caller frees it.
 * @param p (const Profile*)
 * @param name (const char*)
 * @return (char*)
 */
static char* path_in(const Profile* p, const char* name) {
    Buf b = {0};
    buf_printf(&b, "%s/%s", p->dir, name);
    buf_putc(&b, 0);
    return b.p;
}

/**
 * Read a file of the profile; false when there is none or the profile is in memory only.
 * @param p (const Profile*)
 * @param name (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
bool load_file(const Profile* p, const char* name, Buf* out) {
    if (!p->dir)
        return false;
    char* f = path_in(p, name);
    bool ok = file_read_own(f, out);
    if (!ok && errno != ENOENT)
        saving_unread();
    free(f);
    return ok;
}

/**
 * Replace a file of the profile atomically, by renaming; a failure is logged.
 * @param p (const Profile*)
 * @param name (const char*)
 * @param data (Str)
 * @return (bool) false when it could not be written; the old one is still there
 */
static bool save_file(const Profile* p, const char* name, Str data) {
    if (!p->dir)
        return true;
    char* to = path_in(p, name);

    const bool ok = file_replace(to, data, true);
    const int why = ok ? 0 : errno;
    if (!ok)
        LOGW("shell", "could not save %s: %s", to, strerror(why));
    saving_done(name, why);
    free(to);
    return ok;
}

/**
 * Return the path of a file of the profile, which is on disk.
 * @param p (const Profile*)
 * @param name (const char*)
 * @return (char*) the caller frees it
 */
char* profile_path(const Profile* p, const char* name) { return path_in(p, name); }

/**
 * Read a file of the profile.
 * @param p (const Profile*)
 * @param name (const char*)
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool profile_read(const Profile* p, const char* name, Buf* out) { return load_file(p, name, out); }

/**
 * Replace a file of the profile, or leave the old one as it is.
 * @param p (const Profile*)
 * @param name (const char*)
 * @param data (Str)
 * @return (bool) false when it could not be written
 */
bool profile_write(const Profile* p, const char* name, Str data) {
    return save_file(p, name, data);
}

/**
 * Return the default profile directory; the caller frees it.
 * @return (char*)
 */
char* profile_default_dir(void) { return str_dupz(str_c(os_folder(OS_DATA))); }

/**
 * Return the history entry of a URL, or NULL.
 * @param p (const Profile*)
 * @param url (Str)
 * @return (HistEnt*)
 */
static HistEnt* hist_find(const Profile* p, Str url) { return map_get(&p->hist_ix, url); }

/**
 * Return the history entry of a URL, creating an empty one.
 * @param p (Profile*)
 * @param url (Str)
 * @return (HistEnt*)
 */
static HistEnt* hist_get(Profile* p, Str url) {
    HistEnt* h = hist_find(p, url);
    if (!h) {
        h        = xcalloc(1, sizeof *h);
        h->url   = str_dupz(url);
        h->title = str_dupz(S(""));
        vec_push(&p->hist, h);
        map_set(&p->hist_ix, url, h);
    }
    return h;
}

/**
 * Free a history entry.
 * @param h (HistEnt*)
 * @return (void)
 */
static void hist_ent_free(HistEnt* h) {
    free(h->url);
    free(h->title);
    free(h);
}

/**
 * Replace an owned C string by a copy of s, which may point into it.
 * @param d (char**)
 * @param s (Str)
 * @return (void)
 */
static void set_str(char** d, Str s) {
    char* n = str_dupz(s);
    free(*d);
    *d = n;
}

/**
 * Give a history entry another title.
 * @param h (HistEnt*)
 * @param title (Str)
 * @return (void)
 */
static void set_title(HistEnt* h, Str title) {
    set_str(&h->title, title);
    h->pairs = (Pairs){0};
}

/**
 * Append a record of n fields to the history file.
 * @param p (Profile*)
 * @param f (const Str*)
 * @param n (int)
 * @return (void)
 */
static void hist_log(Profile* p, const Str* f, int n) {
    if (!p->dir)
        return;
    if (p->hist_fd < 0) {
        char* path = path_in(p, "history");
        p->hist_fd = os_open(path, OS_WRITE | OS_CREATE | OS_APPEND | OS_NOFOLLOW);
        if (p->hist_fd < 0)
            saving_done("history", errno);
        free(path);
    }
    if (p->hist_fd < 0)
        return;
    Buf b = {0};
    put_rec(&b, n, f);
    OsStat was;
    const bool known = os_stat_fd(p->hist_fd, &was);
    if (!os_write(p->hist_fd, b.p, b.n)) {
        const int why = errno;
        LOGW("shell", "history: %s", strerror(why));
        saving_done("history", why);
        if (known)
            os_cut(p->hist_fd, was.size);
    }
    buf_free(&b);
    p->hist_lines++;
}

/**
 * Order history entries for qsort, oldest visit first.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_last(const void* a, const void* b) {
    f64 x = (*(HistEnt* const*)a)->last, y = (*(HistEnt* const*)b)->last;
    return x < y ? -1 : x > y;
}

/**
 * Drop the oldest entries beyond HIST_MAX and write the history file anew.
 * @param p (Profile*)
 * @return (void)
 */
static void hist_compact(Profile* p) {
    qsort(p->hist.p, p->hist.n, sizeof *p->hist.p, by_last);
    size_t drop = p->hist.n > HIST_MAX ? p->hist.n - HIST_MAX : 0;
    for (size_t i = 0; i < drop; i++) {
        map_del(&p->hist_ix, str_c(p->hist.p[i]->url));
        hist_ent_free(p->hist.p[i]);
    }
    if (drop) {
        memmove(p->hist.p, p->hist.p + drop, (p->hist.n - drop) * sizeof *p->hist.p);
        p->hist.n -= drop;
    }
    Buf b = {0};
    for (size_t i = 0; i < p->hist.n; i++) {
        HistEnt* h = p->hist.p[i];
        char t[3][32];
        put_rec(&b, 6,
                (Str[]){S("e"), str_c(h->url), str_c(h->title), num_str(t[0], h->last),
                        num_str(t[1], h->visits), num_str(t[2], h->typed)});
    }
    if (p->hist_fd >= 0) {
        os_close(p->hist_fd);
        p->hist_fd = -1;
    }
    save_file(p, "history", buf_str(&b));
    buf_free(&b);
    p->hist_lines  = p->hist.n;
    p->hist_scraps = false;
}

/**
 * Write the whole history, after a line of it could not be written.
 * @param p (Profile*)
 * @return (void)
 */
void profile_save_history(Profile* p) {
    p->hist_gen++;
    hist_compact(p);
}

/**
 * Read the history file, compacting it when most of it is stale.
 * @param p (Profile*)
 * @return (void)
 */
static void hist_load(Profile* p) {
    Buf b = {0};
    Str f[6];
    size_t pos = 0;
    int n;
    if (!load_file(p, "history", &b))
        return;
    while ((n = next_rec(&b, &pos, f, 6)) > 0) {
        p->hist_lines++;
        if (n < 2 || !f[0].n || !f[1].n)
            continue;
        switch (f[0].p[0]) {
        case 'e':
            if (n == 6) {
                HistEnt* h = hist_get(p, f[1]);
                set_title(h, f[2]);
                h->last   = to_wall_ms(f[3]);
                h->visits = (u32)MAX(0, to_int(f[4]));
                h->typed  = (u32)MAX(0, to_int(f[5]));
            }
            break;
        case 'v':
            if (n >= 4) {
                HistEnt* h = hist_get(p, f[1]);
                h->last    = to_wall_ms(f[2]);
                h->visits++;
                if (to_int(f[3]))
                    h->typed++;
            }
            break;
        case 't':
            if (n >= 3) {
                HistEnt* h = hist_find(p, f[1]);
                if (h)
                    set_title(h, f[2]);
            }
            break;
        case 'd':
            profile_forget(p, f[1]);
            p->hist_scraps = true;
            break;
        default:
            break;
        }
    }
    const bool cut = b.n && b.p[b.n - 1] != '\n';
    buf_free(&b);
    if (cut || p->hist_scraps || p->hist_lines > 2 * p->hist.n + 200 || p->hist.n > HIST_MAX)
        hist_compact(p);
}

/**
 * Tell whether visits to a URL are recorded: http(s) and file, up to URL_KEEP bytes.
 * @param url (Str)
 * @return (bool)
 */
static bool remembered(Str url) {
    return url.n && url.n <= URL_KEEP && (url_of_web(url) || str_starts(url, S("file://")));
}

/**
 * Count a visit, unless it is a private one; typed tells that the user entered the address.
 * @param p (Profile*)
 * @param url (Str)
 * @param title (Str)
 * @param typed (bool)
 * @return (void)
 */
void profile_visit(Profile* p, Str url, Str title, bool typed) {
    if (p->incognito || !remembered(url))
        return;
    HistEnt* h = hist_get(p, url);
    h->visits++;
    h->last = wall_ms();
    if (typed)
        h->typed++;
    char t[32];
    hist_log(p, (Str[]){S("v"), url, num_str(t, h->last), typed ? S("1") : S("0")}, 4);
    p->hist_gen++;
    if (title.n)
        profile_set_title(p, url, title);
    if (p->hist.n > HIST_MAX + HIST_MAX / 10 || p->hist_scraps)
        hist_compact(p);
}

/**
 * Set the title of a page that is in the history, up to 500 bytes.
 * @param p (Profile*)
 * @param url (Str)
 * @param title (Str)
 * @return (void)
 */
void profile_set_title(Profile* p, Str url, Str title) {
    HistEnt* h = hist_find(p, url);
    title      = str_sub(title, 0, 500);
    if (!h || str_eq(str_c(h->title), title))
        return;
    set_title(h, title);
    p->hist_gen++;
    hist_log(p, (Str[]){S("t"), url, title}, 3);
}

/**
 * Return the title of a page as the history has it, or nothing.
 * @param p (const Profile*)
 * @param url (Str)
 * @return (Str)
 */
Str profile_title(const Profile* p, Str url) {
    const HistEnt* h = hist_find(p, url);
    return h ? str_c(h->title) : S("");
}

static bool loading;

/**
 * Add pages of another browser that are not in the history yet; it still keeps only the latest.
 * @param p (Profile*)
 * @param v (const HistEnt*)
 * @param n (size_t)
 * @param known (size_t*) how many were there already
 * @return (size_t) how many were added and kept
 */
size_t profile_add_history(Profile* p, const HistEnt* v, size_t n, size_t* known) {
    size_t added = 0;
    bool* fresh  = xcalloc(n + 1, sizeof *fresh);
    for (size_t i = 0; i < n; i++) {
        Str url = str_c(v[i].url);
        if (hist_find(p, url))
            ++*known;
        else if (remembered(url)) {
            HistEnt* h = hist_get(p, url);
            set_title(h, str_c(v[i].title));
            h->last   = v[i].last;
            h->visits = v[i].visits;
            h->typed  = v[i].typed;
            fresh[i]  = true;
        }
    }
    p->hist_gen++;
    if (n)
        hist_compact(p);
    for (size_t i = 0; i < n; i++)
        added += fresh[i] && hist_find(p, str_c(v[i].url));
    free(fresh);
    return added;
}

/**
 * Take over visits that were made on another device of the user.
 * @param p (Profile*)
 * @param v (const HistEnt*)
 * @param n (size_t)
 * @return (void)
 */
void profile_merge_history(Profile* p, const HistEnt* v, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (!remembered(str_c(v[i].url)))
            continue;
        HistEnt* h = hist_get(p, str_c(v[i].url));
        if (v[i].last >= h->last || !*h->title)
            set_title(h, str_c(v[i].title));
        h->last   = MAX(h->last, v[i].last);
        h->visits = MAX(h->visits, v[i].visits);
        h->typed  = MAX(h->typed, v[i].typed);
    }
    p->hist_gen++;
    if (n)
        hist_compact(p);
}

/**
 * Remove a page from the history.
 * @param p (Profile*)
 * @param url (Str)
 * @return (void)
 */
void profile_forget(Profile* p, Str url) {
    HistEnt* h = hist_find(p, url);
    if (!h)
        return;
    p->hist_gen++;
    if (!loading) {
        hist_log(p, (Str[]){S("d"), url}, 2);
        p->hist_scraps = true;
    }
    map_del(&p->hist_ix, url);
    for (size_t i = 0; i < p->hist.n; i++)
        if (p->hist.p[i] == h) {
            vec_remove(&p->hist, i);
            break;
        }
    hist_ent_free(h);
}

/**
 * Free the icons that are kept as data: URLs.
 * @param p (Profile*)
 * @return (void)
 */
void profile_icon_urls_clear(Profile* p) {
    for (size_t i = 0; i < p->icon_urls.cap; i++)
        if (p->icon_urls.ents[i].used)
            free(p->icon_urls.ents[i].val);
    map_free(&p->icon_urls);
    p->icon_urls = (Map){0};
}

/**
 * Free the icons held in memory.
 * @param p (Profile*)
 * @return (void)
 */
static void icons_clear(Profile* p) {
    profile_icon_urls_clear(p);
    for (size_t i = 0; i < p->icons.cap; i++)
        if (p->icons.ents[i].used && p->icons.ents[i].val)
            surface_free(p->icons.ents[i].val);
    map_free(&p->icons);
    p->icons = (Map){0};
}

/**
 * Erase the history and all site icons, in memory and on disk.
 * @param p (Profile*)
 * @return (void)
 */
void profile_clear_history(Profile* p) {
    for (size_t i = 0; i < p->hist.n; i++)
        hist_ent_free(p->hist.p[i]);
    vec_free(&p->hist);
    map_free(&p->hist_ix);
    p->hist_ix = (Map){0};
    if (p->hist_fd >= 0) {
        os_close(p->hist_fd);
        p->hist_fd = -1;
    }
    save_file(p, "history", S(""));
    p->hist_lines = 0;
    p->hist_gen++;
    if (p->set.unlisted.n) {
        map_free(&p->set.unlisted);
        p->set.unlisted = (Map){0};
        profile_save_settings(p);
    }
    icons_clear(p);
    if (!p->dir)
        return;
    char* d    = path_in(p, "icons");
    OsDir* dir = os_dir_open(d);
    for (const char* name; (name = os_dir_next(dir));)
        if (str_ends(str_c(name), S(".png"))) {
            Buf file = {0};
            buf_printf(&file, "%s/%s", d, name);
            buf_putc(&file, 0);
            os_remove(file.p);
            buf_free(&file);
        }
    os_dir_close(dir);
    free(d);
}

static char* icon_path(const Profile* p, Str host);

/**
 * Delete the icon files of the sites of removed pages that no page of the history, no bookmark and
 * nothing in the archive needs any more.
 * @param p (Profile*)
 * @param gone (const HistList*) only their addresses count
 * @return (void)
 */
void profile_forget_icons(Profile* p, const HistList* gone) {
    if (!p->dir)
        return;
    Map done = {0};
    if (p == &app.prof)
        archive_sites(&done);
    for (size_t i = 0; i < p->hist.n; i++)
        map_set(&done, url_site_of(str_c(p->hist.p[i]->url)), NULL);
    for (size_t i = 0; i < p->marks.n; i++)
        map_set(&done, url_site_of(str_c(p->marks.p[i].url)), NULL);
    for (size_t i = 0; i < gone->n; i++) {
        Str url = str_c(gone->p[i]->url), host = url_site_of(url);
        if (!host.n || map_has(&done, host))
            continue;
        map_set(&done, host, NULL);
        profile_icon(p, url);
        char* file = icon_path(p, host);
        os_remove(file);
        free(file);
    }
    map_free(&done);
}

/**
 * Take the pages that pick chooses out of the history, on disk too, and append them to out.
 * @param p (Profile*)
 * @param pick (bool (*)(const HistEnt*, void*))
 * @param ud (void*)
 * @param out (HistList*) for profile_restore or hist_list_free
 * @return (void)
 */
void profile_forget_where(Profile* p, bool (*pick)(const HistEnt*, void*), void* ud,
                          HistList* out) {
    size_t kept = 0, before = out->n;
    for (size_t i = 0; i < p->hist.n; i++) {
        HistEnt* h = p->hist.p[i];
        if (!pick(h, ud)) {
            p->hist.p[kept++] = h;
            continue;
        }
        map_del(&p->hist_ix, str_c(h->url));
        vec_push(out, h);
    }
    p->hist.n = kept;
    if (out->n == before)
        return;
    p->hist_gen++;
    hist_compact(p);
    profile_forget_icons(p, out);
}

/**
 * Put pages back into the history; one that was visited again meanwhile keeps the later visit.
 * @param p (Profile*)
 * @param l (HistList*) empty afterwards
 * @return (void)
 */
void profile_restore(Profile* p, HistList* l) {
    Map done = {0};
    for (size_t i = 0; i < l->n; i++) {
        HistEnt *old = l->p[i], *h = hist_get(p, str_c(old->url));
        h->visits += old->visits;
        h->typed += old->typed;
        if (old->last > h->last)
            h->last = old->last;
        if (!*h->title)
            set_title(h, str_c(old->title));
        Str host = url_site_of(str_c(h->url));
        if (map_has(&done, host))
            continue;
        map_set(&done, host, NULL);
        const Surface* icon = profile_icon(p, str_c(h->url));
        if (icon)
            profile_set_icon(p, str_c(h->url), icon);
    }
    map_free(&done);
    hist_list_free(l);
    p->hist_gen++;
    hist_compact(p);
}

/**
 * Free pages that were taken out of the history.
 * @param l (HistList*)
 * @return (void)
 */
void hist_list_free(HistList* l) {
    for (size_t i = 0; i < l->n; i++)
        hist_ent_free(l->p[i]);
    vec_free(l);
}

/**
 * Return the index of the bookmark for a URL, or -1; never that of a folder.
 * @param p (const Profile*)
 * @param url (Str)
 * @return (int)
 */
int profile_mark_find(const Profile* p, Str url) {
    for (size_t i = 0; url.n && i < p->marks.n; i++)
        if (str_eq(str_c(p->marks.p[i].url), url))
            return (int)i;
    return -1;
}

/**
 * Add a bookmark at index `at`, -1 for the end, and save.
 * @param p (Profile*)
 * @param url (Str)
 * @param title (Str)
 * @param at (int)
 * @return (void)
 */
void profile_mark_add(Profile* p, Str url, Str title, int at) {
    if (!url.n)
        return;
    Bookmark m = {str_dupz(url), str_dupz(title.n ? title : url), 0, false, 0};
    size_t i   = at < 0 || (size_t)at > p->marks.n ? p->marks.n : (size_t)at;
    vec_insert(&p->marks, i, m);
    profile_save_marks(p);
}

/**
 * Remove bookmark i and save.
 * @param p (Profile*)
 * @param i (int)
 * @return (void)
 */
void profile_mark_del(Profile* p, int i) {
    if (i < 0 || (size_t)i >= p->marks.n)
        return;
    free(p->marks.p[i].url);
    free(p->marks.p[i].title);
    vec_remove(&p->marks, (size_t)i);
    profile_save_marks(p);
}

/**
 * Write the bookmarks file.
 * @param p (Profile*)
 * @return (void)
 */
void profile_save_marks(Profile* p) {
    Buf b = {0};
    p->marks_gen++;
    for (size_t i = 0; i < p->marks.n; i++) {
        const Bookmark* m = &p->marks.p[i];
        const bool plain  = *m->url && !m->level;
        char level[32], id[20];
        snprintf(id, sizeof id, "%llx", (unsigned long long)m->id);
        put_rec(&b,
                m->id   ? 5
                : plain ? 2
                        : 4,
                (Str[]){str_c(m->url), str_c(m->title), num_str(level, m->level),
                        m->shut ? S("1") : S("0"), str_c(id)});
    }
    keeps_before(p);
    save_file(p, "bookmarks", buf_str(&b));
    buf_free(&b);
    if (p == &app.prof)
        private_share_marks();
}

/**
 * Append how sites are to look: a line with the style of each, and one for each hidden element.
 * @param b (Buf*)
 * @param boosts (const Map*)
 * @return (void)
 */
static void put_boosts(Buf* b, const Map* boosts) {
    for (size_t i = 0; i < boosts->cap; i++) {
        const MapEnt* e = &boosts->ents[i];
        if (!e->used)
            continue;
        const Boost* k = e->val;
        char t[32];
        boost_line(k, t);
        put_rec(b, 3, (Str[]){S("style"), e->key, str_c(t)});
        for (size_t j = 0; j < k->hidden.n; j++)
            put_rec(b, 3, (Str[]){S("hide"), e->key, str_c(k->hidden.p[j])});
    }
}

/**
 * Append the choice of a shortcut to the settings.
 * @param ud (void*) Buf*
 * @param id (Str)
 * @param combo (Str)
 * @return (void)
 */
static void put_keys(void* ud, Str id, Str combo) {
    put_rec(ud, 3, (Str[]){S("shortcut"), id, combo});
}

/**
 * Write which shortcuts the user chose.
 * @param b (Buf*)
 * @param s (const Settings*)
 * @return (void)
 */
static void put_shortcuts(Buf* b, const Settings* s) {
    if (s->keys == KEYS_SIDEBAR)
        put_rec(b, 2, (Str[]){S("shortcuts"), S("arc")});
    if (s->keys_asked)
        put_rec(b, 2, (Str[]){S("shortcuts-asked"), S("1")});
    keys_save(s, put_keys, b);
}

/**
 * Append where links from other programs open, and the key and the size of the quick window.
 * @param b (Buf*)
 * @param s (const Settings*)
 * @return (void)
 */
static void put_links(Buf* b, const Settings* s) {
    char w[32], h[32];
    put_rec(b, 2, (Str[]){S("links"), s->links == LINK_QUICK ? S("quick") : S("window")});
    put_rec(b, 2, (Str[]){S("quick-key"), str_c(s->quick_key)});
    put_rec(b, 3, (Str[]){S("quick-size"), num_str(w, s->quick_w), num_str(h, s->quick_h)});
    for (size_t i = 0; i < s->rules.n; i++) {
        Buf line = {0};
        link_line(&s->rules.p[i], &line);
        put_rec(b, 3, (Str[]){S("link"), str_c(s->rules.p[i].what), buf_str(&line)});
        buf_free(&line);
    }
}

/**
 * Apply one line of the settings file about links from other programs and the quick window.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void links_load(Settings* s, const Str* f, int n) {
    QuickKey k;
    if (n == 2 && str_eq(f[0], S("links")))
        s->links = str_eq(f[1], S("quick")) ? LINK_QUICK : LINK_WINDOW;
    else if (n == 2 && str_eq(f[0], S("quick-key")) && !quick_key_read(f[1], &k))
        quick_key_write(&k, s->quick_key);
    else if (n == 3 && str_eq(f[0], S("quick-size"))) {
        s->quick_w = (f32)CLAMP(to_int(f[1]), 420, 4000);
        s->quick_h = (f32)CLAMP(to_int(f[2]), 240, 4000);
    } else if (n == 3)
        link_load(s, f);
}

/**
 * Write what a space has beyond a name and a color, in lines that older versions pass over.
 * @param b (Buf*)
 * @param i (int)
 * @param s (const Space*)
 * @return (void)
 */
static void put_space(Buf* b, int i, const Space* s) {
    char t[2][32];
    if (s->jar)
        put_rec(b, 3, (Str[]){S("space-jar"), num_str(t[0], i), num_str(t[1], s->jar)});
    if (s->color2)
        put_rec(b, 3, (Str[]){S("space-blend"), num_str(t[0], i), num_str(t[1], s->color2)});
    if (*s->icon)
        put_rec(b, 3, (Str[]){S("space-icon"), num_str(t[0], i), str_c(s->icon)});
    if (s->lock)
        put_rec(b, 3, (Str[]){S("space-lock"), num_str(t[0], i), num_str(t[1], s->lock)});
    if (s->id) {
        snprintf(t[1], sizeof t[1], "%llx", (unsigned long long)s->id);
        put_rec(b, 3, (Str[]){S("space-id"), num_str(t[0], i), str_c(t[1])});
    }
}

/**
 * Write the spaces, the favorites and the number of the last sign-ins.
 * @param b (Buf*)
 * @param s (const Settings*)
 * @return (void)
 */
static void put_spaces(Buf* b, const Settings* s) {
    char t[32];
    for (size_t i = 0; i < s->spaces.n; i++)
        put_rec(b, 3,
                (Str[]){S("space"), str_c(s->spaces.p[i].name), num_str(t, s->spaces.p[i].color)});
    for (size_t i = 0; i < s->spaces.n; i++)
        put_space(b, (int)i, &s->spaces.p[i]);
    for (size_t i = 0; i < s->favs.n; i++) {
        const Fav* f = &s->favs.p[i];
        Buf at       = {0};
        buf_printf(&at, "%d %s", f->jar, f->url);
        put_rec(b, 3, (Str[]){S("fav"), buf_str(&at), str_c(f->title)});
        buf_free(&at);
    }
    if (s->jar_top)
        put_rec(b, 3, (Str[]){S("jar-top"), S("0"), num_str(t, s->jar_top)});
}

/**
 * Apply one line about a space that was read before.
 * @param s (Settings*)
 * @param f (const Str*) key, place of the space and value
 * @return (void)
 */
static void space_setting_load(Settings* s, const Str* f) {
    int i = to_int(f[1]);
    if (str_eq(f[0], S("fav")) && str_find_ch(f[1], ' ') > 0)
        fav_push(s, str_sub(f[1], (size_t)str_find_ch(f[1], ' ') + 1, f[1].n), f[2],
                 CLAMP(to_int(f[1]), -1, 100000000));
    if (str_eq(f[0], S("jar-top")))
        s->jar_top = CLAMP(to_int(f[2]), 0, 100000000);
    if (i < 0 || (size_t)i >= s->spaces.n)
        return;
    if (str_eq(f[0], S("space-jar")))
        s->spaces.p[i].jar = CLAMP(to_int(f[2]), 0, 100000000);
    else if (str_eq(f[0], S("space-blend")))
        s->spaces.p[i].color2 = (u8)CLAMP(to_int(f[2]), 0, SPACE_COLORS - 1);
    else if (str_eq(f[0], S("space-icon")))
        look_clean(f[2], s->spaces.p[i].icon);
    else if (str_eq(f[0], S("space-lock")))
        s->spaces.p[i].lock = (u16)CLAMP(to_int(f[2]), 0, LOCK_MAX);
    else if (str_eq(f[0], S("space-id")))
        s->spaces.p[i].id = id_of(f[2]);
}

/**
 * Write what the user chose about passwords, forms and spelling.
 * @param b (Buf*)
 * @param s (const Settings*)
 * @return (void)
 */
static void put_vault(Buf* b, const Settings* s) {
    char t[32];
    put_rec(b, 2, (Str[]){S("passwords-offer"), s->vault_offer ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("passwords-lock"), num_str(t, s->vault_lock)});
    put_rec(b, 2, (Str[]){S("password-length"), num_str(t, s->gen_length)});
    put_rec(b, 2, (Str[]){S("password-kinds"), num_str(t, s->gen_kinds)});
    put_rec(b, 2, (Str[]){S("password-plain"), s->gen_plain ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("spelling"), s->spelling ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("language"), str_c(s->language)});
    put_rec(b, 2, (Str[]){S("keep-copies"), s->keep_copies ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("keep-told"), s->keep_told ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("autofill"), s->autofill ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("handoff"), s->handoff ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("autofill-keep"), s->autofill_keep ? S("1") : S("0")});
}

/**
 * Write the zoom levels.
 * @param b (Buf*)
 * @param zoom (const Map*)
 * @return (void)
 */
static void put_zoom(Buf* b, const Map* zoom) {
    for (size_t i = 0; i < zoom->cap; i++) {
        const MapEnt* e = &zoom->ents[i];
        char t[32];
        if (e->used)
            put_rec(b, 3, (Str[]){S("zoom"), e->key, num_str(t, (f64)(uintptr_t)e->val)});
    }
}

/**
 * Write what the user chose about dangerous sites and those that follow the user around.
 * @param b (Buf*)
 * @param s (const Settings*)
 * @return (void)
 */
static void put_guards(Buf* b, const Settings* s) {
    put_rec(b, 2, (Str[]){S("follow"), s->no_follow ? S("0") : S("1")});
    if (s->webgpu)
        put_rec(b, 2, (Str[]){S("webgpu"), S("1")});
    if (s->dns[0])
        put_rec(b, 2, (Str[]){S("dns"), str_c(s->dns)});
    if (s->dns_past[0])
        put_rec(b, 2, (Str[]){S("dns-past"), str_c(s->dns_past)});
    if (s->proxy[0])
        put_rec(b, 2, (Str[]){S("proxy"), str_c(s->proxy)});
    for (size_t i = 0; i < s->jar_proxies.cap; i++)
        if (s->jar_proxies.ents[i].used)
            put_rec(b, 3,
                    (Str[]){S("proxy-jar"), s->jar_proxies.ents[i].key,
                            str_c(s->jar_proxies.ents[i].val)});
    if (s->translate_url[0])
        put_rec(b, 2, (Str[]){S("translate"), str_c(s->translate_url)});
    if (s->translate_agreed[0])
        put_rec(b, 2, (Str[]){S("translate-agreed"), str_c(s->translate_agreed)});
    put_rec(b, 2, (Str[]){S("danger"), s->danger ? S("1") : S("0")});
    if (s->only_encrypted)
        put_rec(b, 2, (Str[]){S("only-encrypted"), S("1")});
    put_rec(b, 2, (Str[]){S("danger-lists"), s->danger_fresh ? S("1") : S("0")});
    put_rec(b, 2, (Str[]){S("filter-lists"), s->lists_fresh ? S("1") : S("0")});
    for (size_t i = 0; i < s->list_extras.cap; i++)
        if (s->list_extras.ents[i].used)
            put_rec(b, 2, (Str[]){S("filter-extra"), s->list_extras.ents[i].key});
    for (size_t i = 0; i < s->trusted.cap; i++)
        if (s->trusted.ents[i].used)
            put_rec(b, 2, (Str[]){S("trusted"), s->trusted.ents[i].key});
}

/**
 * Write where the small window for video was left.
 * @param b (Buf*)
 * @param r (Rect) empty until there was one
 * @return (void)
 */
static void put_pip(Buf* b, Rect r) {
    char at[4][32];
    if (r.w > 0)
        put_rec(b, 5,
                (Str[]){S("pip"), num_str(at[0], r.x), num_str(at[1], r.y), num_str(at[2], r.w),
                        num_str(at[3], r.h)});
}

/**
 * Write the settings as their file has them, zoom levels included.
 * @param p (const Profile*)
 * @param out (Buf*) empty
 * @return (void)
 */
void profile_settings_text(const Profile* p, Buf* out) {
    Buf b = {0};
    char t[32], wish[PRINT_WISH_MAX];
    const int engine = p->set.engine < nsearch_engines ? p->set.engine : 0;
    put_rec(&b, 2, (Str[]){S("search"), str_c(search_engines[engine].name)});
    put_rec(&b, 2, (Str[]){S("bookmarks-bar"), p->set.bookmarks_bar ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("restore"), p->set.restore ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("same-tabs"), p->set.same_tabs ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("theme"), num_str(t, p->set.theme)});
    put_rec(&b, 2, (Str[]){S("sidebar"), p->set.sidebar ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("side-hidden"), p->set.side_hidden ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("side-width"), num_str(t, p->set.side_w)});
    put_rec(&b, 2, (Str[]){S("block"), p->set.block ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("tab-recent"), p->set.tab_recent ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("text-size"), num_str(t, p->set.text)});
    put_rec(&b, 2, (Str[]){S("reader-theme"), num_str(t, p->set.reader_theme)});
    put_rec(&b, 2, (Str[]){S("reader-size"), num_str(t, p->set.reader_size)});
    put_rec(&b, 2, (Str[]){S("reader-font"), p->set.reader_sans ? S("sans") : S("serif")});
    put_spaces(&b, &p->set);
    put_rec(&b, 2, (Str[]){S("sleep"), num_str(t, p->set.sleep)});
    put_rec(&b, 2, (Str[]){S("dl-at-once"), num_str(t, p->set.dl_at_once)});
    put_rec(&b, 2, (Str[]){S("dl-speed"), num_str(t, p->set.dl_speed)});
    if (p->set.save_energy)
        put_rec(&b, 2, (Str[]){S("save-energy"), num_str(t, p->set.save_energy)});
    print_wish_write(&p->set.print, wish);
    put_rec(&b, 2, (Str[]){S("print"), str_c(wish)});
    put_rec(&b, 2, (Str[]){S("archive"), num_str(t, p->set.archive)});
    put_rec(&b, 2, (Str[]){S("tidy-after"), num_str(t, p->set.tidy_after)});
    if (p->set.phones)
        put_rec(&b, 2, (Str[]){S("phones"), S("1")});
    if (p->set.agents)
        put_rec(&b, 2, (Str[]){S("agents"), S("1")});
    put_rec(&b, 2, (Str[]){S("updates"), num_str(t, p->set.updates)});
    if (p->set.stays)
        put_rec(&b, 2, (Str[]){S("stays"), S("1")});
    for (size_t i = 0; i < p->set.awake.cap; i++)
        if (p->set.awake.ents[i].used)
            put_rec(&b, 2, (Str[]){S("awake"), p->set.awake.ents[i].key});
    for (size_t i = 0; i < p->set.unblocked.cap; i++)
        if (p->set.unblocked.ents[i].used)
            put_rec(&b, 2, (Str[]){S("unblocked"), p->set.unblocked.ents[i].key});
    put_vault(&b, &p->set);
    put_rec(&b, 2, (Str[]){S("compact"), p->set.compact ? S("1") : S("0")});
    put_rec(&b, 2, (Str[]){S("clock"), p->set.clock ? S("1") : S("0")});
    for (size_t i = 0; i < p->set.pins.n; i++)
        put_rec(&b, 3,
                (Str[]){S("start-pin"), str_c(p->set.pins.p[i].url),
                        num_str(t, p->set.pins.p[i].slot)});
    for (size_t i = 0; i < p->set.unlisted.cap; i++)
        if (p->set.unlisted.ents[i].used)
            put_rec(&b, 2, (Str[]){S("start-without"), p->set.unlisted.ents[i].key});
    put_links(&b, &p->set);
    put_boosts(&b, &p->set.boosts);
    put_shortcuts(&b, &p->set);
    put_guards(&b, &p->set);
    put_zoom(&b, &p->zoom);
    searches_store(&p->set, &b);
    put_pip(&b, p->set.pip);
    *out = b;
}

/**
 * Write the settings file.
 * @param p (Profile*)
 * @return (void)
 */
void profile_save_settings(Profile* p) {
    Buf b = {0};
    p->set_gen++;
    profile_settings_text(p, &b);
    save_file(p, "settings", buf_str(&b));
    buf_free(&b);
    if (p == &app.prof)
        private_share_settings();
}

/**
 * Apply one line of the settings file about the start page or the density of the sidebar.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void start_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("compact")))
        s->compact = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("clock")))
        s->clock = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("start-without")) && f[1].n)
        map_set(&s->unlisted, f[1], (void*)1);
    else if (n == 3 && str_eq(f[0], S("start-pin")) && remembered(f[1]) && s->pins.n < START_MAX)
        vec_push(&s->pins, (StartPin){str_dupz(f[1]), CLAMP(to_int(f[2]), 0, START_MAX - 1)});
}

/**
 * Apply one line of the settings file about printing or the small window for video.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void output_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("stays")))
        s->stays = str_eq(f[1], S("1"));
    else if (n == 2 && str_eq(f[0], S("print")))
        print_wish_read(&s->print, f[1]);
    else if (n == 5 && str_eq(f[0], S("pip")))
        s->pip = (Rect){(f32)to_int(f[1]), (f32)to_int(f[2]), (f32)CLAMP(to_int(f[3]), 0, 4000),
                        (f32)CLAMP(to_int(f[4]), 0, 4000)};
}

/**
 * Apply one line of the settings file about filter lists or encryption.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void lists_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("only-encrypted")))
        s->only_encrypted = str_eq(f[1], S("1"));
    else if (n == 2 && str_eq(f[0], S("filter-lists")))
        s->lists_fresh = to_int(f[1]) != 0;
    else if (n == 2 && f[1].n && str_eq(f[0], S("filter-extra")))
        map_set(&s->list_extras, f[1], (void*)1);
}

/**
 * Take a line of the settings about downloads.
 * @param s (Settings*)
 * @param f (const Str*) the fields
 * @param n (int) how many
 * @return (void)
 */
static void download_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("dl-at-once")))
        s->dl_at_once = (u8)CLAMP(to_int(f[1]), 0, 8);
    else if (n == 2 && str_eq(f[0], S("dl-speed")))
        s->dl_speed = (u8)CLAMP(to_int(f[1]), 0, 4);
}

/**
 * Apply one line of the settings file about the reader, tabs that sleep or dangerous sites.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void page_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("reader-theme")))
        s->reader_theme = CLAMP(to_int(f[1]), 0, 3);
    else if (n == 2 && str_eq(f[0], S("reader-size")))
        s->reader_size = CLAMP(to_int(f[1]), 0, 5);
    else if (n == 2 && str_eq(f[0], S("reader-font")))
        s->reader_sans = str_eq(f[1], S("sans"));
    else if (n == 2 && str_eq(f[0], S("sleep")))
        s->sleep = (u8)CLAMP(to_int(f[1]), 0, 2);
    else if (n == 2 && str_eq(f[0], S("updates")))
        s->updates = (u8)CLAMP(to_int(f[1]), 0, 2);
    else if (n == 2 && f[1].n && str_eq(f[0], S("awake")))
        map_set(&s->awake, f[1], (void*)1);
    else if (n == 2 && str_eq(f[0], S("danger")))
        s->danger = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("danger-lists")))
        s->danger_fresh = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("follow")))
        s->no_follow = to_int(f[1]) != 1;
    else if (n == 2 && str_eq(f[0], S("webgpu")))
        s->webgpu = to_int(f[1]) != 0;
    else if (n == 2 && f[1].n && str_eq(f[0], S("trusted")))
        map_set(&s->trusted, f[1], (void*)1);
}

/**
 * Apply one line of the settings file about how sites are reached.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void way_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("dns")))
        snprintf(s->dns, sizeof s->dns, STR_FMT, STR_ARG(f[1]));
    if (n == 2 && str_eq(f[0], S("dns-past")))
        snprintf(s->dns_past, sizeof s->dns_past, STR_FMT, STR_ARG(f[1]));
    else if (n == 2 && str_eq(f[0], S("proxy")))
        proxy_choose(s, 0, f[1]);
    else if (n == 2 && str_eq(f[0], S("translate")) && translate_url_ok(f[1]))
        snprintf(s->translate_url, sizeof s->translate_url, STR_FMT, STR_ARG(f[1]));
    else if (n == 2 && str_eq(f[0], S("translate-agreed")))
        snprintf(s->translate_agreed, sizeof s->translate_agreed, STR_FMT, STR_ARG(f[1]));
    else if (n == 3 && str_eq(f[0], S("proxy-jar")) && to_int(f[1]) > 0)
        proxy_choose(s, to_int(f[1]), f[2]);
}

/**
 * Apply one line of the settings file about the archive, saving energy or agents.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void archive_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("archive")))
        s->archive = (u8)CLAMP(to_int(f[1]), ARCHIVE_NEVER, ARCHIVE_ALWAYS);
    else if (n == 2 && str_eq(f[0], S("save-energy")))
        s->save_energy = (u8)CLAMP(to_int(f[1]), 0, 2);
    else if (n == 2 && str_eq(f[0], S("tidy-after")))
        s->tidy_after = (u8)CLAMP(to_int(f[1]), 0, 3);
    else if (n == 2 && str_eq(f[0], S("phones")))
        s->phones = to_int(f[1]) == 1;
    else if (n == 2 && str_eq(f[0], S("agents")))
        s->agents = to_int(f[1]) == 1;
}

/**
 * Apply one line of the settings file about shortcuts.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void keys_setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("shortcuts")))
        s->keys = str_eq(f[1], S("arc")) ? KEYS_SIDEBAR : KEYS_OWN;
    else if (n == 2 && str_eq(f[0], S("shortcuts-asked")))
        s->keys_asked = to_int(f[1]) != 0;
    else if (n == 3 && str_eq(f[0], S("shortcut")))
        keys_load(s, f[1], f[2]);
}

/**
 * Apply one line of the settings file about passwords, forms or spelling.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void vault_setting_load(Settings* s, const Str* f, int n) {
    if (n != 2)
        return;
    if (str_eq(f[0], S("passwords-offer")))
        s->vault_offer = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("passwords-lock")))
        s->vault_lock = (u8)CLAMP(to_int(f[1]), 0, 3);
    else if (str_eq(f[0], S("password-length")))
        s->gen_length = (u8)CLAMP(to_int(f[1]), GEN_LEAST, GEN_MOST);
    else if (str_eq(f[0], S("password-kinds")))
        s->gen_kinds = (u8)CLAMP(to_int(f[1]), GEN_LOWER, GEN_ALL);
    else if (str_eq(f[0], S("password-plain")))
        s->gen_plain = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("spelling")))
        s->spelling = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("language")))
        snprintf(s->language, sizeof s->language, STR_FMT, STR_ARG(f[1]));
    else if (str_eq(f[0], S("keep-copies")))
        s->keep_copies = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("keep-told")))
        s->keep_told = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("autofill")))
        s->autofill = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("handoff")))
        s->handoff = to_int(f[1]) != 0;
    else if (str_eq(f[0], S("autofill-keep")))
        s->autofill_keep = to_int(f[1]) != 0;
}

/**
 * Apply one line of the settings file about tabs, spaces or blocking.
 * @param s (Settings*)
 * @param f (const Str*) key and values
 * @param n (int) number of fields
 * @return (void)
 */
static void setting_load(Settings* s, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("sidebar")))
        s->sidebar = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("side-hidden")))
        s->side_hidden = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("side-width")))
        s->side_w = (f32)CLAMP(to_int(f[1]), 100, 1000);
    else if (n == 2 && str_eq(f[0], S("block")))
        s->block = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("tab-recent")))
        s->tab_recent = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("text-size")))
        s->text = (u8)CLAMP(to_int(f[1]), TEXT_SMALL, TEXT_LARGE);
    else if (n == 2 && str_eq(f[0], S("unblocked")))
        map_set(&s->unblocked, f[1], (void*)1);
    else if (n == 3 && str_eq(f[0], S("space")) && f[1].n && s->spaces.n < SPACE_MAX)
        vec_push(&s->spaces, (Space){.name  = str_dupz(f[1]),
                                     .color = (u8)CLAMP(to_int(f[2]), 0, SPACE_COLORS - 1)});
    else {
        page_setting_load(s, f, n);
        download_setting_load(s, f, n);
        way_setting_load(s, f, n);
        lists_setting_load(s, f, n);
        output_setting_load(s, f, n);
        start_setting_load(s, f, n);
        links_load(s, f, n);
        vault_setting_load(s, f, n);
        keys_setting_load(s, f, n);
        archive_setting_load(s, f, n);
        if (n == 3) {
            space_setting_load(s, f);
            boost_load(s, f);
        }
    }
}

/**
 * Apply one line of the settings file; an unknown one is ignored.
 * @param p (Profile*)
 * @param f (const Str*)
 * @param n (int) fields, up to 4
 * @return (void)
 */
void profile_setting_line(Profile* p, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("search"))) {
        for (int i = 0; i < nsearch_engines; i++)
            if (str_eq(f[1], str_c(search_engines[i].name)))
                p->set.engine = i;
    } else if (n == 2 && str_eq(f[0], S("bookmarks-bar")))
        p->set.bookmarks_bar = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("restore")))
        p->set.restore = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("same-tabs")))
        p->set.same_tabs = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("theme")))
        p->set.theme = (u8)CLAMP(to_int(f[1]), 0, 2);
    else if (n == 3 && str_eq(f[0], S("zoom")))
        map_set(&p->zoom, f[1], (void*)(uintptr_t)CLAMP(to_int(f[2]), 25, 500));
    else
        setting_load(&p->set, f, MIN(n, 3));
}

/**
 * Read the settings file.
 * @param p (Profile*)
 * @return (void)
 */
static void settings_load(Profile* p) {
    Buf b = {0};
    Str f[4];
    size_t pos = 0;
    int n;
    if (!p->dir)
        return;
    searches_reset();
    if (!load_file(p, "settings", &b))
        return;
    while ((n = next_rec(&b, &pos, f, 4)) > 0)
        if (!searches_load(f, n))
            profile_setting_line(p, f, n);
    searches_loaded(&p->set);
    buf_free(&b);
}

/**
 * Remember the zoom of a host, 1 being normal size, and save.
 * @param p (Profile*)
 * @param host (Str)
 * @param z (f32)
 * @return (void)
 */
void profile_set_zoom(Profile* p, Str host, f32 z) {
    if (!host.n)
        return;
    int pct = (int)lroundf(z * 100);
    if (pct == 100)
        map_del(&p->zoom, host);
    else
        map_set(&p->zoom, host, (void*)(uintptr_t)pct);
    profile_save_settings(p);
}

/**
 * Return the remembered zoom of a host, 1 when there is none.
 * @param p (const Profile*)
 * @param host (Str)
 * @return (f32)
 */
f32 profile_zoom(const Profile* p, Str host) {
    uintptr_t v = host.n ? (uintptr_t)map_get(&p->zoom, host) : 0;
    return v ? (f32)v / 100 : 1;
}

/**
 * Write the list of downloads.
 * @param p (Profile*)
 * @return (void)
 */
void profile_save_downloads(Profile* p) {
    Buf b = {0};
    for (size_t i = 0; i < p->dls.n; i++) {
        Download* d = p->dls.p[i];
        char t[6][32];
        bool open = d->state == DL_ACTIVE || d->state == DL_STOPPED;
        Str url   = str_c(d->url);

        url = open && str_starts(url, S("http")) ? url : str_sub(url, 0, URL_KEEP);
        if (open && !d->part)
            continue;
        const FileVerdict* v = &d->verdict;
        bool secure          = d->origin && str_starts(str_c(d->origin), S("https://"));
        put_rec(&b, (open ? 14 : 8) + (d->jar != 0),
                (Str[]){url, str_c(d->path), num_str(t[0], open ? DL_FAILED : d->state),
                        num_str(t[1], (f64)d->got), num_str(t[2], d->when),
                        str_c(d->host ? d->host : ""),
                        num_str(t[3], v->kind + 100 * v->inside + 1000 * v->trick),
                        d->once  ? secure ? S("1 once") : S("0 once")
                        : secure ? S("1")
                                 : S("0"),
                        !open                               ? num_str(t[5], d->jar)
                        : d->state == DL_ACTIVE || d->offer ? S("new")
                        : d->paused                         ? S("paused")
                                                            : S("told"),
                        num_str(t[4], (f64)d->total), str_c(d->tag), str_c(d->sent), str_c(d->top),
                        d->chosen ? S("1") : S("0"), num_str(t[5], d->jar)});
    }
    save_file(p, "downloads", buf_str(&b));
    buf_free(&b);
}

/**
 * Take what a download was judged to be from the list.
 * @param d (Download*)
 * @param host (Str)
 * @param v (int) as profile_save_downloads writes it
 * @return (void)
 */
static void verdict_load(Download* d, Str host, int v) {
    if (host.n)
        d->host = str_dupz(host);
    if (v > 0 && v % 100 < FK__N && v / 1000 < TRICK__N)
        d->verdict = (FileVerdict){
            .kind = (u8)(v % 100), .inside = v / 100 % 10 != 0, .trick = (u8)(v / 1000)};
}

/**
 * Remember that a secure page asked for a download, so that trying it again needs a secure
 * connection as well.
 * @param d (Download*)
 * @return (void)
 */
static void secure_load(Download* d) {
    Buf origin = {0};
    buf_printf(&origin, "https://" STR_FMT, STR_ARG(url_host_of(str_c(d->url))));
    buf_putc(&origin, 0);
    d->origin = origin.p;
}

/**
 * Find the file of a download that waited when the browser was closed.
 * @param d (Download*) canceled when the file is gone
 * @return (void)
 */
static void held_load(Download* d) {
    Buf part = {0};
    buf_printf(&part, "%s.download", d->path);
    buf_putc(&part, 0);
    d->part = part.p;
    if (!os_exists(d->part))
        d->state = DL_CANCELED;
}

/**
 * Read the list of downloads.
 * @param p (Profile*)
 * @return (void)
 */
static void downloads_load(Profile* p) {
    Buf b = {0};
    Str f[15];
    size_t pos = 0;
    int n;
    if (!load_file(p, "downloads", &b))
        return;
    while ((n = next_rec(&b, &pos, f, 15)) > 0)
        if (n >= 5 && f[0].n && f[1].n) {
            Download* d = xcalloc(1, sizeof *d);
            d->url      = str_dupz(f[0]);
            d->path     = str_dupz(f[1]);
            d->state    = (u8)CLAMP(to_int(f[2]), DL_DONE, DL_HELD);
            d->got = d->total = (i64)CLAMP(to_num(f[3]), 0, 1e15);
            d->when           = to_wall_ms(f[4]);
            d->fd             = -1;

            d->jar = n == 9 || n == 15 ? CLAMP(to_int(f[n - 1]), 0, 100000000) : 0;
            if (n >= 7)
                verdict_load(d, f[5], to_int(f[6]));
            if (n >= 8 && str_starts(f[7], S("1")))
                secure_load(d);
            d->once = n >= 8 && str_ends(f[7], S(" once"));
            if (d->state == DL_HELD)
                held_load(d);
            if (d->state == DL_FAILED && n >= 12) {
                d->sent   = str_dupz(f[11]);
                d->top    = n >= 13 && f[12].n ? str_dupz(f[12]) : NULL;
                d->chosen = n >= 14 && str_eq(f[13], S("1"));
                d->paused = str_eq(f[8], S("paused"));
                resume_load(d, (i64)CLAMP(to_num(f[9]), -1, 1e15), f[10], str_eq(f[8], S("new")));
            }
            vec_push(&p->dls, d);
        }
    buf_free(&b);
}

/**
 * Return the host of a URL as a slice of it, without userinfo and port; empty for none.
 * @param url (Str)
 * @return (Str)
 */
Str url_host_of(Str url) {
    ptrdiff_t i = str_find(url, S("://"));
    if (i < 0)
        return S("");
    Str r    = str_sub(url, (size_t)i + 3, url.n);
    size_t e = 0;
    while (e < r.n && !strchr("/?#\\", r.p[e]))
        e++;
    r.n = e;
    for (size_t k = r.n; k-- > 0;)
        if (r.p[k] == '@') {
            r = str_sub(r, k + 1, r.n);
            break;
        }
    if (r.n && r.p[0] == '[') {
        ptrdiff_t z = str_find_ch(r, ']');
        return z < 0 ? r : str_sub(r, 0, (size_t)z + 1);
    }
    ptrdiff_t c = str_find_ch(r, ':');
    return c < 0 ? r : str_sub(r, 0, (size_t)c);
}

/**
 * Return the host of a URL and its port, if it names one: two servers of one machine are two sites.
 * @param url (Str)
 * @return (Str) a slice of it; empty for none
 */
Str url_site_of(Str url) {
    Str h    = url_host_of(url);
    size_t n = h.n, from = h.n ? (size_t)(h.p - url.p) : 0;
    if (h.n && from + n < url.n && h.p[n] == ':')
        do
            n++;
        while (from + n < url.n && ch_digit(h.p[n]));
    return str_n(h.p, n);
}

/**
 * Hash s to the same value in every run, unlike str_hash.
 * @param s (Str)
 * @return (u64)
 */
u64 stable_hash(Str s) {
    u64 h = 0xcbf29ce484222325u;
    for (size_t i = 0; i < s.n; i++)
        h = (h ^ (u8)s.p[i]) * 0x100000001b3u;
    return h ^ h >> 29;
}

/**
 * Return the path of the icon file of a host; the caller frees it.
 * @param p (const Profile*)
 * @param host (Str)
 * @return (char*)
 */
static char* icon_path(const Profile* p, Str host) {
    char n[40];
    snprintf(n, sizeof n, "icons/%016llx.png", (unsigned long long)stable_hash(host));
    return path_in(p, n);
}

/**
 * Return a copy of a picture no larger than max a side, or NULL.
 * @param s (const Surface*)
 * @param max (int)
 * @return (Surface*)
 */
static Surface* copy_scaled(const Surface* s, int max) {
    f32 k = MIN(1.f, (f32)max / (f32)MAX(s->w, s->h));
    int w = MAX(1, (int)((f32)s->w * k)), h = MAX(1, (int)((f32)s->h * k));
    Surface* o = surface_new(w, h);
    if (!o)
        return NULL;
    Canvas* c = canvas_new(o);
    canvas_draw_image(c, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, (Rect){0, 0, (f32)w, (f32)h}, true);
    canvas_free(c);
    return o;
}

/**
 * Tell whether a page of a host is among the bookmarks.
 * @param p (const Profile*)
 * @param host (Str)
 * @return (bool)
 */
static bool host_marked(const Profile* p, Str host) {
    for (size_t i = 0; i < p->marks.n; i++)
        if (str_eq(url_host_of(str_c(p->marks.p[i].url)), host))
            return true;
    return false;
}

/**
 * Return the icon of the site of a URL, loading it once; NULL when there is none.
 * @param p (Profile*)
 * @param url (Str)
 * @return (const Surface*)
 */
const Surface* profile_icon(Profile* p, Str url) {
    Str host = url_site_of(url);
    if (!host.n)
        return NULL;
    if (map_has(&p->icons, host))
        return map_get(&p->icons, host);
    if (p->incognito && host_marked(p, host))
        return profile_icon(&app_home()->prof, url);
    Surface* s = NULL;
    Buf b      = {0};
    if (p->dir) {
        char* f = icon_path(p, host);
        if (file_read(f, &b)) {
            Image* im = image_decode(buf_str(&b));
            if (im) {
                if (im->nframes && im->frames[0].s)
                    s = copy_scaled(im->frames[0].s, 64);
                image_free(im);
            }
        }
        free(f);
    }
    buf_free(&b);
    map_set(&p->icons, host, s);
    return s;
}

/**
 * Keep a copy of an icon for the site of a URL, on disk too.
 * @param p (Profile*)
 * @param url (Str)
 * @param src (const Surface*)
 * @return (void)
 */
void profile_set_icon(Profile* p, Str url, const Surface* src) {
    Str host = url_site_of(url);
    if (!host.n || !src || src->w <= 0 || src->h <= 0)
        return;
    Surface* s = copy_scaled(src, 64);
    if (!s)
        return;
    Surface* old = map_get(&p->icons, host);
    if (old)
        surface_free(old);
    map_set(&p->icons, host, s);
    free(map_get(&p->icon_urls, host));
    map_del(&p->icon_urls, host);
    if (!p->dir)
        return;
    char* d = path_in(p, "icons");
    os_make_dir(d);
    free(d);
    Buf b = {0};
    char n[40];
    snprintf(n, sizeof n, "icons/%016llx.png", (unsigned long long)stable_hash(host));
    if (png_encode(s, &b))
        save_file(p, n, buf_str(&b));
    buf_free(&b);
}

/**
 * Free the folders of a saved window.
 * @param w (SessWin*)
 * @return (void)
 */
static void free_folders(SessWin* w) {
    for (size_t i = 0; i < w->folders.n; i++)
        free(w->folders.p[i].name);
    vec_free(&w->folders);
}

/**
 * Free what a saved tab holds.
 * @param t (SessTab*)
 * @return (void)
 */
void sess_tab_free(SessTab* t) {
    free(t->url);
    free(t->title);
    free(t->home);
    free(t->home_title);
    free(t->name);
    sleep_trail_free(t);
}

/**
 * Free the windows and tabs of a session.
 * @param s (Session*)
 * @return (void)
 */
void session_free(Session* s) {
    for (size_t i = 0; i < s->n; i++) {
        SessWin* w = &s->p[i];
        for (size_t k = 0; k < w->tabs.n; k++) {
            sess_tab_free(&w->tabs.p[k]);
        }
        vec_free(&w->tabs);
        vec_free(&w->splits);
        free_folders(w);
    }
    vec_free(s);
}

/**
 * Write a line about the entry of a feed that the last tab is.
 * @param b (Buf*)
 * @param x (const SessTab*)
 * @return (void)
 */
static void put_entry(Buf* b, const SessTab* x) {
    char t[2][32], key[20];
    snprintf(key, sizeof key, "%llx", (unsigned long long)x->entry);
    put_rec(b, 4,
            (Str[]){S("entry"), num_str(t[0], x->live), str_c(key), num_str(t[1], x->entry_state)});
}

/**
 * Read a view of several tabs; a damaged one is left out.
 * @param w (SessWin*)
 * @param tabs (Str)
 * @param plan (Str)
 * @return (void)
 */
static void load_split(SessWin* w, Str tabs, Str plan) {
    SessSplit x = {0};
    int n       = 0;
    for (size_t a = 0, i = 0; i <= tabs.n && n < PANE_MAX; i++)
        if (i == tabs.n || tabs.p[i] == ' ') {
            x.tab[n++] = to_int(str_sub(tabs, a, i));
            a          = i + 1;
        }
    if (split_read(plan, n, &x.plan))
        vec_push(&w->splits, x);
}

/**
 * Append the history of a tab to the session file.
 * @param b (Buf*)
 * @param key (const char*)
 * @param x (const SessTab*)
 * @return (void)
 */
static void put_trail(Buf* b, const char* key, const SessTab* x) {
    char t[2][32];
    for (size_t j = 0; j < x->trail.n; j++)
        put_rec(b, 5,
                (Str[]){str_c(key), (int)j == x->at ? S("1") : S("0"),
                        num_str(t[0], x->trail.p[j].x), num_str(t[1], x->trail.p[j].y),
                        x->trail.p[j].url});
}

/**
 * Append an open favorite to the session file, in lines that versions without favorites leave out.
 * @param b (Buf*)
 * @param x (const SessTab*)
 * @param active (bool)
 * @return (void)
 */
static void put_fav(Buf* b, const SessTab* x, bool active) {
    char t[2][32];
    put_rec(b, 6,
            (Str[]){S("f"), num_str(t[0], x->fav), num_str(t[1], x->jar - 1),
                    active ? S("1") : S("0"), str_c(x->url), str_c(x->title)});
    put_trail(b, "fh", x);
}

/**
 * Return the tab to show for versions without favorites: the active one, or the one seen last of
 * those that are none.
 * @param w (const SessWin*)
 * @return (int)
 */
static int plain_active(const SessWin* w) {
    int best = 0;
    if (w->same)
        return w->active;
    if ((size_t)w->active < w->tabs.n && !w->tabs.p[w->active].fav)
        return w->active;
    for (size_t i = 0; i < w->tabs.n && !w->tabs.p[i].fav; i++)
        if (w->tabs.p[i].seen > w->tabs.p[best].seen)
            best = (int)i;
    return best;
}

/**
 * Read an open favorite.
 * @param w (SessWin*)
 * @param f (const Str*) six fields
 * @return (void)
 */
static void load_fav(SessWin* w, const Str* f) {
    if (to_int(f[3]))
        w->active = (int)w->tabs.n;
    vec_push(&w->tabs, (SessTab){.url    = str_dupz(f[4]),
                                 .title  = str_dupz(f[5]),
                                 .pinned = true,
                                 .mate   = -1,
                                 .at     = -1,
                                 .jar    = CLAMP(to_int(f[2]), 0, 100000000) + 1,
                                 .fav    = MAX(to_int(f[1]), 1)});
}

/**
 * Append a line with a name and a moment, unless there is none.
 * @param b (Buf*)
 * @param name (Str)
 * @param when (f64)
 * @return (void)
 */
static void put_till(Buf* b, Str name, f64 when) {
    char t[32];
    if (when > 0)
        put_rec(b, 2, (Str[]){name, num_str(t, when)});
}

/**
 * Append a tab to the session file.
 * @param b (Buf*)
 * @param x (const SessTab*)
 * @return (void)
 */
static void put_tab(Buf* b, const SessTab* x) {
    char t[4][32];
    put_rec(b, 3, (Str[]){S("t"), str_c(x->url), str_c(x->title)});
    put_rec(b, 6,
            (Str[]){S("+"), num_str(t[0], x->pinned), num_str(t[1], x->space),
                    num_str(t[2], x->mate), num_str(t[3], floor(x->seen)),
                    str_c(x->home ? x->home : "")});
    if (x->folder)
        put_rec(b, 2, (Str[]){S("in"), num_str(t[0], x->folder)});
    if (x->jar)
        put_rec(b, 2, (Str[]){S("jar"), num_str(t[0], x->jar - 1)});
    if (x->name)
        put_rec(b, 2, (Str[]){S("name"), str_c(x->name)});
    if (x->home_title)
        put_rec(b, 2, (Str[]){S("called"), str_c(x->home_title)});
    if (x->reader)
        put_rec(b, 1, (Str[]){S("reader")});
    if (x->ground)
        put_rec(b, 2, (Str[]){S("ground"), num_str(t[0], x->ground)});
    put_till(b, S("till"), x->till);
    put_id(b, S("id"), x->id);
    if (x->live)
        put_entry(b, x);
    put_trail(b, "h", x);
}

/**
 * Append lines to a file of the profile, sealed if they are about a space with a lock.
 * @param p (const Profile*)
 * @param b (Buf*)
 * @param lines (Buf*) emptied
 * @param quiet (bool)
 * @return (void)
 */
void put_lines(const Profile* p, Buf* b, Buf* lines, bool quiet) {
    Buf box = {0};
    if (!quiet || !p)
        buf_puts(b, buf_str(lines));
    else if (session_seal(p->dir, buf_str(lines), &box))
        put_rec(b, 2, (Str[]){S("sealed"), buf_str(&box)});
    else if (p->dir)
        LOGW("profile", "something about a locked space could not be saved");
    buf_free(&box);
    lines->n = 0;
}

/**
 * Append the views of a window to the session file: the numbers of their tabs, and how these are
 * laid out.
 * @param p (const Profile*)
 * @param w (const SessWin*)
 * @param b (Buf*)
 * @return (void)
 */
static void save_splits(const Profile* p, const SessWin* w, Buf* b) {
    Buf line = {0};
    for (size_t k = 0; k < w->splits.n; k++) {
        const SessSplit* x = &w->splits.p[k];
        Buf tabs = {0}, plan = {0};
        for (int i = 0; i < x->plan.panes; i++)
            buf_printf(&tabs, i ? " %d" : "%d", x->tab[i]);
        split_write(&x->plan, &plan);
        put_rec(&line, 3, (Str[]){S("split"), buf_str(&tabs), buf_str(&plan)});
        put_lines(p, b, &line, (size_t)x->tab[0] < w->tabs.n && w->tabs.p[x->tab[0]].quiet);
        buf_free(&tabs);
        buf_free(&plan);
    }
    buf_free(&line);
}

/**
 * Append windows with their folders, tabs and views as lines of the session file.
 * @param p (Profile*) seals what is of a space with a lock; NULL: nothing is sealed
 * @param b (Buf*)
 * @param s (const Session*)
 * @return (void)
 */
void session_put(Profile* p, Buf* b, const Session* s) {
    Buf own = {0};
    for (size_t i = 0; i < s->n; i++) {
        SessWin* w = &s->p[i];
        char t[5][32];
        put_rec(b, 6,
                (Str[]){S("w"), num_str(t[0], w->frame.x), num_str(t[1], w->frame.y),
                        num_str(t[2], w->frame.w), num_str(t[3], w->frame.h),
                        num_str(t[4], plain_active(w))});
        put_rec(b, 2, (Str[]){S("space"), num_str(t[0], w->space)});
        if (w->same)
            put_rec(b, 2, (Str[]){S("same"), S("1")});
        if (w->zoomed)
            put_rec(b, 2, (Str[]){S("zoomed"), S("1")});
        for (size_t k = 0; k < w->folders.n; k++) {
            SessFolder* x = &w->folders.p[k];
            put_rec(&own, 5,
                    (Str[]){S("folder"), num_str(t[0], x->space), num_str(t[1], x->at),
                            num_str(t[2], x->shut), str_c(x->name)});
            if (x->up)
                put_rec(&own, 2, (Str[]){S("up"), num_str(t[0], x->up)});
            if (x->live)
                put_rec(&own, 2, (Str[]){S("live"), num_str(t[0], x->live)});
            put_till(&own, S("folder-till"), x->till);
            put_id(&own, S("folder-id"), x->id);
            put_lines(p, b, &own,
                      x->quiet || (p && x->space >= 0 && (size_t)x->space < p->set.spaces.n &&
                                   p->set.spaces.p[x->space].lock));
        }
        for (size_t k = 0; k < w->tabs.n; k++) {
            SessTab* x = &w->tabs.p[k];
            if (x->fav)
                put_fav(&own, x, (int)k == w->active);
            else
                put_tab(&own, x);
            put_lines(p, b, &own, x->quiet);
        }
        save_splits(p, w, b);
    }
    buf_free(&own);
}

/**
 * Write the session file.
 * @param p (Profile*)
 * @param s (const Session*)
 * @return (void)
 */
void session_save(Profile* p, const Session* s) {
    Buf b = {0};
    session_put(p, &b, s);
    if (p == &app.prof) {
        session_held('s', &b);
        backup_flush();
    }
    save_file(p, "session", buf_str(&b));
    if (p == &app.prof)
        backup_offer(buf_str(&b), BACKUP_EVERY);
    buf_free(&b);
}

/**
 * Read a line about a tab: its folder, sign-ins, names or reader; false when it is something else.
 * @param x (SessTab*)
 * @param f (const Str*)
 * @param n (int) fields
 * @return (bool)
 */
static bool load_tab(SessTab* x, const Str* f, int n) {
    if (n == 2 && str_eq(f[0], S("in")))
        x->folder = to_int(f[1]);
    else if (n == 2 && str_eq(f[0], S("jar")))
        x->jar = CLAMP(to_int(f[1]), 0, 100000000) + 1;
    else if (n == 2 && str_eq(f[0], S("name")) && !x->name)
        x->name = str_dupz(f[1]);
    else if (n == 2 && str_eq(f[0], S("called")) && !x->home_title)
        x->home_title = str_dupz(f[1]);
    else if (n == 2 && str_eq(f[0], S("id")))
        x->id = id_of(f[1]);
    else if (n == 1 && str_eq(f[0], S("reader")))
        x->reader = true;
    else
        return false;
    return true;
}

/**
 * Read a line about until when the last tab or the last folder is kept.
 * @param w (SessWin*)
 * @param f (const Str*) two fields
 * @return (bool) false when it is another line
 */
static bool load_till(SessWin* w, const Str* f) {
    bool folder = str_eq(f[0], S("folder-till"));
    if (str_eq(f[0], S("folder-id"))) {
        if (w->folders.n)
            vec_last(&w->folders).id = id_of(f[1]);
        return true;
    }
    if (!folder && !str_eq(f[0], S("till")))
        return false;
    if (folder && w->folders.n)
        vec_last(&w->folders).till = to_wall_ms(f[1]);
    else if (!folder && w->tabs.n)
        vec_last(&w->tabs).till = to_wall_ms(f[1]);
    return true;
}

/**
 * Read what the last folder or the last tab has to do with a feed, or the color of its page.
 * @param w (SessWin*)
 * @param f (const Str*)
 * @param n (int) fields
 * @return (bool) false when the line is about something else
 */
static bool load_live(SessWin* w, const Str* f, int n) {
    if (n == 2 && w->folders.n && str_eq(f[0], S("live")))
        vec_last(&w->folders).live = MAX(0, to_int(f[1]));
    else if (n == 2 && w->tabs.n && str_eq(f[0], S("ground")))
        vec_last(&w->tabs).ground = (u32)CLAMP(to_int(f[1]), 0, (1 << 26) - 1);
    else if (n == 4 && w->tabs.n && str_eq(f[0], S("entry"))) {
        SessTab* x     = &vec_last(&w->tabs);
        x->live        = MAX(0, to_int(f[1]));
        x->entry       = strtoull(f[2].p, NULL, 16);
        x->entry_state = (u8)CLAMP(to_int(f[3]), 0, 3);
    } else
        return false;
    return true;
}

/**
 * Read a line about the space of a window, a folder, the folder that the last folder or tab is in,
 * the names, reader or sign-ins of the last tab, or a view.
 * @param w (SessWin*)
 * @param f (const Str*)
 * @param n (int) fields
 * @return (void)
 */
static void load_place(SessWin* w, const Str* f, int n) {
    if (load_live(w, f, n) || (n == 2 && load_till(w, f)))
        return;
    if (n == 2 && str_eq(f[0], S("zoomed")))
        w->zoomed = to_int(f[1]) != 0;
    else if (n == 2 && str_eq(f[0], S("space")))
        w->space = CLAMP(to_int(f[1]), 0, SPACE_MAX - 1);
    else if (n == 2 && !w->tabs.n && str_eq(f[0], S("same")))
        w->same = to_int(f[1]) != 0;
    else if (w->tabs.n && load_tab(&vec_last(&w->tabs), f, n))
        return;
    else if (n == 3 && str_eq(f[0], S("split")))
        load_split(w, f[1], f[2]);
    else if (n == 2 && w->folders.n && str_eq(f[0], S("up"))) {
        int up                   = to_int(f[1]);
        vec_last(&w->folders).up = up > 0 && up < (int)w->folders.n ? up : 0;
    } else if (n == 5 && str_eq(f[0], S("folder")))
        vec_push(&w->folders, (SessFolder){.space = to_int(f[1]),
                                           .at    = to_int(f[2]),
                                           .shut  = to_int(f[3]) != 0,
                                           .name  = str_dupz(f[4])});
}

/**
 * Read a scroll position; 0 for what is none.
 * @param s (Str)
 * @return (f32)
 */
static f32 to_place(Str s) {
    f64 v = to_num(s);
    return v > 0 && v < 1e7 ? (f32)v : 0;
}

/**
 * Append one line of the session file to the history of a tab.
 * @param t (SessTab*)
 * @param f (const Str*) five fields
 * @return (void)
 */
static void trail_load(SessTab* t, const Str* f) {
    if (t->trail.n >= 100 || !f[4].n)
        return;
    if (to_int(f[1]))
        t->at = (int)t->trail.n;
    vec_push(&t->trail, ((PageStop){str_c(str_dupz(f[4])), to_place(f[2]), to_place(f[3])}));
}

/**
 * Append what one line of the session file says.
 * @param out (Session*)
 * @param f (const Str*)
 * @param n (int) fields
 * @return (void)
 */
static void load_line(Session* out, const Str* f, int n) {
    if (n == 6 && str_eq(f[0], S("w"))) {
        SessWin w = {
            .frame  = {(f32)to_num(f[1]), (f32)to_num(f[2]), (f32)to_num(f[3]), (f32)to_num(f[4])},
            .active = to_int(f[5])};
        vec_push(out, w);
    } else if (n == 3 && out->n && str_eq(f[0], S("t")) && f[1].n)
        vec_push(&vec_last(out).tabs,
                 (SessTab){.url = str_dupz(f[1]), .title = str_dupz(f[2]), .mate = -1, .at = -1});
    else if (n >= 5 && out->n && vec_last(out).tabs.n && str_eq(f[0], S("+"))) {
        SessTab* x = &vec_last(&vec_last(out).tabs);
        x->pinned  = to_int(f[1]) != 0;
        x->space   = CLAMP(to_int(f[2]), 0, SPACE_MAX - 1);
        x->mate    = to_int(f[3]);
        x->seen    = to_wall_ms(f[4]);
        if (n == 6 && f[5].n && !x->home)
            x->home = str_dupz(f[5]);
    } else if (n == 6 && out->n && str_eq(f[0], S("f")) && f[4].n)
        load_fav(&vec_last(out), f);
    else if (n == 5 && out->n && vec_last(out).tabs.n &&
             str_eq(f[0], vec_last(&vec_last(out).tabs).fav ? S("fh") : S("h")))
        trail_load(&vec_last(&vec_last(out).tabs), f);
    else if (out->n)
        load_place(&vec_last(out), f, n);
}

/**
 * Append what the lines in a sealed one say.
 * @param p (const Profile*)
 * @param sealed (Str)
 * @param out (Session*)
 * @return (void)
 */
static void load_sealed(const Profile* p, Str sealed, Session* out) {
    Buf b = {0};
    Str f[6];
    size_t pos = 0;
    if (!session_unseal(p->dir, sealed, &b)) {
        LOGW("profile", "a sealed line of the session cannot be read");
        session_hold('s', sealed);
    }
    for (int n; (n = next_rec(&b, &pos, f, 6)) > 0;) {
        load_line(out, f, n);
        if (out->n && str_eq(f[0], S("t")) && vec_last(out).tabs.n)
            vec_last(&vec_last(out).tabs).quiet = true;
        else if (out->n && str_eq(f[0], S("folder")) && vec_last(out).folders.n)
            vec_last(&vec_last(out).folders).quiet = true;
    }
    buf_free(&b);
}

/**
 * Append the windows that lines of the session file describe.
 * @param p (const Profile*) whose key opens sealed lines
 * @param text (Buf*) changed
 * @param out (Session*)
 * @return (void)
 */
void session_parse(const Profile* p, Buf* text, Session* out) {
    Str f[6];
    size_t pos = 0;
    int n;
    while ((n = next_rec(text, &pos, f, 6)) > 0)
        if (n == 2 && str_eq(f[0], S("sealed")))
            load_sealed(p, f[1], out);
        else
            load_line(out, f, n);
}

/**
 * Append the windows of the session file, leaving out those without tabs.
 * @param p (Profile*)
 * @param out (Session*)
 * @return (void)
 */
void session_load(Profile* p, Session* out) {
    Buf b = {0};
    if (!load_file(p, "session", &b))
        return;
    session_parse(p, &b, out);
    buf_free(&b);
    for (size_t i = out->n; i-- > 0;) {
        SessWin* w = &out->p[i];
        w->same    = w->same && !w->tabs.n && i > 0;
        if (w->same)
            continue;
        if (!w->tabs.n) {
            free_folders(w);
            vec_free(&w->tabs);
            vec_free(&w->splits);
            vec_remove(out, i);
            continue;
        }
        w->active = CLAMP(w->active, 0, (int)w->tabs.n - 1);
    }
}

/**
 * Return a profile in memory with nothing in it but the settings that everybody begins with.
 * @return (Profile)
 */
Profile profile_plain(void) {
    return (Profile){.lock_fd = -1,
                     .hist_fd = -1,
                     .set     = {.bookmarks_bar = true,
                                 .restore       = true,
                                 .sidebar       = true,
                                 .side_w        = 244,
                                 .quick_w       = 960,
                                 .quick_h       = 700,
                                 .block         = true,
                                 .tab_recent    = true,
                                 .danger        = true,
                                 .text          = TEXT_NORMAL,
                                 .reader_size   = READER_SIZE,
                                 .sleep         = 2,
                                 .print         = {.headers = true, .margin = {15, 15, 15, 15}},
                                 .archive       = ARCHIVE_90,
                                 .vault_offer   = true,
                                 .keep_copies   = true,
                                 .spelling      = true,
                                 .autofill      = true,
                                 .autofill_keep = true,
                                 .vault_lock    = 1,
                                 .gen_length    = 20,
                                 .gen_kinds     = GEN_ALL,
                                 .no_follow     = true}};
}

/**
 * Load a profile, NULL for one in memory; false when it is unusable or locked (*busy).
 * @param p (Profile*)
 * @param dir (const char*)
 * @param busy (bool*)
 * @return (bool)
 */
bool profile_open(Profile* p, const char* dir, bool* busy) {
    *p = profile_plain();
    if (busy)
        *busy = false;
    if (!dir)
        return true;
    if (!os_make_dirs(dir))
        return false;
    p->dir     = str_dupz(str_c(dir));
    char* l    = path_in(p, "lock");
    p->lock_fd = os_open(l, OS_READ | OS_WRITE | OS_CREATE);
    free(l);
    if (p->lock_fd < 0 || !os_lock(p->lock_fd)) {
        if (busy)
            *busy = p->lock_fd >= 0;
        if (p->lock_fd >= 0)
            os_close(p->lock_fd);
        free(p->dir);
        *p = (Profile){.lock_fd = -1, .hist_fd = -1};
        return false;
    }
    saving_begin();
    static const char* const saved[] = {"settings", "history", "session"};
    p->fresh                         = true;
    for (size_t i = 0; i < ARRAY_LEN(saved); i++) {
        char* f = path_in(p, saved[i]);
        p->fresh &= !os_exists(f);
        free(f);
    }
    loading = true;
    settings_load(p);
    vault_open(dir);
    fills_open(p);
    passkeys_open(dir);
    hist_load(p);
    downloads_load(p);
    keys_forget();
    permits_load(p);
    loading = false;
    Buf b   = {0};
    Str f[5];
    size_t pos = 0;
    int n;
    if (load_file(p, "bookmarks", &b))
        while ((n = next_rec(&b, &pos, f, 5)) > 0)
            if (f[0].n || (n >= 4 && f[1].n))
                vec_push(&p->marks,
                         (Bookmark){str_dupz(f[0]), str_dupz(n > 1 && f[1].n ? f[1] : f[0]),
                                    n >= 4 ? (u8)CLAMP(to_int(f[2]), 0, MARK_LEVELS) : 0,
                                    n >= 4 && to_int(f[3]) != 0, n > 4 ? id_of(f[4]) : 0});
    marks_repair(p);
    buf_free(&b);
    return true;
}

/**
 * Free a profile and release its lock; nothing is saved here.
 * @param p (Profile*)
 * @return (void)
 */
void profile_close(Profile* p) {
    if (!p->incognito) {
        vault_close();
        passkeys_close();
        fills_close();
    }
    if (p->hist_scraps)
        hist_compact(p);
    for (size_t i = 0; i < p->hist.n; i++)
        hist_ent_free(p->hist.p[i]);
    for (size_t i = 0; i < p->marks.n; i++) {
        free(p->marks.p[i].url);
        free(p->marks.p[i].title);
    }
    for (size_t i = 0; i < p->dls.n; i++)
        download_free(p->dls.p[i]);
    vec_free(&p->hist);
    vec_free(&p->marks);
    vec_free(&p->dls);
    map_free(&p->hist_ix);
    map_free(&p->zoom);
    map_free(&p->set.unblocked);
    map_free(&p->set.awake);
    map_free(&p->set.trusted);
    map_free(&p->set.list_extras);
    proxies_free(&p->set);
    boost_clear(&p->set.boosts);
    link_rules_free(&p->set.rules);
    for (size_t i = 0; i < p->set.spaces.n; i++)
        free(p->set.spaces.p[i].name);
    vec_free(&p->set.spaces);
    while (p->set.favs.n)
        fav_cut(&p->set, (int)p->set.favs.n - 1);
    vec_free(&p->set.favs);
    for (size_t i = 0; i < p->set.pins.n; i++)
        free(p->set.pins.p[i].url);
    vec_free(&p->set.pins);
    map_free(&p->set.unlisted);
    vec_free(&p->set.key_choices);
    keys_forget();
    icons_clear(p);
    permits_free(p);
    if (p->hist_fd >= 0)
        os_close(p->hist_fd);
    if (p->lock_fd >= 0)
        os_close(p->lock_fd);
    free(p->dir);
    *p = (Profile){.lock_fd = -1, .hist_fd = -1};
}

/**
 * Read a file of the profile for another part of the browser.
 * @param p (const Profile*)
 * @param name (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
bool profile_file_read(const Profile* p, const char* name, Buf* out) {
    return load_file(p, name, out);
}

/**
 * Write a file of the profile for another part of the browser.
 * @param p (const Profile*)
 * @param name (const char*)
 * @param data (Str)
 * @return (bool)
 */
bool profile_file_write(const Profile* p, const char* name, Str data) {
    return save_file(p, name, data);
}
