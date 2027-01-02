#include "dev.h"
#include "shell.h"
#include "os.h"
#include <errno.h>
#include <openssl/crypto.h>
#include <stdio.h>

enum { POST_MOST = 8 << 20 };

/**
 * Append the decoded last part of the path of a URL; nothing when it ends with a slash.
 * @param url (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void last_path_part(Str url, Buf* out) {
    ptrdiff_t scheme = str_find(url, S("://"));
    if (scheme <= 0)
        return;
    size_t end = 0, start = (size_t)scheme + 3;
    while (end < url.n && url.p[end] != '?' && url.p[end] != '#')
        end++;
    size_t a = end;
    while (a > start && url.p[a - 1] != '/')
        a--;
    if (a > start)
        url_percent_decode(str_sub(url, a, end), out);
}

/**
 * Tell whether a code point has no place in a file name: controls, surrogates and the direction
 * marks that would disguise the extension.
 * @param cp (u32)
 * @return (bool)
 */
static bool bad_in_name(u32 cp) {
    bool control = cp < 32 || (cp >= 0x7f && cp < 0xa0);
    bool bidi = (cp >= 0x2028 && cp <= 0x202e) || cp == 0x061c || (cp >= 0x2066 && cp <= 0x2069) ||
                cp == 0x200e || cp == 0x200f;
    return control || bidi || cp == CP_BAD || (cp >= 0xd800 && cp < 0xe000);
}

/**
 * Cut a file name to 180 bytes, keeping an extension of up to 15.
 * @param name (Buf*)
 * @return (void)
 */
static void shorten_name(Buf* name) {
    Str s      = buf_str(name);
    size_t dot = s.n;
    while (dot && s.p[dot - 1] != '.')
        dot--;
    Buf t      = {0};
    size_t ext = dot && s.n - dot < 16 ? s.n - dot + 1 : 0, keep = 180 - ext;
    while (keep && ((u8)s.p[keep] & 0xc0) == 0x80)
        keep--;
    buf_puts(&t, str_sub(s, 0, keep));
    buf_puts(&t, str_sub(s, s.n - ext, s.n));
    buf_free(name);
    *name = t;
}

/**
 * Append a safe file name for a download, from the server's name or else the URL.
 * @param url (Str)
 * @param name (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void safe_name(Str url, Str name, Buf* out) {
    Buf decoded = {0};
    name        = str_trim(name);
    if (!name.n) {
        last_path_part(url, &decoded);
        name = str_trim(buf_str(&decoded));
    }
    bool gap = false;
    for (const char *p = name.p, *e = name.p + name.n; p < e;) {
        u32 cp         = utf8_next(&p, e);
        const bool bad = bad_in_name(cp);
        if (cp != 0x200c && cp != 0x200d && !bad && cp_is_gap(cp))
            cp = ' ';
        if (bad || (cp == '.' && !out->n) || (cp == ' ' && gap))
            continue;
        gap = cp == ' ';
        buf_put_cp(out, cp == '/' || cp == '\\' || cp == ':' ? '_' : cp);
    }
    if (out->n > 180)
        shorten_name(out);
    while (out->n && out->p[out->n - 1] == ' ')
        out->n--;
    os_safe_name(out);
    if (!out->n)
        buf_puts(out, S("download"));
    buf_free(&decoded);
}

/**
 * Return the folder for files whose place nobody has chosen.
 * @return (const char*)
 */
static const char* the_folder(void) { return app.dl_dir ? app.dl_dir : os_folder(OS_DOWNLOADS); }

/**
 * Make that folder if it is not there.
 * @return (void)
 */
static void make_folder(void) { os_make_dir(the_folder()); }

/**
 * Return a path in ~/Downloads that no file or running download has; the caller frees it.
 * @param name (Str)
 * @param own (const char*) partial file of the download that asks, which is not in its way; or NULL
 * @return (char*)
 */
static char* free_path(Str name, const char* own) {
    make_folder();
    Buf b = {0};
    OsStat st, mine;
    const bool has = own && os_stat(own, &mine) && mine.id;
    size_t dot     = name.n;
    while (dot && name.p[dot - 1] != '.')
        dot--;
    Str stem = dot > 1 ? str_sub(name, 0, dot - 1) : name,
        ext  = dot > 1 ? str_sub(name, dot - 1, name.n) : S("");
    if (str_ends(stem, S(".tar"))) {
        ext = str_n(name.p + stem.n - 4, name.n - stem.n + 4);
        stem.n -= 4;
    }
    for (int i = 1; i < 10000; i++) {
        b.n = 0;
        buf_printf(&b, "%s/" STR_FMT, the_folder(), STR_ARG(stem));
        if (i > 1)
            buf_printf(&b, " (%d)", i);
        buf_puts(&b, ext);
        size_t n = b.n;
        buf_puts(&b, S(".download"));
        buf_putc(&b, 0);
        bool busy = os_exists(b.p) && !(has && os_stat(b.p, &st) && st.id == mine.id);
        b.n       = n;
        b.p[n]    = 0;
        b.n++;
        if (!busy && !os_exists(b.p))
            break;
    }
    return b.p;
}

/**
 * Return a path in ~/Downloads that no file or running download has; the caller frees it.
 * @param name (Str)
 * @return (char*)
 */
char* downloads_new_path(Str name) { return free_path(name, NULL); }

/**
 * Repaint what shows a download, at most every 100 ms while it is active.
 * @param d (Download*)
 * @return (void)
 */
void download_touched(Download* d) {
    f64 now = now_ms();
    if (d->state == DL_ACTIVE && now - d->painted < 100)
        return;
    d->painted = now;
    dev_download(d);
    for (size_t i = 0; i < app.wins.n; i++)
        win_dirty(app.wins.p[i], DIRTY(L_CHROME) | DIRTY(L_POPUP));
    pages_touch(LIB_DOWNLOADS);
}

/**
 * Delete the partial file of a download.
 * @param d (Download*)
 * @return (void)
 */
static void drop_part(Download* d) {
    if (d->part)
        os_remove(d->part);
    free(d->part);
    d->part = NULL;
}

/**
 * Overwrite and forget the form that a download answers: it can hold passwords.
 * @param d (Download*)
 * @return (void)
 */
static void drop_post(Download* d) {
    if (d->post.n)
        OPENSSL_cleanse(d->post.p, d->post.n);
    buf_free(&d->post);
    free(d->ctype);
    d->ctype  = NULL;
    d->repost = false;
}

/**
 * Return the most that downloads may take in a second.
 * @return (i64) bytes; 0: as much as there is
 */
i64 downloads_rate(void) {
    static const i64 rates[] = {0, 100 << 10, 500 << 10, 1 << 20, 5 << 20};
    return rates[MIN(app_home()->prof.set.dl_speed, ARRAY_LEN(rates) - 1)];
}

/**
 * Tell whether one more download may ask for its file now.
 * @param d (const Download*) the one that would
 * @return (bool)
 */
static bool may_start(const Download* d) {
    const int most = app_home()->prof.set.dl_at_once;
    int running    = 0;
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        const Download* o = app.prof.dls.p[i];
        running += o != d && o->state == DL_ACTIVE && !o->queued && !o->judging;
    }
    return !most || running < most;
}

/**
 * Return the name of the file of a download.
 * @param d (const Download*)
 * @return (const char*)
 */
static const char* file_of(const Download* d) {
    const char* slash = strrchr(d->path, '/');
    return slash ? slash + 1 : d->path;
}

/**
 * Give a whole file its name; d->err says why it did not get it.
 * @param d (Download*)
 * @return (void)
 */
static void put_in_place(Download* d) {
    if (!d->chosen && os_exists(d->path)) {
        char* path = downloads_new_path(str_c(file_of(d)));
        free(d->path);
        d->path = path;
    }
    d->state = DL_DONE;
    if (d->chosen ? os_rename(d->part, d->path) : os_rename_new(d->part, d->path)) {
        plat_downloaded(d->path);
        return;
    }
    d->state = DL_FAILED;
    free(d->err);
    d->err = str_dupz(str_c(strerror(errno)));
}

/**
 * Show a download that waits for an answer, and say so.
 * @param d (const Download*)
 * @return (void)
 */
static void call_for(const Download* d) {
    Win* w = app_front();
    if (!w)
        return;
    if (w->focus != FOCUS_SITE && !w->omni.open)
        w->dl_open = true;
    w->dl_came = now_ms();
    Buf b      = {0};
    held_words(d, &b);
    access_say(w, "%s, " STR_FMT ". %s", file_of(d), STR_ARG(buf_str(&b)), held_question(d));
    buf_free(&b);
}

/**
 * Take the verdict on a whole file: one that can do things waits, others get their name.
 * @param id (u32)
 * @param path (const char*) not used
 * @param v (FileVerdict)
 * @return (void)
 */
static void judged(u32 id, const char* path, FileVerdict v) {
    Download* d = NULL;
    for (size_t i = 0; i < app.prof.dls.n; i++)
        if (app.prof.dls.p[i]->judging == id)
            d = app.prof.dls.p[i];
    if (!d)
        return;
    d->judging       = 0;
    d->verdict       = v;
    d->when          = wall_ms();
    const bool plain = v.kind == FK_PLAIN || app.dl_how;
    if (plain)
        put_in_place(d);
    if (!plain || (d->state == DL_FAILED && os_exists(d->part))) {
        d->state = DL_HELD;
        call_for(d);
    }
    profile_save_downloads(&app.prof);
    download_touched(d);
}

/**
 * Tell whether what has come of a download can be used later.
 * @param d (const Download*)
 * @return (bool)
 */
static bool can_resume(const Download* d) { return d->part && d->got > 0 && d->tag && *d->tag; }

/**
 * End an active download: close the file and have it judged, or delete the partial one unless it
 * can go on later.
 * @param d (Download*)
 * @param state (u8) DL_DONE, DL_FAILED or DL_CANCELED
 * @param err (const char*)
 * @return (void)
 */
static void finish(Download* d, u8 state, const char* err) {
    if (d->state != DL_ACTIVE)
        return;
    char* why = err ? str_dupz(str_c(err)) : NULL;
    if (!ranges_close(d, state == DL_DONE) && state == DL_DONE) {
        state = DL_FAILED;
        why   = str_dupz(str_c(strerror(errno)));
    }
    if (d->fd >= 0 && !os_close(d->fd) && state == DL_DONE) {
        state = DL_FAILED;
        why   = str_dupz(str_c(strerror(errno)));
    }
    free(d->err);
    d->err     = why;
    d->fd      = -1;
    d->req     = NULL;
    d->queued  = false;
    d->judging = 0;
    d->when    = wall_ms();
    d->rate = d->round = 0;
    if (state == DL_DONE) {
        const char* name = file_of(d);
        d->judging       = judge_ask(d->part, str_c(d->sent ? d->sent : name), str_c(name), judged);
        dl_login_free(d);
        drop_post(d);
        plat_wake();
        return;
    }
    d->state = state == DL_FAILED && can_resume(d) ? DL_STOPPED : state;
    if (d->state != DL_STOPPED) {
        dl_login_free(d);
        drop_post(d);
        drop_part(d);
    }
    plat_wake();
    if (d->state == DL_STOPPED && !app.quitting && !d->paused)
        call_for(d);
    profile_save_downloads(&app.prof);
    download_touched(d);
}

/**
 * End an active download whose answer is of no use, without waiting for the rest of it.
 * @param d (Download*)
 * @param err (const char*)
 * @return (void)
 */
static void give_up(Download* d, const char* err) {
    net_cancel(d->req);
    finish(d, DL_FAILED, err);
}

/**
 * End an active download that cannot go on.
 * @param d (Download*)
 * @param why (const char*)
 * @return (void)
 */
void download_broken(Download* d, const char* why) { give_up(d, why); }

/**
 * End an active download all parts of which are there.
 * @param d (Download*)
 * @return (void)
 */
void download_whole(Download* d) { finish(d, DL_DONE, NULL); }

/**
 * Append the value of a parameter of a header such as `attachment; filename="a b.zip"`.
 * @param header (Str)
 * @param name (Str)
 * @param out (Buf*)
 * @return (bool) false when it is not there
 */
static bool header_param(Str header, Str name, Buf* out) {
    for (size_t i = 0; i < header.n;) {
        bool quoted = false;
        size_t a    = i;
        for (; i < header.n && (quoted || header.p[i] != ';'); i++) {
            if (quoted && header.p[i] == '\\' && i + 1 < header.n)
                i++;
            else if (header.p[i] == '"')
                quoted = !quoted;
        }
        Str part     = str_trim(str_sub(header, a, i++));
        ptrdiff_t eq = str_find_ch(part, '=');
        if (eq < 0 || !str_ieq(str_trim(str_sub(part, 0, (size_t)eq)), name))
            continue;
        Str v = str_trim(str_sub(part, (size_t)eq + 1, part.n));
        if (v.n < 2 || v.p[0] != '"') {
            buf_puts(out, v);
            return true;
        }
        for (size_t k = 1; k < v.n && v.p[k] != '"'; k++) {
            if (v.p[k] == '\\' && k + 1 < v.n)
                k++;
            buf_putc(out, v.p[k]);
        }
        return true;
    }
    return false;
}

/**
 * Return the path for the partial file of a download that begins or gets another name.
 * @param path (const char*) the file that it will be
 * @return (char*)
 */
char* downloads_part(const char* path) {
    char* apart = app.prof.incognito ? parts_new(path) : NULL;
    if (apart)
        return apart;
    Buf part = {0};
    buf_printf(&part, "%s.download", path);
    buf_putc(&part, 0);
    return part.p;
}

/**
 * Give a running download another name, its partial file too, which keeps others off the name.
 * @param d (Download*)
 * @param name (Str) a safe one
 * @return (void)
 */
static void rename_active(Download* d, Str name) {
    char* path = free_path(name, d->part);
    if (!strcmp(path, d->path)) {
        free(path);
        return;
    }
    char* part = downloads_part(path);
    if (os_rename(d->part, part)) {
        free(d->path);
        free(d->part);
        d->path = path;
        d->part = part;
        return;
    }
    free(path);
    free(part);
}

/**
 * Name the file as the server says, unless the user or the page has chosen a name.
 * @param d (Download*)
 * @param header (Str) Content-Disposition
 * @return (void)
 */
static void take_name(Download* d, Str header) {
    Buf v = {0}, name = {0}, safe = {0};
    if (header_param(header, S("filename*"), &v)) {
        Str s        = buf_str(&v);
        ptrdiff_t q  = str_find_ch(s, '\'');
        Str rest     = q < 0 ? S("") : str_sub(s, (size_t)q + 1, s.n);
        ptrdiff_t q2 = str_find_ch(rest, '\'');
        if (q2 >= 0 && str_ieq(str_sub(s, 0, (size_t)q), S("utf-8")))
            url_percent_decode(str_sub(rest, (size_t)q2 + 1, rest.n), &name);
    }
    if (!name.n)
        header_param(header, S("filename"), &name);
    if (str_trim(buf_str(&name)).n) {
        safe_name(S(""), buf_str(&name), &safe);
        if (!d->chosen)
            rename_active(d, buf_str(&safe));
        d->unnamed = false;
        free(d->sent);
        d->sent = str_dupz(buf_str(&name));
    }
    buf_free(&v);
    buf_free(&name);
    buf_free(&safe);
}

/**
 * Give a file whose name has no ending the one that its type is known by, or it would not open.
 * @param d (Download*)
 * @param type (Str) Content-Type
 * @return (void)
 */
static void add_ending(Download* d, Str type) {
    static const struct {
        const char *type, *ending;
    } known[] = {
        {"application/pdf", ".pdf"},
        {"application/zip", ".zip"},
        {"application/x-zip-compressed", ".zip"},
        {"application/json", ".json"},
        {"application/rtf", ".rtf"},
        {"application/epub+zip", ".epub"},
        {"application/msword", ".doc"},
        {"application/vnd.ms-excel", ".xls"},
        {"application/vnd.ms-powerpoint", ".ppt"},
        {"application/vnd.openxmlformats-officedocument.wordprocessingml.document", ".docx"},
        {"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", ".xlsx"},
        {"application/vnd.openxmlformats-officedocument.presentationml.presentation", ".pptx"},
        {"text/plain", ".txt"},
        {"text/csv", ".csv"},
        {"text/calendar", ".ics"},
        {"image/jpeg", ".jpg"},
        {"image/png", ".png"},
        {"image/gif", ".gif"},
        {"image/webp", ".webp"},
        {"image/avif", ".avif"},
        {"image/svg+xml", ".svg"},
        {"audio/mpeg", ".mp3"},
        {"audio/mp4", ".m4a"},
        {"video/mp4", ".mp4"},
        {"video/webm", ".webm"},
    };

    ptrdiff_t end = str_find_ch(type, ';');
    type          = str_trim(end < 0 ? type : str_sub(type, 0, (size_t)end));
    const char* s = strrchr(d->path, '/');
    if (strchr(s ? s : d->path, '.'))
        return;
    for (size_t i = 0; i < ARRAY_LEN(known); i++)
        if (str_ieq(type, str_c(known[i].type))) {
            Buf name = {0};
            buf_printf(&name, "%s%s", s ? s + 1 : d->path, known[i].ending);
            rename_active(d, buf_str(&name));
            buf_free(&name);
            return;
        }
}

static void ask(Download* d);

/**
 * Take the answer to a request for the rest of a file.
 * @param d (Download*)
 * @param r (const NetResponse*)
 * @return (bool) true when there is no more to learn from it
 */
static bool take_rest(Download* d, const NetResponse* r) {
    switch (resume_answer(d, r)) {
    case RESUME_GOES_ON:
        ranges_begin(d, r);
        return true;
    case RESUME_WHOLE:
        net_cancel(d->req);
        finish(d, DL_DONE, NULL);
        return true;
    case RESUME_ASK_ANEW:
        net_cancel(d->req);
        d->req = NULL;
        if (d->once)
            finish(d, DL_FAILED, "the server cannot send the rest");
        else if (resume_empty(d))
            ask(d);
        else
            finish(d, DL_FAILED, strerror(errno));
        return true;
    case RESUME_ANEW:
        if (resume_empty(d))
            return false;
        give_up(d, strerror(errno));
        return true;
    default:
        return false;
    }
}

/**
 * Take the size and the name from the response headers and note a server error.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    Download* d = ud;
    if (dl_login_wants(d, r) || (d->base > 0 && take_rest(d, r)))
        return;
    Str len = headers_get(&r->headers, S("content-length")),
        enc = headers_get(&r->headers, S("content-encoding"));
    if (ranges_refused(d, r))
        return;
    if (r->status >= 400 || d->base > 0) {
        char e[80];
        snprintf(e, sizeof e, tr("server error %d"), r->status);
        give_up(d, e);
        return;
    }
    if (r->status == 206) {
        give_up(d, "the server sent only a part of it");
        return;
    }
    if (r->raw_url.host.n) {
        free(d->host);
        d->host = str_dupz(r->raw_url.host);
    }
    d->repost &= !r->redirected;
    resume_note(d, &r->headers);
    quarantine_source(d->part, r->raw_url.href);
    if (len.p && !enc.n) {
        char t[24];
        size_t n = MIN(len.n, sizeof t - 1);
        memcpy(t, len.p, n);
        t[n]        = 0;
        long long v = strtoll(t, NULL, 10);
        d->total    = v > 0 ? v : -1;
    }
    bool guess = d->unnamed;
    if (guess)
        take_name(d, headers_get(&r->headers, S("content-disposition")));
    if (!d->chosen && guess == d->unnamed)
        add_ending(d, headers_get(&r->headers, S("content-type")));
    ranges_begin(d, r);
    profile_save_downloads(&app.prof);
    dev_download(d);
}

/**
 * Write a piece of the body to the partial file, noting an error.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void on_data(void* ud, Str s) {
    Download* d = ud;
    if (d->state != DL_ACTIVE)
        return;
    if (d->ranges) {
        ranges_data(d, s);
        return;
    }
    if (!os_write_at(d->fd, s.p, s.n, (u64)d->got)) {
        const char* why = strerror(errno);
        os_cut(d->fd, (u64)d->got);
        give_up(d, why);
        return;
    }
    d->got += (i64)s.n;
    download_touched(d);
}

/**
 * Deal with an answer that has ended well and is not as long as it should be, as a server can say
 * that it sends the rest and send less.
 * @param d (Download*)
 * @return (bool) false when all is there
 */
static bool too_short(Download* d) {
    enum { ENOUGH = 1 << 20 };

    if (d->total <= 0 || d->got == d->total || (d->got > d->total && !d->base))
        return false;
    if (d->got > d->total) {
        resume_empty(d);
        finish(d, DL_FAILED, "the server sent only a part of it");
    } else if (d->base > 0 && !d->once && d->got - d->base >= ENOUGH && can_resume(d))
        download_ask_rest(d, d->got);
    else
        finish(d, DL_FAILED, "the server sent only a part of it");
    return true;
}

/**
 * End a download when its response has ended, err being NULL for success.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    Download* d = ud;
    d->req      = NULL;
    if (ranges_over(d, err) || (!err && too_short(d)))
        return;
    Buf why = {0};
    if (err && str_starts(str_c(err), S("danger: "))) {
        danger_words(str_c(err + 8), &why);
        buf_putc(&why, 0);
        err    = why.p;
        d->got = 0;
    } else if (err && str_starts(str_c(err), S("blocked: insecure")))
        err = "blocked, as others could have changed it on its way (no HTTPS)";
    finish(d, err ? DL_FAILED : DL_DONE, err);
    buf_free(&why);
}

/**
 * Take downloads off the list from the oldest on when it is too long.
 * @return (void)
 */
static void trim_list(void) {
    for (size_t i = 0; app.prof.dls.n > 200 && i < app.prof.dls.n;) {
        Download* d = app.prof.dls.p[i];
        if (d->state == DL_ACTIVE || dl_asks(d)) {
            i++;
            continue;
        }
        download_free(d);
        vec_remove(&app.prof.dls, i);
    }
}

/**
 * End the downloads to a file that the user now replaces.
 * @param to (const char*)
 * @return (void)
 */
static void replace_file(const char* to) {
    Buf part = {0};
    buf_printf(&part, "%s.download", to);
    buf_putc(&part, 0);
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        if ((d->state != DL_ACTIVE && !dl_asks(d)) || strcmp(d->part, part.p) != 0)
            continue;
        app_download_cancel(d);
        d->state = DL_CANCELED;
        drop_part(d);
    }
    os_remove(part.p);
    buf_free(&part);
}

static struct {
    NetRequest* r;
    Str got;
    const FormPost* sent;
} answer;

/**
 * Have the answer that was handed to us go to a download.
 * @param d (Download*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
static NetRequest* take_answer(Download* d, const NetCallbacks* cb) {
    NetRequest* r = answer.r;
    answer.r      = NULL;
    d->req        = r;
    net_hand_over(r, cb, answer.got);
    return r;
}

/**
 * Ask for the file of a download, or a part of it, with its sign-ins and all that guards it.
 * @param d (const Download*)
 * @param url (Str) its own address, or the one that the file came from in the end
 * @param h (const Headers*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) or NULL
 */
NetRequest* download_fetch(const Download* d, Str url, const Headers* h, const NetCallbacks* cb) {
    bool first  = cb->ud == d;
    Headers all = {0};
    for (size_t i = 0; i < h->n; i++)
        headers_add(&all, h->p[i].name, h->p[i].value);
    dl_login_add(d, url, &all);
    const bool form = d->repost && first;
    if (form && d->ctype && *d->ctype)
        headers_add(&all, S("content-type"), str_c(d->ctype));
    net_set_save_rate(downloads_rate());
    NetFetch f    = {.method     = form ? S("POST") : S("GET"),
                     .url        = url,
                     .headers    = &all,
                     .body       = form ? buf_str(&d->post) : S(""),
                     .origin     = str_c(d->origin),
                     .top_origin = str_c(d->top),
                     .barred     = d->top != NULL,
                     .mode       = MODE_NAVIGATE,
                     .cred       = CRED_INCLUDE,
                     .redirect   = first && !form ? REDIR_FOLLOW : REDIR_ERROR,
                     .dest       = d->top ? S("iframe") : S("document"),
                     .discreet   = first && block_on(url),
                     .save       = true,
                     .apart      = !first,
                     .priority   = -1};
    NetRequest* r = net_fetch(browser_net(jar_browser(d->jar)), &f, cb);
    headers_free(&all);
    return r;
}

/**
 * Ask for the file of a download, or for the rest of it.
 * @param d (Download*) active, with its file open
 * @return (void)
 */
static void ask(Download* d) {
    Headers h = {0};
    resume_ask(d, &h);
    NetCallbacks cb = {.ud = d, .headers = on_headers, .data = on_data, .done = on_done};
    NetRequest* r   = answer.r ? take_answer(d, &cb) : download_fetch(d, dl_login_url(d), &h, &cb);
    headers_free(&h);
    if (d->state != DL_ACTIVE || d->judging)
        return;
    if (r)
        d->req = r;
    else
        finish(d, DL_FAILED, "could not start");
}

/**
 * Ask for a file now, or have the download wait until others are done.
 * @param d (Download*) active, with its file open
 * @return (void)
 */
static void ask_in_turn(Download* d) {
    d->queued = !may_start(d);
    if (!d->queued)
        ask(d);
}

/**
 * Begin with the downloads that wait, as far as their turn has come.
 * @return (void)
 */
void downloads_turn(void) {
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        if (d->state != DL_ACTIVE || !d->queued || !may_start(d))
            continue;
        d->queued = false;
        d->t0     = now_ms();
        ask(d);
        download_touched(d);
    }
}

/**
 * Go on with a download whose server has asked for a name and a password.
 * @param d (Download*) active, without a request
 * @param ok (bool) false: the user has given none
 * @return (void)
 */
void download_login(Download* d, bool ok) {
    if (ok)
        ask(d);
    else
        finish(d, DL_FAILED, "the server wants a name and a password");
    download_touched(d);
}

/**
 * Ask for the rest of a file by the address that the user asked for.
 * @param d (Download*) active, without a request
 * @param from (i64)
 * @return (void)
 */
void download_ask_rest(Download* d, i64 from) {
    d->base = from;
    ask(d);
}

/**
 * Let a download that was cut off go on, from its start when the server cannot do otherwise.
 * @param d (Download*)
 * @return (void)
 */
static void resume(Download* d) {
    if ((d->once && (!d->repost || !resume_repost(d))) || d->state != DL_STOPPED)
        return;
    if (d->jar && !jar_used(d->jar))
        d->jar = 0;
    if (!app.b || !browser_net(jar_browser(d->jar)))
        return;
    d->state  = DL_ACTIVE;
    d->t0     = now_ms();
    d->paused = false;
    d->single = false;
    free(d->err);
    d->err = NULL;
    if (!resume_open(d))
        finish(d, DL_FAILED, "what had come of it is gone");
    else if (d->total > 0 && d->got == d->total)
        finish(d, DL_DONE, NULL);
    else
        ask_in_turn(d);
    download_touched(d);
    plat_wake();
}

/**
 * Download url to to_path, or to a new file in ~/Downloads when that is NULL, for the user.
 * @param jar (int) the sign-ins to do it with
 * @param url (Str)
 * @param name (Str)
 * @param to (const char*)
 * @return (void)
 */
void app_download(int jar, Str url, Str name, const char* to) {
    app_download_from(jar, url, name, to, S(""), S(""));
}

/**
 * Download url like app_download, for a page of this origin; empty when the user asked.
 * @param jar (int)
 * @param url (Str)
 * @param name (Str)
 * @param to (const char*)
 * @param origin (Str)
 * @param top (Str) origin of the tab when a frame in it asked: the frame may be a third party
 * @return (void)
 */
void app_download_from(int jar, Str url, Str name, const char* to, Str origin, Str top) {
    if (!app.b || !browser_net(jar_browser(jar)))
        return;
    if (to)
        replace_file(to);
    Download* d = xcalloc(1, sizeof *d);
    Buf tidy    = {0};
    address_tidy(url, &tidy);
    d->url = str_dupz(buf_str(&tidy));
    buf_free(&tidy);
    d->total  = -1;
    d->t0     = now_ms();
    d->when   = wall_ms();
    d->jar    = jar;
    d->chosen = to || app.dl_how == SAVES_NAMED;
    if (app.dl_how)
        d->guid = dev_guid();
    d->once = answer.r && answer.sent;
    if (d->once && str_eq(answer.sent->method, S("POST")) && answer.sent->body.n <= POST_MOST) {
        d->repost = true;
        d->ctype  = str_dupz(answer.sent->type);
        buf_puts(&d->post, answer.sent->body);
    }
    d->origin = str_dupz(origin);
    d->top    = top.n ? str_dupz(top) : NULL;
    Url from;
    if (url_parse(origin, NULL, &from)) {
        d->host = from.host.n ? str_dupz(from.host) : NULL;
        url_free(&from);
    }
    if (to)
        d->path = str_dupz(str_c(to));
    else {
        Buf n = {0};
        safe_name(url, name, &n);
        d->path = downloads_new_path(app.dl_how == SAVES_NAMED ? str_c(d->guid) : buf_str(&n));
        n.n     = 0;
        if (str_trim(name).n)
            buf_puts(&n, name);
        else
            last_path_part(url, &n);
        d->sent    = str_dupz(buf_str(&n));
        d->unnamed = !str_trim(name).n;
        buf_free(&n);
    }
    d->part = downloads_part(d->path);
    d->fd   = os_open(d->part, OS_WRITE | OS_CREATE | OS_NEW | OS_NOFOLLOW | OS_PUBLIC);
    int why = errno;
    vec_push(&app.prof.dls, d);
    trim_list();
    if (d->fd < 0) {
        free(d->part);
        d->part = NULL;
        finish(d, DL_FAILED, strerror(why));
        return;
    }
    os_from_network(d->fd, d->part, APP_NAME);
    if (!str_starts(url, S("http")))
        quarantine_source(d->part, origin);
    if (answer.r)
        ask(d);
    else
        ask_in_turn(d);
    profile_save_downloads(&app.prof);
    Win* w = app_front();
    if (w) {
        w->dl_open = w->focus != FOCUS_SITE;
        w->dl_came = now_ms();
        omni_clear(&w->omni);
    }
    download_touched(d);
    plat_wake();
}

/**
 * Save an answer that a page is getting to a new file in ~/Downloads.
 * @param jar (int) the sign-ins of the page
 * @param r (NetRequest*) taken over
 * @param got (Str) what has come of the body
 * @param url (Str)
 * @param origin (Str)
 * @param top (Str)
 * @param sent (const FormPost*) the form that it is the answer to, which asking for the address
 * does not give again; or NULL
 * @return (bool)
 */
bool app_download_answer(int jar, NetRequest* r, Str got, Str url, Str origin, Str top,
                         const FormPost* sent) {
    if (!app.b || !browser_net(jar_browser(jar)))
        return false;
    answer.r    = r;
    answer.got  = got;
    answer.sent = sent;
    app_download_from(jar, url, S(""), NULL, origin, top);
    if (answer.r) {
        net_cancel(answer.r);
        answer.r = NULL;
    }
    return true;
}

/**
 * Cancel a download that is still active and delete its partial file.
 * @param d (Download*)
 * @return (void)
 */
void app_download_cancel(Download* d) {
    if (d->state != DL_ACTIVE)
        return;
    if (d->req)
        net_cancel(d->req);
    finish(d, DL_CANCELED, NULL);
}

/**
 * Tell whether a download can be paused: it can go on later, and is not whole yet.
 * @param d (const Download*)
 * @return (bool)
 */
bool dl_can_pause(const Download* d) {
    return d->state == DL_ACTIVE && !d->judging && can_resume(d);
}

/**
 * Stop a download until the user resumes it.
 * @param d (Download*)
 * @return (void)
 */
void app_download_pause(Download* d) {
    if (!dl_can_pause(d))
        return;
    d->paused = true;
    give_up(d, NULL);
}

/**
 * End an active download with the browser; what can go on at the next start stays.
 * @param d (Download*)
 * @return (void)
 */
void app_download_stop(Download* d) {
    if (d->state != DL_ACTIVE)
        return;
    if (d->queued) {
        os_close(d->fd);
        d->fd     = -1;
        d->queued = false;
        d->state  = DL_STOPPED;
        d->offer  = true;
        return;
    }
    if (d->req)
        net_cancel(d->req);
    d->offer = can_resume(d) && !d->once;
    finish(d, d->offer ? DL_FAILED : DL_CANCELED, NULL);
}

/**
 * Give a download that waits its name, or let one that was cut off go on.
 * @param d (Download*)
 * @return (void)
 */
void app_download_keep(Download* d) {
    if (d->state == DL_STOPPED)
        resume(d);
    if (d->state != DL_HELD)
        return;
    put_in_place(d);
    if (d->state == DL_FAILED && os_exists(d->part)) {
        Buf b    = {0};
        d->state = DL_HELD;
        buf_printf(&b, tr("%s could not be kept: %s"), file_of(d), d->err);
        buf_putc(&b, 0);
        if (app_front())
            win_toast(app_front(), b.p, 0);
        buf_free(&b);
    } else if (d->state == DL_FAILED)
        drop_part(d);
    profile_save_downloads(&app.prof);
    download_touched(d);
}

/**
 * Delete the file of a download that waits or was cut off, and the download from the list.
 * @param d (Download*)
 * @return (void)
 */
void app_download_delete(Download* d) {
    if (!dl_asks(d))
        return;
    os_remove(d->part);
    for (size_t i = 0; i < app.prof.dls.n; i++)
        if (app.prof.dls.p[i] == d) {
            vec_remove(&app.prof.dls, i);
            break;
        }
    profile_save_downloads(&app.prof);
    download_touched(d);
    download_free(d);
}

/**
 * Open a file that has been judged now, or show it in its folder.
 * @param id (u32) not used
 * @param path (const char*)
 * @param v (FileVerdict)
 * @return (void)
 */
static void open_judged(u32 id, const char* path, FileVerdict v) {
    if (v.kind == FK_PLAIN)
        plat_open_file(path);
    else
        plat_reveal(path);
}

/**
 * Open a downloaded file, or show it in its folder when it could do more than show something.
 * @param d (const Download*)
 * @return (void)
 */
void app_download_open(const Download* d) {
    if (ext_open_package(app_front(), d->path))
        return;
    Str name = str_c(file_of(d));
    judge_ask(d->path, name, name, open_judged);
}

/**
 * Download the address of a download again, from the start and to a new file.
 * @param d (const Download*)
 * @return (void)
 */
void app_download_again(const Download* d) {
    if (d->once) {
        if (app_front())
            win_toast(app_front(), "This was the answer to a form. Send the form again", 0);
        return;
    }
    const char* slash = strrchr(d->path, '/');
    char* url         = str_dupz(str_c(d->url));
    char* name        = str_dupz(str_c(slash ? slash + 1 : d->path));
    char* origin      = str_dupz(str_c(d->origin));
    char* top         = str_dupz(str_c(d->top));
    app_download_from(jar_used(d->jar) ? d->jar : 0, str_c(url), d->unnamed ? S("") : str_c(name),
                      NULL, str_c(origin), str_c(top));
    free(origin);
    free(top);
    free(url);
    free(name);
}

/**
 * Free a download that is in no list.
 * @param d (Download*)
 * @return (void)
 */
void download_free(Download* d) {
    dl_login_free(d);
    drop_post(d);
    free(d->top);
    free(d->url);
    free(d->path);
    free(d->part);
    free(d->err);
    free(d->sent);
    free(d->guid);
    free(d->host);
    free(d->origin);
    free(d->tag);
    free(d);
}
