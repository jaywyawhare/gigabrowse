#include "ranges.h"
#include "net.h"
#include "os.h"
#include "window_priv.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>

enum { MOST_OF_FILE = 4, MOST_OF_HOST = 4, MOST_OF_ALL = 10, MOST_FAILS = 4 };

#define MIN_PIECE ((i64)1 << 20)
#define MIN_LEFT ((i64)4 << 20)
#define LONG_S 1.0
#define BEGIN_MS 400.0
#define ROUND_MS 250.0
#define SAVE_MS 3000.0
#define HANG_MS 15000.0
#define EASE_MS 30000.0

typedef struct Span {
    Download* d;
    i64 from, at, end;
    i64 asked;
    NetRequest* req;
    bool lead;
    bool good;
    f64 since;
    f64 rate;
    i64 was;
} Span;

struct Ranges {
    VEC(Span*) spans;
    char *url, *host;
    char* why;
    int most, cap;
    int fails;
    i64 since_fail;
    f64 retry;
    f64 failed;
    f64 saved;
    bool laid;
    PartsMap map, next;
    MapSync* sync;
};

/**
 * Free the ranges of a download with their requests; d->req stays.
 * @param d (Download*)
 * @return (void)
 */
static void ranges_free(Download* d) {
    Ranges* r = d->ranges;
    d->ranges = NULL;
    for (size_t i = 0; i < r->spans.n; i++) {
        net_cancel(r->spans.p[i]->req);
        free(r->spans.p[i]);
    }
    vec_free(&r->spans);
    map_sync_leave(r->sync);
    free(r->url);
    free(r->host);
    free(r->why);
    free(r);
}

/**
 * Tell whether a span waits for bytes of an answer.
 * @param s (const Span*)
 * @return (bool)
 */
static bool busy(const Span* s) { return s->req || (s->lead && s->d->req); }

/**
 * Count the connections that a download uses.
 * @param d (const Download*)
 * @return (int)
 */
int ranges_busy(const Download* d) {
    int n = 0;
    if (d->state != DL_ACTIVE || !d->ranges)
        return d->state == DL_ACTIVE && !d->judging;
    for (size_t i = 0; i < d->ranges->spans.n; i++)
        n += busy(d->ranges->spans.p[i]);
    return n;
}

/**
 * Return the first span that is not whole, or NULL.
 * @param r (const Ranges*)
 * @return (Span*)
 */
static Span* first_gap(const Ranges* r) {
    for (size_t i = 0; i < r->spans.n; i++)
        if (r->spans.p[i]->at < r->spans.p[i]->end)
            return r->spans.p[i];
    return NULL;
}

/**
 * Return the span that comes with d->req, or NULL.
 * @param r (const Ranges*)
 * @return (Span*)
 */
static Span* lead_of(const Ranges* r) {
    for (size_t i = 0; i < r->spans.n; i++)
        if (r->spans.p[i]->lead)
            return r->spans.p[i];
    return NULL;
}

/**
 * Add a span.
 * @param d (Download*)
 * @param i (size_t) its place
 * @param from (i64)
 * @param at (i64)
 * @param end (i64)
 * @return (Span*)
 */
static Span* span_add(Download* d, size_t i, i64 from, i64 at, i64 end) {
    Span* s = xcalloc(1, sizeof *s);
    *s      = (Span){.d = d, .from = from, .at = at, .end = end, .was = at, .since = now_ms()};
    vec_insert(&d->ranges->spans, i, s);
    return s;
}

/**
 * Take a span off the list and free it.
 * @param r (Ranges*)
 * @param i (size_t)
 * @return (void)
 */
static void span_remove(Ranges* r, size_t i) {
    free(r->spans.p[i]);
    vec_remove(&r->spans, i);
}

/**
 * Return the place of a span in the list.
 * @param r (const Ranges*)
 * @param s (const Span*)
 * @return (size_t)
 */
static size_t place_of(const Ranges* r, const Span* s) {
    size_t i = 0;
    while (r->spans.p[i] != s)
        i++;
    return i;
}

/**
 * Note in a map what is there now.
 * @param d (const Download*)
 * @param m (PartsMap*)
 * @return (void)
 */
static void note(const Download* d, PartsMap* m) {
    const Ranges* r = d->ranges;
    map_begin(m, d->total, d->tag);
    m->turn = r->map.turn;
    for (size_t i = 0; i < r->spans.n && m->n < MAP_SPANS; i++) {
        const Span* s = r->spans.p[i];
        if (s->at > s->from || !i)
            m->spans[m->n++] = (MapSpan){s->from, s->at};
    }
}

/**
 * Make the file one with holes, which it is told by from now on.
 * @param d (Download*)
 * @return (bool)
 */
static bool lay(Download* d) {
    Ranges* r = d->ranges;
    if (r->laid)
        return true;
    if (!os_can_leave_holes(d->fd))
        return false;
    note(d, &r->map);
    if (!map_write(d->fd, &r->map) || !map_write(d->fd, &r->map))
        return false;
    r->saved       = now_ms();
    return r->laid = true;
}

/**
 * Write from time to time what is there, after it has reached the disk, for a crash.
 * @param d (Download*)
 * @param now (f64)
 * @return (void)
 */
static void save_round(Download* d, f64 now) {
    Ranges* r = d->ranges;
    bool ok   = false;
    if (r->sync) {
        if (!map_synced(r->sync, &ok))
            return;
        r->sync = NULL;
        if (ok) {
            r->next.turn = r->map.turn;
            r->map       = r->next;
            map_write(d->fd, &r->map);
        }
    } else if (r->laid && now - r->saved > SAVE_MS && d->got != map_got(&r->map)) {
        r->saved = now;
        note(d, &r->next);
        r->sync = map_sync(d->part);
    }
}

/**
 * End the ranges of a download that ends or stops.
 * @param d (Download*) with its file open; its requests have ended or are ended here
 * @param whole (bool) it is to be a whole file now; else the parts are kept as they are
 * @return (bool) false with errno when it could not be written
 */
bool ranges_close(Download* d, bool whole) {
    Ranges* r = d->ranges;
    if (!r)
        return true;
    bool laid = r->laid, ok = true;
    PartsMap m;
    note(d, &m);
    ranges_free(d);
    if (laid && whole)
        ok = os_cut(d->fd, (u64)d->total);
    else if (laid)
        ok = os_sync(d->fd) && map_write(d->fd, &m);
    return ok;
}

/**
 * Take up the parts of a file that has a map.
 * @param d (Download*) with its file open, and total and tag known; got and base are set
 * @return (bool) false when there is none that can be used
 */
bool ranges_open(Download* d) {
    PartsMap m;
    if (d->total <= 0 || !d->tag || !*d->tag || !map_read(d->fd, d->total, d->tag, &m))
        return false;
    d->ranges       = xcalloc(1, sizeof *d->ranges);
    d->ranges->map  = m;
    d->ranges->laid = true;
    for (u32 i = 0; i < m.n; i++)
        span_add(d, i, m.spans[i].from, m.spans[i].at,
                 i + 1 < m.n ? m.spans[i + 1].from : d->total);
    d->got      = map_got(&m);
    Span* first = first_gap(d->ranges);
    d->base     = first ? first->at : d->total;
    if (d->base <= 0) {
        ranges_free(d);
        return false;
    }
    if (first)
        first->lead = true;
    return true;
}

/**
 * Tell how much of an unfinished file is there that is longer than the whole one.
 * @param part (const char*)
 * @param total (i64)
 * @param tag (Str)
 * @return (i64) 0 when there is nothing that can be used
 */
i64 ranges_got(const char* part, i64 total, Str tag) {
    char name[MAP_TAG];
    PartsMap m;
    int fd = os_open(part, OS_READ | OS_NOFOLLOW);
    snprintf(name, sizeof name, STR_FMT, STR_ARG(tag));
    i64 got = fd >= 0 && total > 0 && map_read(fd, total, name, &m) ? map_got(&m) : 0;
    if (fd >= 0)
        os_close(fd);
    return got;
}

/**
 * Go on over one connection: with the answer that brings all from its start if it is still there,
 * else by asking for the rest behind the first part.
 * @param d (Download*)
 * @return (void)
 */
static void collapse(Download* d) {
    Ranges* r        = d->ranges;
    const Span *lead = lead_of(r), *gap = first_gap(r);
    bool alive = lead && d->req && lead == gap;
    bool laid  = r->laid;
    i64 kept   = gap ? gap->at : d->total;
    if (!alive && d->req) {
        net_cancel(d->req);
        d->req = NULL;
    }
    ranges_free(d);
    d->single = true;
    d->got    = kept;
    if (laid && !os_cut(d->fd, (u64)kept)) {
        download_broken(d, strerror(errno));
        return;
    }
    if (!alive)
        download_ask_rest(d, kept);
}

/**
 * Note a fault, so that less is asked for and later.
 * @param d (Download*) with holes
 * @param why (const char*)
 * @param wait_s (f64) as the server says; 0: it does not
 * @return (void)
 */
static void fault(Download* d, const char* why, f64 wait_s) {
    Ranges* r = d->ranges;
    f64 now   = now_ms();
    char* own = str_dupz(str_c(why));
    free(r->why);
    r->why  = own;
    r->most = MAX(1, MIN(r->most, ranges_busy(d)));
    if (r->since_fail >= MIN_PIECE)
        r->fails = 0;
    if (now >= r->retry)
        r->fails++;
    r->since_fail = 0;
    r->failed     = now;
    r->retry      = now + MAX(wait_s, (f64)(1 << MIN(r->fails, 5)) / 2) * 1000;
}

/**
 * Deal with a request for a part that brings nothing more.
 * @param s (Span*) without a request by now
 * @param why (const char*)
 * @return (void)
 */
static void span_failed(Span* s, const char* why) {
    Download* d = s->d;
    s->good     = false;
    if (!d->ranges->laid || str_starts(str_c(why), S("danger: ")) ||
        str_starts(str_c(why), S("blocked: ")))
        collapse(d);
    else
        fault(d, why, 0);
}

/**
 * Read how long a server wants to be left alone.
 * @param h (const Headers*)
 * @return (f64) seconds, a minute at most
 */
static f64 retry_after(const Headers* h) {
    Str v = headers_get(h, S("Retry-After"));
    f64 s = 0;
    for (size_t i = 0; i < v.n && ch_digit(v.p[i]) && s < 60; i++)
        s = s * 10 + (v.p[i] - '0');
    return MIN(s, 60);
}

/**
 * Have fewer connections for good, as the server does not want so many.
 * @param d (Download*) with holes
 * @param a (const NetResponse*)
 * @return (void)
 */
static void refused(Download* d, const NetResponse* a) {
    char why[80];
    snprintf(why, sizeof why, tr("server error %d"), a->status);
    fault(d, why, retry_after(&a->headers));
    d->ranges->cap = d->ranges->most;
}

/**
 * Take a refusal of the request for the rest that was made when no other was left.
 * @param d (Download*)
 * @param a (const NetResponse*)
 * @return (bool) true: it is asked for once more later
 */
bool ranges_refused(Download* d, const NetResponse* a) {
    Ranges* r = d->ranges;
    if (!r || !r->laid || (a->status != 429 && a->status != 503) || r->fails >= MOST_FAILS)
        return false;
    Span* s = lead_of(r);
    net_cancel(d->req);
    d->req = NULL;
    if (s)
        s->lead = false;
    refused(d, a);
    return true;
}

/**
 * Let the answer that has brought a span go on into the next one, if that is empty and nobody else
 * brings it.
 * @param r (Ranges*)
 * @param s (Span*)
 * @return (bool)
 */
static bool goes_on(Ranges* r, Span* s) {
    size_t i   = place_of(r, s) + 1;
    Span* next = i < r->spans.n ? r->spans.p[i] : NULL;
    if (next && next->req && !r->laid) {
        net_cancel(next->req);
        next->req = NULL;
    }
    if (!next || busy(next) || next->at > next->from || s->asked <= s->end)
        return false;
    s->end = MIN(next->end, s->asked);
    if (s->end == next->end)
        span_remove(r, i);
    else
        next->from = next->at = next->was = s->end;
    return true;
}

/**
 * Put a span that is whole together with the one behind it.
 * @param r (Ranges*)
 * @param s (Span*) without a request
 * @return (void)
 */
static void join(Ranges* r, Span* s) {
    size_t i = place_of(r, s);
    s->lead = s->good = false;
    if (i + 1 >= r->spans.n)
        return;
    r->spans.p[i + 1]->from = s->from;
    span_remove(r, i);
}

/**
 * Write what has come to its place.
 * @param s (Span*)
 * @param data (Str)
 * @return (void) s, and the ranges, may be gone after it
 */
static void span_data(Span* s, Str data) {
    Download* d = s->d;
    Ranges* r   = d->ranges;
    s->since    = now_ms();
    while (data.n) {
        size_t n = MIN(data.n, (size_t)(s->end - s->at));
        if (!os_write_at(d->fd, data.p, n, (u64)s->at)) {
            download_broken(d, strerror(errno));
            return;
        }
        s->at += (i64)n;
        d->got += (i64)n;
        r->since_fail += (i64)n;
        data = str_sub(data, n, data.n);
        if (s->at < s->end || goes_on(r, s))
            continue;
        if (s->lead && d->req) {
            net_cancel(d->req);
            d->req = NULL;
        }
        net_cancel(s->req);
        s->req = NULL;
        join(r, s);
        if (!first_gap(r))
            download_whole(d);
        break;
    }
    download_touched(d);
}

/**
 * Take what the answer in d->req brings.
 * @param d (Download*) with ranges
 * @param data (Str)
 * @return (void)
 */
void ranges_data(Download* d, Str data) {
    Span* s = lead_of(d->ranges);
    if (s)
        span_data(s, data);
}

/**
 * Take the end of the answer in d->req.
 * @param d (Download*) d->req is NULL by now
 * @param err (const char*) or NULL
 * @return (bool) false: the caller has to deal with it, as there are no parts
 */
bool ranges_over(Download* d, const char* err) {
    Span* s = d->ranges ? lead_of(d->ranges) : NULL;
    if (!s || !d->ranges->laid || (err && str_starts(str_c(err), S("danger: "))))
        return false;
    s->lead = false;
    span_failed(s, err ? err : "http: connection lost");
    return true;
}

/**
 * Tell whether an answer is the part that was asked for, of the version that the rest is of.
 * @param s (Span*) s->asked is set to where it ends
 * @param h (const Headers*)
 * @return (bool)
 */
static bool right_part(Span* s, const Headers* h) {
    const Download* d = s->d;
    i64 from, to, total;
    Str tag = headers_get(h, S("ETag")), date = headers_get(h, S("Last-Modified"));
    if (!str_eq(tag, str_c(d->tag)) && !str_eq(date, str_c(d->tag)))
        return false;
    if (headers_get(h, S("Content-Encoding")).n || !resume_range(h, &from, &to, &total) ||
        from != s->at || to < from || to >= s->asked || total != d->total)
        return false;
    s->asked = to + 1;
    return true;
}

/**
 * Callback: take the head of the answer to a request for a part.
 * @param ud (void*) Span
 * @param a (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* a) {
    Span* s     = ud;
    Download* d = s->d;
    if (a->status == 206 && right_part(s, &a->headers) && lay(d)) {
        s->good  = true;
        s->since = now_ms();
        return;
    }
    if (a->status >= 400 && a->status != 416 && d->ranges->laid) {
        net_cancel(s->req);
        s->req = NULL;
        refused(d, a);
        return;
    }
    collapse(d);
}

/**
 * Callback: take bytes of a part.
 * @param ud (void*) Span
 * @param data (Str)
 * @return (void)
 */
static void on_data(void* ud, Str data) {
    Span* s = ud;
    if (s->good)
        span_data(s, data);
}

/**
 * Callback: a request for a part has ended before the part was there.
 * @param ud (void*) Span
 * @param err (const char*) or NULL
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    Span* s   = ud;
    s->req    = NULL;
    Ranges* r = s->d->ranges;
    if (!err && s->good && s->at == s->asked && r->since_fail >= MIN_PIECE) {
        s->good = false;
        return;
    }
    span_failed(s, err ? err : "http: connection lost");
}

/**
 * Ask for a part.
 * @param s (Span*)
 * @return (void) s may be gone after it
 */
static void span_ask(Span* s) {
    Download* d = s->d;
    s->asked    = s->end;
    s->since    = now_ms();
    s->was      = s->at;
    s->rate     = 0;
    s->good     = false;
    if (!ranges_busy(d)) {
        s->lead  = true;
        s->asked = d->total;
        download_ask_rest(d, s->at);
        return;
    }
    char range[60];
    Headers h = {0};
    snprintf(range, sizeof range, "bytes=%lld-%lld", (long long)s->at, (long long)s->end - 1);
    headers_add(&h, S("Range"), str_c(range));
    headers_add(&h, S("If-Range"), str_c(d->tag));
    NetCallbacks cb = {.ud = s, .headers = on_headers, .data = on_data, .done = on_done};
    s->req          = download_fetch(d, str_c(d->ranges->url), &h, &cb);
    headers_free(&h);
    if (!s->req)
        span_failed(s, "connect: failed");
}

/**
 * Count the connections of all downloads.
 * @param host (const char*) of this server only; NULL: all
 * @return (int)
 */
static int busy_with(const char* host) {
    int n = 0;
    EACH_APP(a) {
        for (size_t i = 0; i < a->prof.dls.n; i++) {
            const Download* d = a->prof.dls.p[i];
            const char* from  = d->ranges && d->ranges->host ? d->ranges->host : d->host;
            if (!host || (from && !strcmp(from, host)))
                n += ranges_busy(d);
        }
    }
    return n;
}

/**
 * Return how long the rest of a span will take.
 * @param s (const Span*)
 * @return (f64) seconds
 */
static f64 time_left(const Span* s) { return (f64)(s->end - s->at) / MAX(s->rate, 1); }

/**
 * Return a part to ask for: one that nobody brings, or half of what is slowest to come.
 * @param d (Download*)
 * @param split (bool*) set for the latter
 * @return (Span*) NULL when all are on their way and none is worth another connection
 */
static Span* next_part(Download* d, bool* split) {
    Ranges* r = d->ranges;
    Span* s   = NULL;
    *split    = false;
    for (size_t i = 0; i < r->spans.n; i++) {
        Span* o = r->spans.p[i];
        if (o->at < o->end && !busy(o))
            return o;
        if (o->good && o->rate > 0 && o->end - o->at >= 2 * MIN_PIECE &&
            (!s || time_left(o) > time_left(s)))
            s = o;
    }
    if (!s || time_left(s) < LONG_S)
        return NULL;
    *split  = true;
    i64 end = s->end;
    s->end  = s->at + (end - s->at) / 2;
    return span_add(d, place_of(r, s) + 1, s->end, s->end, end);
}

/**
 * Ask for more parts, as many as are allowed and worth it.
 * @param d (Download*)
 * @param now (f64)
 * @return (void)
 */
static void widen(Download* d, f64 now) {
    for (bool split = false; !split && d->state == DL_ACTIVE && d->ranges;) {
        const Ranges* r = d->ranges;
        const int n     = ranges_busy(d);
        if (!n && r->fails >= MOST_FAILS) {
            char* why = str_dupz(str_c(r->why));
            download_broken(d, why);
            free(why);
            return;
        }
        if (now < r->retry ||
            (n && (n >= MIN(r->most, MOST_OF_FILE) || !r->url ||
                   busy_with(r->host) >= MOST_OF_HOST || busy_with(NULL) >= MOST_OF_ALL)))
            return;
        if (!r->laid && (now - d->t0 < BEGIN_MS || d->total - d->got < MIN_LEFT))
            return;
        Span* s = next_part(d, &split);
        if (!s)
            return;
        span_ask(s);
    }
}

/**
 * Tell whether an answer names the version of its file for sure.
 * @param d (const Download*)
 * @param h (const Headers*)
 * @return (bool)
 */
static bool strong(const Download* d, const Headers* h) {
    if (d->tag[0] == '"')
        return true;
    f64 date = http_date(headers_get(h, S("Date"))), changed = http_date(str_c(d->tag));
    return !isnan(date) && !isnan(changed) && date - changed >= 1000;
}

/**
 * See whether a file that begins to come, or goes on, may come in parts, and get ready for that.
 * @param d (Download*) with total and tag known, d->got bytes being there
 * @param a (const NetResponse*) in d->req
 * @return (void)
 */
void ranges_begin(Download* d, const NetResponse* a) {
    const Url* u = &a->raw_url;
    bool can     = a->status == 206;
    can |= str_ieq(http_trim(headers_get(&a->headers, S("Accept-Ranges"))), S("bytes"));
    if (!d->ranges && (d->single || d->once || downloads_rate() || !can || !d->tag || !*d->tag ||
                       d->total - d->got < MIN_LEFT || a->from_cache || a->raw_served ||
                       !str_starts(u->href, S("http")) || !strong(d, &a->headers)))
        return;
    f64 now = now_ms();
    if (!d->ranges) {
        d->ranges = xcalloc(1, sizeof *d->ranges);
        Span* all = span_add(d, 0, 0, d->got, d->total);
        all->lead = true;
    }
    Ranges* r = d->ranges;
    Span* s   = lead_of(r) ? lead_of(r) : first_gap(r);
    s->lead = s->good = true;
    s->asked          = d->total;
    s->since          = now;
    if (!r->cap)
        r->most = r->cap = MOST_OF_FILE;
    set_z(&r->url, u->href);
    set_z(&r->host, u->host);
    r->failed = now;
}

/**
 * Forget all parts, as the file comes anew from its start.
 * @param d (Download*)
 * @return (void)
 */
void ranges_drop(Download* d) {
    if (!d->ranges)
        return;
    d->single |= d->ranges->laid;
    ranges_free(d);
}

/**
 * Follow how fast something comes.
 * @param rate (f64*) bytes in a second; the last seconds count most
 * @param more (i64) bytes since the last time
 * @param ms (f64) since then
 * @return (void)
 */
static void follow(f64* rate, i64 more, f64 ms) {
    f64 now = (f64)more / ms * 1000, part = 1 - exp(-ms / 1500);
    *rate = *rate > 0 ? *rate + (now - *rate) * part : now;
}

/**
 * Give up requests that bring nothing any more; their parts are asked for again.
 * @param d (Download*)
 * @param now (f64)
 * @return (void)
 */
static void unhang(Download* d, f64 now) {
    for (size_t i = 0; d->ranges && d->ranges->laid && i < d->ranges->spans.n; i++) {
        Span* s = d->ranges->spans.p[i];
        if (!busy(s) || now - s->since < HANG_MS * (1 << MIN(d->ranges->fails, 2)))
            continue;
        if (s->lead) {
            net_cancel(d->req);
            d->req = NULL;
        }
        net_cancel(s->req);
        s->req  = NULL;
        s->lead = false;
        span_failed(s, "timeout: connection without an answer");
    }
}

/**
 * See to the parts of a download.
 * @param d (Download*) active
 * @param now (f64)
 * @param ms (f64) since the last time
 * @return (void)
 */
static void parts_round(Download* d, f64 now, f64 ms) {
    Ranges* r = d->ranges;
    for (size_t i = 0; i < r->spans.n; i++) {
        Span* s = r->spans.p[i];
        if (s->good && busy(s))
            follow(&s->rate, s->at - s->was, ms);
        s->was = s->at;
    }
    if (r->most < r->cap && now - r->failed > EASE_MS) {
        r->most++;
        r->failed = now;
    }
    save_round(d, now);
    unhang(d, now);
    widen(d, now);
}

/**
 * Follow the downloads of the App at work, and see to their parts.
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 ranges_pump(f64 now) {
    f64 next = INFINITY;
    dl_login_pump();
    downloads_turn();
    net_set_save_rate(downloads_rate());
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        if (d->state != DL_ACTIVE || d->judging || d->queued || dl_login_waits(d))
            continue;
        next   = MIN(next, net_pace_turn(browser_net(jar_browser(d->jar))));
        f64 ms = now - d->round;
        if (!d->round) {
            d->round = now;
            d->was   = d->got;
        } else if (ms >= ROUND_MS) {
            follow(&d->rate, MAX(d->got - d->was, 0), ms);
            d->round = now;
            d->was   = d->got;
            if (d->ranges)
                parts_round(d, now, ms);
            if (d->state == DL_ACTIVE && !d->judging)
                download_touched(d);
        }
        next = MIN(next, d->round + ROUND_MS);
    }
    return next;
}

/**
 * Tell which parts of a file have come, for a bar that shows them.
 * @param d (const Download*) of a known size
 * @param out (DlBar*) at least DL_BARS
 * @return (int) how many there are, from left to right
 */
int ranges_bars(const Download* d, DlBar* out) {
    f64 total = (f64)MAX(d->total, 1);
    if (!d->ranges) {
        out[0] = (DlBar){0, (f32)CLAMP((f64)d->got / total, 0, 1)};
        return 1;
    }
    int n = 0;
    for (size_t i = 0; i < d->ranges->spans.n && n < DL_BARS; i++) {
        const Span* s = d->ranges->spans.p[i];
        if (s->at > s->from)
            out[n++] = (DlBar){(f32)((f64)s->from / total), (f32)((f64)s->at / total)};
    }
    return n;
}
