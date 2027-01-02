#include "net.h"
#include "os.h"
#include "shell.h"
#include "window_priv.h"
#include <stdio.h>

/**
 * Note by what the server can tell later that its file is still the same.
 * @param d (Download*)
 * @param h (const Headers*) of the answer that brings the file from its start
 * @return (void)
 */
void resume_note(Download* d, const Headers* h) {
    Str tag = headers_get(h, S("ETag")), date = headers_get(h, S("Last-Modified"));
    tag              = !tag.n || str_starts(tag, S("W/")) ? date : tag;
    const bool parts = str_ieq(str_trim(headers_get(h, S("Accept-Ranges"))), S("bytes"));
    const bool again = !d->once || (d->repost && parts);
    set_z(&d->tag, !again || headers_get(h, S("Content-Encoding")).n || tag.n > 200 ? S("") : tag);
}

/**
 * Ask the user whether the form that a download answers is to be sent once more.
 * @param d (const Download*)
 * @return (bool)
 */
bool resume_repost(const Download* d) {
    Win* w = app_front();
    return w && plat_dialog(w, 1, "Send the form again?",
                            S("This file is the answer to a form. To get the rest of it, the form "
                              "has to be sent once more, which can repeat an order or a message."),
                            S(""), NULL, NULL) == 1;
}

/**
 * Ask for the rest of a file only.
 * @param d (const Download*)
 * @param h (Headers*) of the request
 * @return (void)
 */
void resume_ask(const Download* d, Headers* h) {
    char range[40];
    if (d->base <= 0)
        return;
    snprintf(range, sizeof range, "bytes=%lld-", (long long)d->base);
    headers_add(h, S("Range"), str_c(range));
    headers_add(h, S("If-Range"), str_c(d->tag));
}

/**
 * Read a number at the start of a text.
 * @param s (Str*) set to what is after it
 * @return (i64) -1 when there is none
 */
static i64 take_number(Str* s) {
    i64 v    = 0;
    size_t i = 0;
    for (; i < s->n && ch_digit(s->p[i]) && v < (i64)1 << 58; i++)
        v = v * 10 + (s->p[i] - '0');
    *s = str_sub(*s, i, s->n);
    return i ? v : -1;
}

/**
 * Read Content-Range: "bytes 5-9/10", or "bytes" and "*" in place of what is not known.
 * @param h (const Headers*)
 * @param from (i64*)
 * @param to (i64*) the last byte
 * @param total (i64*) all three -1 when unknown
 * @return (bool)
 */
bool resume_range(const Headers* h, i64* from, i64* to, i64* total) {
    Str s = headers_get(h, S("Content-Range"));
    if (!str_ieq(str_sub(s, 0, 6), S("bytes ")))
        return false;
    s     = str_sub(s, 6, s.n);
    *from = take_number(&s);
    if (*from >= 0 && !str_starts(s, S("-")))
        return false;
    s   = str_sub(s, 1, s.n);
    *to = take_number(&s);
    if (!str_starts(s, S("/")))
        return false;
    s      = str_sub(s, 1, s.n);
    *total = take_number(&s);
    return true;
}

/**
 * Tell what the answer to a request for the rest of a file means, and learn its size from it.
 * @param d (Download*)
 * @param r (const NetResponse*)
 * @return (ResumeAnswer)
 */
ResumeAnswer resume_answer(Download* d, const NetResponse* r) {
    i64 from, to, total;
    Str tag  = headers_get(&r->headers, S("ETag")),
        date = headers_get(&r->headers, S("Last-Modified"));
    if (r->status != 206 && r->status != 416)
        return r->status < 300 ? RESUME_ANEW : RESUME_REFUSED;
    if (!resume_range(&r->headers, &from, &to, &total))
        return RESUME_ASK_ANEW;
    if (r->status == 416)
        return total == d->base && (d->total < 0 || d->total == total) ? RESUME_WHOLE
                                                                       : RESUME_ASK_ANEW;
    bool same = str_eq(tag, str_c(d->tag)) || str_eq(date, str_c(d->tag));
    if (!same || headers_get(&r->headers, S("Content-Encoding")).n)
        return RESUME_ASK_ANEW;
    if (from != d->base || (total >= 0 && d->total >= 0 && total != d->total))
        return RESUME_ASK_ANEW;
    d->total = total >= 0 ? total : d->total;
    return RESUME_GOES_ON;
}

/**
 * Empty the partial file, to write it from its start.
 * @param d (Download*) with d->fd open
 * @return (bool)
 */
bool resume_empty(Download* d) {
    ranges_drop(d);
    d->got = d->base = 0;
    d->total         = -1;
    return os_empty(d->fd);
}

/**
 * Open the partial file of a download to go on with it.
 * @param d (Download*) d->got and d->base are set to what is there
 * @return (bool) false when it is gone
 */
bool resume_open(Download* d) {
    OsStat st;
    d->fd  = os_open(d->part, OS_READ | OS_WRITE | OS_NOFOLLOW);
    d->got = 0;
    if (d->fd < 0 || !os_stat_fd(d->fd, &st) || !st.file)
        return false;
    if (d->total > 0 && (i64)st.size > d->total)
        return ranges_open(d) || resume_empty(d);
    d->got = d->base = (i64)st.size;
    bool fits        = d->total < 0 || d->got <= d->total;
    if (!fits || ((!d->tag || !*d->tag) && d->got != d->total))
        return resume_empty(d);
    return true;
}

/**
 * Find the partial file of a download that was running when the browser ended.
 * @param d (Download*) from the list on the disk; stopped, or failed when there is no file
 * @param total (i64) -1 when it is not known
 * @param tag (Str) as resume_note took it
 * @param fresh (bool) the user has not been asked yet
 * @return (void)
 */
void resume_load(Download* d, i64 total, Str tag, bool fresh) {
    OsStat st;
    Buf part = {0};
    buf_printf(&part, "%s.download", d->path);
    buf_putc(&part, 0);
    d->part  = part.p;
    d->state = DL_FAILED;
    d->err   = str_dupz(S("it was cut off"));
    if (!os_stat(d->part, &st) || !st.file)
        return;
    if (d->once || !str_starts(str_c(d->url), S("http"))) {
        os_remove(d->part);
        return;
    }
    free(d->err);
    d->err   = NULL;
    d->state = DL_STOPPED;
    d->got   = (i64)st.size;
    d->total = total > 0 ? total : -1;
    d->tag   = str_dupz(tag);
    d->offer = fresh;
    if (d->total > 0 && d->got > d->total)
        d->got = ranges_got(d->part, d->total, tag);
}

/**
 * Show the downloads that the end of the browser cut off, once.
 * @param w (Win*)
 * @return (void)
 */
void resume_offer(Win* w) {
    bool any = false;
    if (!w)
        return;
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        any |= app.prof.dls.p[i]->offer;
        app.prof.dls.p[i]->offer = false;
    }
    if (!any)
        return;
    w->dl_open = true;
    win_dirty(w, DIRTY_UI);
    profile_save_downloads(&app.prof);
}
