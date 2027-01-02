#include "http.h"
#include <stdio.h>

typedef enum { T_BASIC, T_CORS, T_OPAQUE } Taint;

typedef enum { UP_NEW, UP_TRIAL, UP_KEEP, UP_REFUSED } Upgrade;

#define TRIAL_MS 3000.0

#define PLAIN_SECONDS 3600.0

enum { MAX_PLAIN_HOSTS = 20000 };

struct Fetch {
    Net* net;
    NetRequest* r;
    Fetch *prev, *next;
    u64 id;
    Arena a;
    Str method, body, origin_s, referrer, policy, integrity, dest;
    Headers h;
    Origin origin, top;
    ReqMode mode;
    CredMode cred;
    RedirMode redirect;
    CacheMode cache;
    int priority;
    bool keepalive;
    bool force_preflight;
    bool connect_only;
    bool blob_found;
    bool discreet, withheld, save, apart, same_site, opaque_body, near_mixed, by_user, barred;
    u8 outside, near_ask;
    u32 near_from;
    bool at_door;
    Upgrade upgrade;
    f64 trial_end;
    Str trial_referrer;
    Buf blob_body, blob_type;
    Verdict* verdict;
    bool tells;
    const char* protocol;
    Headers seen;
    bool proxy_waits;
    bool parked, asked, held_end, held_live;
    Buf held;
    VEC(Url) urls;
    int redirects;
    Taint taint;
    Xfer x;
    bool in_preflight, preflighted, creds, validating, auth_tried, fresh_tried, pending_redirect,
        use_stored;
    CacheMode cmode;
    Str key, partition;
    CacheEnt* stored;
    f64 t_req, t_resp;
    int status;
    Str reason;
    Headers rh;
    bool from_cache;
    u8 embed;
    bool forgotten;
    bool whole, store, sniff, coded, headers_sent;
    Buf raw;
    Buf plain;
    Buf coding;
    bool unpacked;
    size_t delivered, next_try;
    u64 delivered_hash;
    f64 last_progress;
};

static void main_fetch(Fetch* f);
static void near_stop(Fetch* f, u8 bit);
static void network_or_cache(Fetch* f);
static bool commit_response(Fetch* f);
static bool body_chunk(Fetch* f, Str c);
static void body_end(Fetch* f);
static void plain_give(Fetch* f);

/**
 * Return the URL of the current hop; there must be one.
 * @param f (Fetch*)
 * @return (Url*)
 */
static Url* cur(Fetch* f) { return &f->urls.p[f->urls.n - 1]; }

/**
 * Copy a request for the network thread and resolve a blob: URL; does not start it.
 * @param n (Net*)
 * @param in (const NetFetch*)
 * @param r (NetRequest*)
 * @param verdict (Verdict*) of the host, or NULL
 * @return (Fetch*)
 */
Fetch* fetch_new(Net* n, const NetFetch* in, NetRequest* r, Verdict* verdict) {
    Fetch* f           = xcalloc(1, sizeof *f);
    f->net             = n;
    f->r               = r;
    f->method          = arena_str(&f->a, in->method.n ? method_normalize(in->method) : S("GET"));
    f->body            = arena_str(&f->a, in->body);
    f->origin_s        = arena_str(&f->a, in->origin);
    f->referrer        = arena_str(&f->a, in->referrer);
    f->policy          = arena_str(&f->a, in->referrer_policy);
    f->integrity       = arena_str(&f->a, in->integrity);
    f->dest            = arena_str(&f->a, in->dest);
    f->mode            = in->mode;
    f->cred            = in->mode == MODE_NAVIGATE ? CRED_INCLUDE : in->cred;
    f->redirect        = in->redirect;
    f->cache           = in->cache;
    f->priority        = in->priority;
    f->keepalive       = in->keepalive;
    f->force_preflight = in->force_preflight;
    f->discreet        = in->discreet;
    f->by_user         = in->by_user;
    f->withheld        = in->withheld;
    f->save            = in->save;
    f->apart           = in->apart;
    f->same_site       = in->same_site;
    f->embed           = in->embed;
    f->opaque_body     = in->opaque_body;
    f->barred          = in->barred;
    f->outside         = in->outside;
    f->near_ask        = in->near_ask;
    f->near_mixed      = in->near_mixed;
    f->near_from       = in->near_from;
    if (in->headers)
        for (size_t i = 0; i < in->headers->n; i++) {
            const Header* h = &in->headers->p[i];
            if (header_name_ok(h->name) && !request_header_stripped(h->name)) {
                Str v = http_trim(h->value);
                if (!header_value_ok(v))
                    continue;
                if (!headers_get(&f->h, h->name).p) {
                    headers_add(&f->h, h->name, v);
                    continue;
                }
                Buf all = {0};
                headers_get_all(&f->h, h->name, &all);
                buf_puts(&all, S(", "));
                buf_puts(&all, v);
                headers_set(&f->h, h->name, buf_str(&all));
                buf_free(&all);
            }
        }
    origin_parse(f->origin_s, &f->origin);
    origin_parse(in->top_origin, &f->top);
    Url u;
    if (url_parse(in->url, NULL, &u))
        vec_push(&f->urls, u);
    if (f->urls.n && str_eq(cur(f)->scheme, S("blob")) && n->blob_fn) {
        Str bare = cur(f)->href;
        if (cur(f)->has_fragment)
            bare.n -= cur(f)->fragment.n + 1;
        f->blob_found = n->blob_fn(n->blob_ud, bare, &f->blob_body, &f->blob_type);
    }
    f->verdict = verdict || !f->urls.n ? verdict : tap_local(n, cur(f), in);
    f->tells   = f->verdict && f->verdict->sent;
    return f;
}

/**
 * Make a new fetch end as soon as there is a connection for it, on its way at least.
 * @param f (Fetch*)
 * @return (void)
 */
void fetch_connect_only(Fetch* f) {
    f->connect_only = true;
    if (f->mode != MODE_NAVIGATE)
        f->cache = CACHE_NO_STORE;
}

/**
 * Free a fetch that is not in the list; use fetch_end for a running one.
 * @param f (Fetch*)
 * @return (void)
 */
void fetch_free(Fetch* f) {
    xfer_free(&f->x);
    cache_release(f->stored);
    for (size_t i = 0; i < f->urls.n; i++)
        url_free(&f->urls.p[i]);
    vec_free(&f->urls);
    headers_free(&f->h);
    headers_free(&f->rh);
    str_free(&f->reason);
    str_free(&f->key);
    str_free(&f->partition);
    origin_free(&f->origin);
    origin_free(&f->top);
    buf_free(&f->blob_body);
    buf_free(&f->blob_type);
    verdict_free(f->verdict);
    headers_free(&f->seen);
    buf_free(&f->held);
    buf_free(&f->raw);
    buf_free(&f->plain);
    buf_free(&f->coding);
    arena_free(&f->a);
    free(f);
}

/**
 * Decide the scheme of the current hop, ending a trial of https.
 * @param f (Fetch*)
 * @param how (Upgrade)
 * @return (void)
 */
static void trial_settle(Fetch* f, Upgrade how) {
    f->net->trials += (how == UP_TRIAL) - (f->upgrade == UP_TRIAL);
    f->upgrade = how;
}

/**
 * Take a fetch off the list, release its request and free it.
 * @param f (Fetch*)
 * @return (void)
 */
static void fetch_end(Fetch* f) {
    Net* n = f->net;
    trial_settle(f, UP_KEEP);
    if (f->prev)
        f->prev->next = f->next;
    else
        n->fetches = f->next;
    if (f->next)
        f->next->prev = f->prev;
    if (f->stored && !f->r)
        f->stored->revalidating = false;
    if (f->r) {
        f->r->f = NULL;
        req_unref(f->r);
    }
    fetch_free(f);
}

/**
 * Stop a running fetch without an event to the caller.
 * @param f (Fetch*)
 * @return (void)
 */
void fetch_cancel(Fetch* f) { fetch_end(f); }

/**
 * Go on reading a body that was paused because the consumer fell behind.
 * @param f (Fetch*)
 * @return (void)
 */
void fetch_resume(Fetch* f) {
    if (f->x.active && !f->in_preflight)
        xfer_pause(&f->x, false);
}

static void preflight_forget(Fetch* f);

/**
 * Report the end of a fetch, err being NULL on success, and free it.
 * @param f (Fetch*)
 * @param err (const char*)
 * @return (void)
 */
static void finish(Fetch* f, const char* err) {
    if (err && f->taint == T_CORS && f->urls.n)
        preflight_forget(f);
    if (f->r) {
        if (err)
            LOGI("net", STR_FMT ": %s", STR_ARG(f->urls.n ? str_sub(cur(f)->href, 0, 200) : S("")),
                 err);
        Event* e = xcalloc(1, sizeof *e);
        *e       = (Event){.type = EV_DONE, .r = f->r, .t = now_ms()};
        e->text  = err ? str_dupz(str_c(err)) : NULL;
        post_event(f->net, e);
    }
    fetch_end(f);
}

/**
 * Start a fetch made by fetch_new; it may be finished and freed when this returns.
 * @param n (Net*)
 * @param f (Fetch*)
 * @return (void)
 */
void fetch_begin(Net* n, Fetch* f) {
    f->id   = ++n->seq;
    f->next = n->fetches;
    if (n->fetches)
        n->fetches->prev = f;
    n->fetches = f;
    if (!f->urls.n) {
        finish(f, "url: invalid address");
        return;
    }
    if (!header_name_ok(f->method) || method_forbidden(f->method)) {
        finish(f, "http: method not allowed");
        return;
    }
    fetch_verdict(f, f->verdict);
}

/**
 * Make the host's changes to a copy of the response head.
 * @param f (Fetch*)
 * @return (void)
 */
static void edit_answer(Fetch* f) {
    headers_free(&f->seen);
    if (!f->verdict || !f->verdict->answer.n)
        return;
    for (size_t i = 0; i < f->rh.n; i++)
        headers_add(&f->seen, f->rh.p[i].name, f->rh.p[i].value);
    header_edits_apply(&f->seen, &f->verdict->answer);
}

/**
 * Return the response head as the page gets it; what is stored stays as the server sent it.
 * @param f (const Fetch*)
 * @return (const Headers*)
 */
static const Headers* head_seen(const Fetch* f) { return f->seen.n ? &f->seen : &f->rh; }

/**
 * Note the origins that a chain of redirects went through between its first and its last address,
 * a line each.
 * @param f (const Fetch*)
 * @param p (NetResponse*)
 * @return (void)
 */
static void note_via(const Fetch* f, NetResponse* p) {
    Buf b = {0};
    for (size_t i = 1; i + 1 < f->urls.n; i++) {
        url_origin(&f->urls.p[i], &b);
        buf_putc(&b, '\n');
    }
    if (b.n)
        p->raw_via = str_own(buf_str(&b));
    buf_free(&b);
}

/**
 * Note in an answer what was sent for it, if the host wants to know.
 * @param f (const Fetch*)
 * @param p (NetResponse*)
 * @return (void)
 */
static void note_sent(const Fetch* f, NetResponse* p) {
    if (!f->tells || f->from_cache)
        return;
    for (size_t i = 0; i < f->x.h.n; i++)
        headers_add(&p->raw_sent, f->x.h.p[i].name, f->x.h.p[i].value);
}

/**
 * Return the name of the protocol that an answer came with.
 * @param f (Fetch*) remembers it, as its connection may be gone before the host lets it go on
 * @return (const char*) empty when it did not come from the network
 */
static const char* spoken(Fetch* f) {
    static const char* const names[] = {
        [P_H1] = "http/1.1", [P_H2] = "h2", [P_WS] = "", [P_H3] = "h3"};
    if (f->from_cache)
        return "";
    if (f->x.reached)
        f->protocol = names[f->x.proto];
    return f->protocol ? f->protocol : "";
}

/**
 * Wait for the host and ask it about the response head, or about a redirect when moved.
 * @param f (Fetch*)
 * @param moved (bool)
 * @return (void)
 */
static void park(Fetch* f, bool moved) {
    f->parked      = true;
    f->held_live   = !moved && f->x.active;
    f->asked       = !moved;
    f->held_end    = false;
    f->held.n      = 0;
    NetResponse* p = xcalloc(1, sizeof *p);
    p->raw_status  = f->status;
    p->from_cache  = f->from_cache;
    p->protocol    = spoken(f);
    note_sent(f, p);
    for (size_t i = 0; i < f->rh.n; i++)
        if (!str_eq(f->rh.p[i].name, NEAR_NOTE))
            headers_add(&p->raw_headers, f->rh.p[i].name, f->rh.p[i].value);
    if (f->proxy_waits) {
        Buf at = {0};
        proxy_address(f->x.proxy, &at);
        p->raw_proxy = str_dupz(buf_str(&at));
        buf_free(&at);
    }
    Event* e = xcalloc(1, sizeof *e);
    *e       = (Event){.type = EV_ASK, .r = f->r, .resp = p};
    if (moved) {
        buf_puts(&e->data, cur(f)->href);
        e->text = str_dupz(f->method);
    }
    post_event(f->net, e);
}

/**
 * Append the changes of one list to those of another, which is left empty.
 * @param to (HeaderEdits*) gets both, its own last
 * @param first (HeaderEdits*)
 * @return (void)
 */
static void edits_before(HeaderEdits* to, HeaderEdits* first) {
    HeaderEdits sum = *first;
    for (size_t i = 0; i < to->n; i++)
        vec_push(&sum, to->p[i]);
    vec_free(to);
    *first = (HeaderEdits){0};
    *to    = sum;
}

/**
 * Add what was decided when a request was held to what was decided in the end.
 * @param v (Verdict*)
 * @param was (Verdict*) its lists are taken
 * @return (void)
 */
static void add_held(Verdict* v, Verdict* was) {
    v->ask |= was->ask;
    v->granted |= was->granted;
    edits_before(&v->send, &was->send);
    edits_before(&v->answer, &was->answer);
    if (v->to.n || v->fill)
        return;
    v->to     = was->to;
    v->body   = was->body;
    v->h      = was->h;
    v->local  = was->local;
    v->found  = was->found;
    was->to   = (Buf){0};
    was->body = (Buf){0};
    was->h    = (Headers){0};
}

/**
 * Give a request the address, method and body that the host wants it to have.
 * @param f (Fetch*)
 * @param v (const Verdict*)
 * @return (void)
 */
static void change_request(Fetch* f, const Verdict* v) {
    Url to;
    if (v->method.n && header_name_ok(buf_str(&v->method)))
        f->method = arena_str(&f->a, method_normalize(buf_str(&v->method)));
    if (v->posts)
        f->body = arena_str(&f->a, buf_str(&v->post));
    if (v->to.n && url_parse(buf_str(&v->to), NULL, &to)) {
        vec_push(&f->urls, to);
        f->redirects++;
    }
}

static void proxy_answered(Fetch* f);

/**
 * Take the host's verdict, or NULL when there is none, and go on with the fetch.
 * @param f (Fetch*)
 * @param v (Verdict*)
 * @return (void)
 */
void fetch_verdict(Fetch* f, Verdict* v) {
    const bool answer = f->parked && f->asked;
    f->parked         = false;
    if (v != f->verdict) {
        if (answer && v && f->verdict)
            edits_before(&v->answer, &f->verdict->answer);
        else if (v && f->verdict && f->verdict->hold)
            add_held(v, f->verdict);
        verdict_free(f->verdict);
        f->verdict = v;
    }
    f->tells |= v && v->sent;
    if (v && v->cancel) {
        finish(f, "blocked: by an extension");
        return;
    }
    if (v && v->hold) {
        f->parked = true;
        f->asked  = answer;
        return;
    }
    if (f->proxy_waits) {
        proxy_answered(f);
        return;
    }
    if (answer) {
        if (commit_response(f) && (!f->held.n || body_chunk(f, buf_str(&f->held)))) {
            if (f->held_end)
                body_end(f);
            else
                plain_give(f);
        }
        return;
    }
    if (v)
        change_request(f, v);
    if (f->redirects > MAX_REDIRECTS)
        finish(f, "http: too many redirects");
    else
        main_fetch(f);
}

/**
 * Tell whether the request has this destination.
 * @param f (Fetch*)
 * @param d (const char*)
 * @return (bool)
 */
static bool is_dest(Fetch* f, const char* d) { return str_eq(f->dest, str_c(d)); }

/**
 * Tell whether the request navigates a top-level document.
 * @param f (Fetch*)
 * @return (bool)
 */
static bool top_navigation(Fetch* f) {
    return f->mode == MODE_NAVIGATE && (is_dest(f, "document") || !f->dest.n);
}

/**
 * Return the origin of the top-level document a request belongs to; NULL when it makes that
 * document itself, or none has asked.
 * @param f (Fetch*)
 * @return (const Origin*)
 */
static const Origin* top_document(Fetch* f) {
    if (top_navigation(f) || (!f->top.present && !f->origin.present))
        return NULL;
    return f->top.present ? &f->top : &f->origin;
}

/**
 * Answer with a response made here: status, Content-Type and body.
 * @param f (Fetch*)
 * @param status (int)
 * @param type (Str)
 * @param body (Str)
 * @return (void)
 */
static void synthetic(Fetch* f, int status, Str type, Str body) {
    str_free(&f->reason);
    headers_free(&f->rh);
    f->status = status;
    f->reason = str_own(status == 200   ? S("OK")
                        : status == 206 ? S("Partial Content")
                        : status == 504 ? S("Gateway Timeout")
                                        : S(""));
    if (type.n)
        headers_add(&f->rh, S("Content-Type"), type);
    f->t_resp = now_ms();
    if (commit_response(f) && body_chunk(f, body))
        body_end(f);
}

/**
 * Answer a blob: request, including a Range, with the data resolved by fetch_new.
 * @param f (Fetch*)
 * @return (void)
 */
static void blob_fetch(Fetch* f) {
    if (!str_eq(f->method, S("GET"))) {
        finish(f, "http: method not allowed for blob");
        return;
    }
    if (!f->blob_found) {
        finish(f, "blob: not found");
        return;
    }
    size_t a = 0, b = f->blob_body.n;
    Str range  = headers_get(&f->h, S("Range"));
    int status = 200;
    char num[96];
    if (range.p) {
        if (range_parse(range, f->blob_body.n, &a, &b) != 1) {
            finish(f, "blob: range not satisfiable");
            return;
        }
        status = 206;
    }
    f->reason = str_own(status == 200 ? S("OK") : S("Partial Content"));
    f->status = status;
    snprintf(num, sizeof num, "%zu", b - a);
    headers_add(&f->rh, S("Content-Length"), str_c(num));
    MimeType m;
    bool typed = mime_parse(buf_str(&f->blob_type), &m);
    if (typed)
        mime_free(&m);
    headers_add(&f->rh, S("Content-Type"), typed ? buf_str(&f->blob_type) : S(""));
    if (status == 206) {
        snprintf(num, sizeof num, "bytes %zu-%zu/%zu", a, b - 1, f->blob_body.n);
        headers_add(&f->rh, S("Content-Range"), str_c(num));
    }
    if (commit_response(f) && body_chunk(f, str_sub(buf_str(&f->blob_body), a, b)))
        body_end(f);
}

typedef struct FileJob {
    Job j;
    u64 id;
    char* path;
    Buf body;
    const char *type, *err;
    bool listing;
} FileJob;

/**
 * Return the MIME type for the extension of a file path, "" when it is unknown.
 * @param p (Str)
 * @return (const char*)
 */
static const char* type_by_name(Str p) {
    static const struct {
        const char *ext, *type;
    } t[] = {
        {"html", "text/html"},
        {"htm", "text/html"},
        {"xhtml", "application/xhtml+xml"},
        {"xht", "application/xhtml+xml"},
        {"css", "text/css"},
        {"js", "text/javascript"},
        {"mjs", "text/javascript"},
        {"json", "application/json"},
        {"svg", "image/svg+xml"},
        {"xml", "text/xml"},
        {"txt", "text/plain"},
        {"md", "text/plain"},
        {"c", "text/plain"},
        {"h", "text/plain"},
        {"log", "text/plain"},
        {"png", "image/png"},
        {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},
        {"gif", "image/gif"},
        {"webp", "image/webp"},
        {"avif", "image/avif"},
        {"bmp", "image/bmp"},
        {"ico", "image/x-icon"},
        {"woff", "font/woff"},
        {"woff2", "font/woff2"},
        {"ttf", "font/ttf"},
        {"otf", "font/otf"},
        {"mp3", "audio/mpeg"},
        {"wav", "audio/wav"},
        {"mp4", "video/mp4"},
        {"webm", "video/webm"},
        {"pdf", "application/pdf"},
        {"wasm", "application/wasm"},
        {"zip", "application/zip"},
    };

    ptrdiff_t dot = -1;
    for (size_t i = p.n; i-- > 0 && p.p[i] != '/';)
        if (p.p[i] == '.') {
            dot = (ptrdiff_t)i;
            break;
        }
    if (dot >= 0)
        for (size_t i = 0; i < ARRAY_LEN(t); i++)
            if (str_ieq(str_sub(p, (size_t)dot + 1, p.n), str_c(t[i].ext)))
                return t[i].type;
    return "";
}

/**
 * Return the content type for the name of a file.
 * @param path (Str)
 * @return (const char*) "" when it is unknown
 */
const char* net_type_of(Str path) { return type_by_name(path); }

/**
 * Order C strings by their bytes, for qsort.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_name(const void* a, const void* b) {
    return strcmp(*(char* const*)a, *(char* const*)b);
}

/**
 * List the entries, each ended by a NUL: the engine makes a page of them.
 * @param j (FileJob*)
 * @return (void)
 */
static void list_dir(FileJob* j) {
    OsDir* d         = os_dir_open(j->path);
    VEC(char*) names = {0};
    if (!d) {
        j->err = "file: cannot be read";
        return;
    }
    for (const char* name; (name = os_dir_next(d));)
        if (name[0] != '.')
            vec_push(&names, str_dupz(str_c(name)));
    os_dir_close(d);
    if (names.n)
        qsort(names.p, names.n, sizeof *names.p, by_name);
    for (size_t i = 0; i < names.n; i++) {
        buf_put(&j->body, names.p[i], strlen(names.p[i]) + 1);
        free(names.p[i]);
    }
    vec_free(&names);
    j->type = "text/x-directory";
}

/**
 * Read the file, or list the directory, of a file job on a helper thread.
 * @param job (Job*)
 * @return (void)
 */
static void file_work(Job* job) {
    FileJob* j = (FileJob*)job;
    OsStat st;
    if (!os_stat(j->path, &st))
        j->err = "file: not found";
    else if (st.dir) {
        if (j->listing)
            list_dir(j);
        else
            j->err = "file: is a directory";
    } else if (!st.file || st.size > MAX_BODY_BUFFER || !file_read(j->path, &j->body))
        j->err = "file: cannot be read";
    else
        j->type = type_by_name(str_c(j->path));
}

/**
 * Free a file job.
 * @param job (Job*)
 * @return (void)
 */
static void file_drop(Job* job) {
    FileJob* j = (FileJob*)job;
    free(j->path);
    buf_free(&j->body);
    free(j);
}

/**
 * Pass the result of a file job to its fetch, if that still exists, and free the job.
 * @param n (Net*)
 * @param job (Job*)
 * @return (void)
 */
static void file_finish(Net* n, Job* job) {
    FileJob* j = (FileJob*)job;
    for (Fetch* f = n->fetches; f; f = f->next)
        if (f->id == j->id) {
            if (j->err)
                finish(f, j->err);
            else
                synthetic(f, 200, str_c(j->type), buf_str(&j->body));
            break;
        }
    file_drop(job);
}

/**
 * Read a local file on a helper thread; directories only for top-level navigations.
 * @param f (Fetch*)
 * @return (void)
 */
static void file_fetch(Fetch* f) {
    Buf p  = {0};
    Url* u = cur(f);
    url_percent_decode(u->path, &p);
    if ((u->host.n && !str_eq(u->host, S("localhost"))) || !p.n || memchr(p.p, 0, p.n)) {
        buf_free(&p);
        finish(f, "file: not found");
        return;
    }
    FileJob* j = xcalloc(1, sizeof *j);
    j->j       = (Job){NULL, file_work, file_finish, file_drop};
    j->id      = f->id;
    j->path    = str_dupz(buf_str(&p));
    j->listing = top_navigation(f);
    buf_free(&p);
    workers_push(f->net->workers, &j->j);
}

/**
 * Answer with the head and body in the verdict of the host.
 * @param f (Fetch*)
 * @param status (int)
 * @return (void)
 */
static void answer_with(Fetch* f, int status) {
    f->status = status;
    f->reason = str_own(f->verdict->reason.n ? buf_str(&f->verdict->reason)
                        : status == 200      ? S("OK")
                                             : S(""));
    f->rh     = f->verdict->h;
    f->t_resp = now_ms();
    Buf body  = f->verdict->body;

    f->verdict->h    = (Headers){0};
    f->verdict->body = (Buf){0};
    if (commit_response(f) && body_chunk(f, buf_str(&body)))
        body_end(f);
    buf_free(&body);
}

/**
 * Answer with a file of an extension that the host has looked up.
 * @param f (Fetch*)
 * @return (void)
 */
static void extension_file(Fetch* f) {
    if (f->verdict->found)
        answer_with(f, 200);
    else
        finish(f, "blob: not found");
}

/**
 * Fetch "scheme fetch": pass the request on by the scheme of its URL.
 * @param f (Fetch*)
 * @return (void)
 */
static void scheme_fetch(Fetch* f) {
    Url* u = cur(f);
    Str s  = u->scheme;
    if (url_is_http(u)) {
        network_or_cache(f);
        return;
    }
    if (str_eq(s, S("about")) && str_eq(u->path, S("blank"))) {
        synthetic(f, 200, S("text/html;charset=utf-8"), S(""));
        return;
    }
    if (str_eq(s, S("blob"))) {
        blob_fetch(f);
        return;
    }
    if (str_eq(s, S("file"))) {
        file_fetch(f);
        return;
    }
    if (f->verdict && f->verdict->local) {
        extension_file(f);
        return;
    }
    if (str_eq(s, S("data"))) {
        Buf mime = {0}, body = {0};
        if (data_url_process(u, &mime, &body))
            synthetic(f, 200, buf_str(&mime), buf_str(&body));
        else
            finish(f, "url: malformed data URL");
        buf_free(&mime);
        buf_free(&body);
        return;
    }
    finish(f, "url: unsupported scheme");
}

/**
 * Return the origin to send, "null" once redirects led through another origin (redirect-taint).
 * @param f (Fetch*)
 * @return (Str)
 */
static Str serialized_origin(Fetch* f) {
    if (!f->origin.present || f->origin.opaque || str_eq(f->origin.url.scheme, S("file")))
        return S("null");
    for (size_t i = 1; i < f->urls.n; i++) {
        const Url *last = &f->urls.p[i - 1], *u = &f->urls.p[i];
        if (!url_same_origin(last, u) && !origin_same(&f->origin, last))
            return S("null");
    }
    return f->origin_s;
}

/**
 * Append the cache key of a preflight: credentials, partition, origin and URL.
 * @param f (Fetch*)
 * @param cred (bool)
 * @param b (Buf*)
 * @return (void)
 */
static void preflight_key(Fetch* f, bool cred, Buf* b) {
    Url* u   = cur(f);
    Str href = u->href;
    if (u->has_fragment)
        href.n -= u->fragment.n + 1;
    buf_printf(b, "%d|" STR_FMT "|" STR_FMT "|" STR_FMT, cred, STR_ARG(f->partition),
               STR_ARG(serialized_origin(f)), STR_ARG(href));
}

/**
 * Remove the cached preflights for this URL and origin.
 * @param f (Fetch*)
 * @return (void)
 */
static void preflight_forget(Fetch* f) {
    for (int cred = 0; cred < 2; cred++) {
        Buf k = {0};
        preflight_key(f, cred, &k);
        Preflight* p = map_get(&f->net->preflight, buf_str(&k));
        if (p) {
            preflight_free(p);
            free(p);
            map_del(&f->net->preflight, buf_str(&k));
        }
        buf_free(&k);
    }
}

/**
 * Tell whether a cached preflight covers the method and the unsafe header names.
 * @param f (Fetch*)
 * @param unsafe (const Headers*)
 * @return (bool)
 */
static bool preflight_cached(Fetch* f, const Headers* unsafe) {
    bool hit = false, inc = f->cred == CRED_INCLUDE;
    const char* why;
    for (int cred = 1; cred >= (inc ? 1 : 0) && !hit; cred--) {
        Buf k = {0};
        preflight_key(f, cred, &k);
        Preflight* p = map_get(&f->net->preflight, buf_str(&k));
        if (p && p->expires <= now_ms()) {
            preflight_free(p);
            free(p);
            map_del(&f->net->preflight, buf_str(&k));
            p = NULL;
        }
        hit = p && preflight_allows(p, f->method, unsafe, inc, f->force_preflight, &why);
        buf_free(&k);
    }
    return hit;
}

/**
 * Forget all cached preflights.
 * @param n (Net*)
 * @return (void)
 */
void preflight_cache_clear(Net* n) {
    for (size_t i = 0; i < n->preflight.cap; i++)
        if (n->preflight.ents[i].used) {
            preflight_free(n->preflight.ents[i].val);
            free(n->preflight.ents[i].val);
        }
    map_free(&n->preflight);
}

/**
 * Set the network partition key: the site of the top-level document.
 * @param f (Fetch*)
 * @return (void)
 */
static void set_partition(Fetch* f) {
    Buf b           = {0};
    const Origin* o = top_document(f);
    if (!o)
        url_site(cur(f), &b);
    else if (o->opaque)
        buf_puts(&b, o->part);
    else
        url_site(&o->url, &b);
    str_free(&f->partition);
    f->partition = str_own(buf_str(&b));
    buf_free(&b);
}

/**
 * Upgrade insecure media of a secure page to https; false when it must be blocked.
 * @param f (Fetch*)
 * @param u (Url*)
 * @return (bool)
 */
static bool upgrade_mixed(Fetch* f, Url* u) {
    if ((top_navigation(f) && !f->save) || !mixed_blocked(&f->origin, &f->top, u) ||
        (f->near_mixed && near_surely(u->host)))
        return true;
    bool media = is_dest(f, "image") || is_dest(f, "audio") || is_dest(f, "video");
    if (f->save && u->port >= 0)
        return false;
    if (!(f->discreet || f->save || (media && f->mode == MODE_NO_CORS)) || host_is_ip(u->host) ||
        !str_eq(u->scheme, S("http")))
        return false;
    url_set(u, URL_PROTOCOL, S("https"));
    return true;
}

/**
 * Tell whether u belongs to the origin that asks, blob:null/ and blob:file:/// URLs included.
 * @param f (const Fetch*)
 * @param u (const Url*)
 * @return (bool)
 */
static bool same_origin_request(const Fetch* f, const Url* u) {
    if (!f->origin.present || origin_same(&f->origin, u))
        return true;
    if (!str_eq(u->scheme, S("blob")))
        return false;
    Buf o = {0};
    url_origin(u, &o);
    bool same = str_eq(buf_str(&o), f->origin_s) ||
                (str_starts(str_sub(u->href, 5, u->href.n), f->origin_s) &&
                 u->href.n > 5 + f->origin_s.n && u->href.p[5 + f->origin_s.n] == '/');
    buf_free(&o);
    return same;
}

/**
 * Tell whether the request may read a file: URL: the browser may, and a file: page may load, but
 * not read, others.
 * @param f (const Fetch*)
 * @return (bool)
 */
static bool may_load_file(const Fetch* f) {
    if (!f->origin.present)
        return true;
    return !f->origin.opaque && str_eq(f->origin.url.scheme, S("file")) &&
           (f->mode == MODE_NO_CORS || f->mode == MODE_NAVIGATE);
}

/**
 * Tell whether this fetch has been at an address already, so that going there again is a loop.
 * @param f (const Fetch*)
 * @param href (Str)
 * @return (bool)
 */
static bool visited(const Fetch* f, Str href) {
    for (size_t i = 0; i < f->urls.n; i++)
        if (str_eq(f->urls.p[i].href, href))
            return true;
    return false;
}

/**
 * Remember for a while, in memory only, that a host has no https.
 * @param n (Net*)
 * @param host (Str)
 * @return (void)
 */
static void note_plain_host(Net* n, Str host) {
    if (n->plain_hosts.n >= MAX_PLAIN_HOSTS)
        map_free(&n->plain_hosts);
    map_set(&n->plain_hosts, host, (void*)(uintptr_t)(now_ms() / 1000 + PLAIN_SECONDS));
}

/**
 * Tell whether a host was found to have no https not long ago.
 * @param n (Net*)
 * @param host (Str)
 * @return (bool)
 */
static bool is_plain_host(Net* n, Str host) {
    uintptr_t until = (uintptr_t)map_get(&n->plain_hosts, host);
    if (until && (f64)until < now_ms() / 1000)
        map_del(&n->plain_hosts, host);
    else if (until)
        return true;
    return false;
}

/**
 * Send a document asked for over http to https instead, where the host may have that.
 * @param f (Fetch*)
 * @return (void)
 */
static void try_https(Fetch* f) {
    Net* n = f->net;
    Url* u = cur(f);
    if (!f->discreet || f->upgrade != UP_NEW || !(top_navigation(f) || f->save) ||
        !str_eq(u->scheme, S("http")) || !str_eq(f->method, S("GET")) ||
        (f->save && mixed_blocked(&f->origin, &f->top, u)))
        return;
    trial_settle(f, UP_KEEP);
    if (host_is_ip(u->host) || host_is_local(u->host) || str_find_ch(u->host, '.') < 0 ||
        str_ends(u->host, S(".local")) || (u->port >= 0 && !n->insecure) ||
        is_plain_host(n, u->host) || hsts_check(n->hsts, u->host))
        return;
    Url up;
    url_copy(u, &up);
    url_set(&up, URL_PROTOCOL, S("https"));
    if (visited(f, up.href)) {
        note_plain_host(n, u->host);
        url_free(&up);
        return;
    }
    url_free(u);
    *u                = up;
    f->trial_end      = now_ms() + TRIAL_MS;
    f->trial_referrer = f->referrer;
    trial_settle(f, UP_TRIAL);
}

/**
 * Go back to http after a trial of https failed.
 * @param f (Fetch*)
 * @param how (Upgrade) UP_REFUSED when https itself did not work, else UP_KEEP
 * @return (bool) false when no trial is on
 */
static bool fall_back(Fetch* f, Upgrade how) {
    if (f->upgrade != UP_TRIAL)
        return false;
    trial_settle(f, how);
    xfer_cancel(&f->x);
    f->referrer = f->trial_referrer;
    url_set(cur(f), URL_PROTOCOL, S("http"));
    main_fetch(f);
    return true;
}

/**
 * Return the proxy that the current URL would go through over http.
 * @param f (Fetch*)
 * @return (const Proxy*) NULL: none
 */
static const Proxy* plain_proxy(Fetch* f) {
    const Url* u = cur(f);
    return proxy_for(f->net, false, u->host, u->port >= 0 ? u->port : 80);
}

/**
 * Ask over http after all when a proxy would not open the way to https that was only tried.
 * @param f (Fetch*)
 * @param err (Str)
 * @return (bool) true: f has moved on or is gone
 */
static bool refused_by_proxy(Fetch* f, Str err) {
    return f->upgrade == UP_TRIAL && str_eq(err, S(NET_PROXY_REFUSES)) && plain_proxy(f) &&
           fall_back(f, UP_KEEP);
}

/**
 * Have the requests that are under way to a site, or for its pages, leave nothing behind when they
 * are answered.
 * @param n (Net*)
 * @param site (Str) empty for every site
 * @return (void)
 */
void fetches_forget(Net* n, Str site) {
    for (Fetch* f = n->fetches; f; f = f->next)
        if (net_key_of_site(f->partition, site) ||
            (f->urls.n && net_key_of_site(cur(f)->href, site)))
            f->forgotten = true;
}

/**
 * End the requests that go another way than a new one would.
 * @param n (Net*)
 * @return (void)
 */
void fetches_proxy_changed(Net* n) {
    for (Fetch *f = n->fetches, *next; f; f = next) {
        next = f->next;
        if (f->x.active && !f->x.waits &&
            f->x.proxy != proxy_for(n, str_eq(f->x.scheme, S("https")), f->x.host, f->x.port))
            finish(f, "proxy: the settings have changed");
    }
}

/**
 * Give up trials of https that have found no connection in time, lowering *wake to the next end.
 * @param n (Net*)
 * @param now (f64)
 * @param wake (f64*)
 * @return (void)
 */
void fetch_timers(Net* n, f64 now, f64* wake) {
    for (Fetch *f = n->trials ? n->fetches : NULL, *next; f; f = next) {
        next = f->next;
        if (f->upgrade != UP_TRIAL || f->x.reached || f->parked)
            continue;
        if (f->x.waits)
            f->trial_end = now + TRIAL_MS;
        else if (f->x.proxy && !plain_proxy(f))
            f->trial_end = INFINITY;
        if (now < f->trial_end) {
            *wake = MIN(*wake, f->trial_end);
            continue;
        }
        fall_back(f, UP_REFUSED);
        *wake = now;
    }
}

/**
 * Take what follows people out of an address that a document is redirected to, unless the server
 * insists on it by sending us there from the address without.
 * @param f (Fetch*)
 * @param next (Url*)
 * @return (void)
 */
static void tidy_redirect(Fetch* f, Url* next) {
    if (!f->discreet || !(top_navigation(f) || f->save) || !str_eq(f->method, S("GET")))
        return;
    Url to;
    url_copy(next, &to);
    bool did = url_unwrap(&to);
    did |= url_strip(&to);
    if (did && !visited(f, to.href)) {
        Url old = *next;
        *next   = to;
        to      = old;
    }
    url_free(&to);
}

/**
 * Tell whether HSTS counts for the current URL.
 * @param f (Fetch*)
 * @return (bool)
 */
static bool may_use_hsts(Fetch* f) {
    const Origin* top = top_document(f);
    return !top || !third_party(top, cur(f));
}

/**
 * Tell whether an extension stands for the answer, so that no rule of origins applies.
 * @param f (Fetch*)
 * @return (bool)
 */
static bool vouched(Fetch* f) {
    const Verdict* v = f->verdict;
    return v && (v->local || v->granted || (v->to.n && !url_is_http(cur(f))));
}

/**
 * End a fetch when the host's guard has something against its current URL.
 * @param f (Fetch*)
 * @return (bool) true: f is gone
 */
static bool guarded(Fetch* f) {
    NetGuard guard = f->net->guard;
    Buf why = {0}, err = {0};
    if (!guard || f->mode != MODE_NAVIGATE || !url_is_http(cur(f)))
        return false;
    bool stop = guard(cur(f)->href, top_navigation(f), &why);
    if (stop) {
        buf_printf(&err, "danger: " STR_FMT, STR_ARG(buf_str(&why)));
        buf_putc(&err, 0);
        finish(f, err.p);
    }
    buf_free(&why);
    buf_free(&err);
    return stop;
}

/**
 * Tell whether a document of a file takes in another file, which it may show or run but not read:
 * it may have been downloaded.
 * @param f (const Fetch*)
 * @return (bool)
 */
static bool by_another_file(const Fetch* f) { return f->mode == MODE_NO_CORS && f->origin.present; }

/**
 * Answer a request without asking anybody, when that was decided about it.
 * @param f (Fetch*)
 * @return (bool) it is answered
 */
static bool answered_here(Fetch* f) {
    if (f->withheld) {
        synthetic(f, 200, S(""), S(""));
        return true;
    }
    const int status = f->verdict ? f->verdict->fill : 0;
    if (!status)
        return false;
    f->verdict->fill = 0;
    answer_with(f, status);
    return true;
}

/**
 * Fetch "main fetch" for the current URL: blocking, upgrades, taint, then the right scheme.
 * @param f (Fetch*)
 * @return (void)
 */
static void main_fetch(Fetch* f) {
    if (answered_here(f))
        return;
    try_https(f);
    Url* u = cur(f);
    set_partition(f);
    if (!upgrade_mixed(f, u)) {
        finish(f, "blocked: insecure content on a secure page");
        return;
    }
    if (port_blocked(u)) {
        finish(f, "blocked: port not allowed");
        return;
    }
    if (f->referrer.n) {
        Buf b      = {0};
        Str policy = f->policy;
        Url from;
        if (f->discreet && url_parse(f->referrer, NULL, &from)) {
            policy = referrer_policy_cut(policy, &from, u);
            url_free(&from);
        }
        referrer_compute(f->referrer, policy, u, &b);
        f->referrer = arena_str(&f->a, buf_str(&b));
        buf_free(&b);
    }
    if (str_eq(u->scheme, S("http")) && may_use_hsts(f) && hsts_check(f->net->hsts, u->host))
        url_set(u, URL_PROTOCOL, S("https"));
    if (guarded(f))
        return;
    if (vouched(f)) {
        f->taint = T_BASIC;
        scheme_fetch(f);
        return;
    }
    bool file = str_eq(u->scheme, S("file"));
    if (file && !may_load_file(f)) {
        finish(f, "blocked: file access from the web");
        return;
    }
    if (file || str_eq(u->scheme, S("data")) || f->mode == MODE_NAVIGATE ||
        (f->taint == T_BASIC && same_origin_request(f, u))) {
        f->taint = file && by_another_file(f) ? T_OPAQUE : T_BASIC;
        scheme_fetch(f);
        return;
    }
    if (f->mode == MODE_SAME_ORIGIN) {
        finish(f, "blocked: cross-origin request in same-origin mode");
        return;
    }
    if (f->mode == MODE_NO_CORS) {
        if (f->redirect != REDIR_FOLLOW) {
            finish(f, "blocked: no-cors requests must follow redirects");
            return;
        }
        f->taint = T_OPAQUE;
        scheme_fetch(f);
        return;
    }
    if (!url_is_http(u)) {
        finish(f, "cors: only http and https can be requested across origins");
        return;
    }
    f->taint = T_CORS;
    network_or_cache(f);
}

/**
 * Return path and query for the request line; allocated in the arena of the fetch.
 * @param f (Fetch*)
 * @return (Str)
 */
static Str request_target(Fetch* f) {
    Url* u = cur(f);
    Buf b  = {0};
    buf_puts(&b, u->path.n ? u->path : S("/"));
    if (u->has_query) {
        buf_putc(&b, '?');
        buf_puts(&b, u->query);
    }
    Str r = arena_str(&f->a, buf_str(&b));
    buf_free(&b);
    return r;
}

/**
 * Add a header unless the list has one of that name.
 * @param h (Headers*)
 * @param n (Str)
 * @param v (Str)
 * @return (void)
 */
static void add_default(Headers* h, Str n, Str v) {
    if (!headers_get(h, n).p)
        headers_add(h, n, v);
}

/**
 * Return the default Accept value of a request.
 * @param mode (ReqMode)
 * @param dest (Str)
 * @return (Str)
 */
Str net_accept(ReqMode mode, Str dest) {
    if (mode == MODE_NAVIGATE)
        return S("text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,"
                 "image/webp,image/apng,*/*;q=0.8");
    if (str_eq(dest, S("image")))
        return S("image/avif,image/webp,image/apng,image/svg+xml,image/*,*/*;q=0.8");
    if (str_eq(dest, S("style")))
        return S("text/css,*/*;q=0.1");
    return S("*/*");
}

static const char* const order_document[]  = {"Content-Length",
                                              "Pragma",
                                              "Cache-Control",
                                              "sec-ch-ua",
                                              "sec-ch-ua-mobile",
                                              "sec-ch-ua-platform",
                                              "Origin",
                                              "Content-Type",
                                              "Upgrade-Insecure-Requests",
                                              "User-Agent",
                                              "",
                                              "Accept",
                                              "Sec-GPC",
                                              "Sec-Fetch-Site",
                                              "Sec-Fetch-Mode",
                                              "Sec-Fetch-User",
                                              "Sec-Fetch-Dest",
                                              "Referer",
                                              "Accept-Encoding",
                                              "Accept-Language",
                                              "Cookie",
                                              "Range",
                                              NULL};
static const char* const order_other[]     = {"Content-Length",
                                              "Pragma",
                                              "Cache-Control",
                                              "sec-ch-ua-platform",
                                              "User-Agent",
                                              "sec-ch-ua",
                                              "Content-Type",
                                              "",
                                              "sec-ch-ua-mobile",
                                              "Accept",
                                              "Sec-GPC",
                                              "Origin",
                                              "Sec-Fetch-Site",
                                              "Sec-Fetch-Mode",
                                              "Sec-Fetch-Dest",
                                              "Referer",
                                              "Accept-Encoding",
                                              "Accept-Language",
                                              "Cookie",
                                              "Range",
                                              NULL};
static const char* const order_preflight[] = {"Accept",
                                              "Access-Control-Request-Method",
                                              "Access-Control-Request-Headers",
                                              "Origin",
                                              "User-Agent",
                                              "Sec-GPC",
                                              "Sec-Fetch-Mode",
                                              "Sec-Fetch-Site",
                                              "Sec-Fetch-Dest",
                                              "Referer",
                                              "Accept-Encoding",
                                              "Accept-Language",
                                              "",
                                              NULL};

/**
 * Return the place of a header in an order.
 * @param order (const char* const*)
 * @param name (Str)
 * @return (size_t)
 */
static size_t place_of(const char* const* order, Str name) {
    size_t others = 0;
    for (size_t i = 0; order[i]; i++) {
        if (str_ieq(name, str_c(order[i])))
            return i;
        if (!*order[i])
            others = i;
    }
    return others;
}

/**
 * Put headers into a known order; those of one place keep theirs.
 * @param h (Headers*)
 * @param order (const char* const*)
 * @return (void)
 */
static void sort_headers(Headers* h, const char* const* order) {
    Headers out = {0};
    for (size_t k = 0; order[k]; k++)
        for (size_t i = 0; i < h->n; i++)
            if (place_of(order, h->p[i].name) == k)
                headers_add(&out, h->p[i].name, h->p[i].value);
    headers_free(h);
    *h = out;
}

/**
 * Append the three client hints that every request carries.
 * @param f (Fetch*)
 * @param h (Headers*)
 * @return (void)
 */
static void add_client_hints(Fetch* f, Headers* h) {
    char platform[32];
    if (!url_trustworthy(cur(f)) ||
        !str_eq(headers_get(h, S("User-Agent")), str_c(net_default_user_agent())))
        return;
    headers_add(h, S("sec-ch-ua"), S(NET_UA_BRANDS));
    headers_add(h, S("sec-ch-ua-mobile"), os_brand.mobile ? S("?1") : S("?0"));
    snprintf(platform, sizeof platform, "\"%s\"", os_brand.hint);
    headers_add(h, S("sec-ch-ua-platform"), str_c(platform));
}

/**
 * Append the Sec-Fetch-* headers, for trustworthy URLs only.
 * @param f (Fetch*)
 * @param h (Headers*)
 * @return (void)
 */
static void add_fetch_metadata(Fetch* f, Headers* h) {
    if (!url_trustworthy(cur(f)))
        return;
    const char* site = "none";
    if (f->origin.present) {
        site = "same-origin";
        for (size_t i = 0; i < f->urls.n; i++) {
            if (origin_same(&f->origin, &f->urls.p[i]))
                continue;
            if (!origin_same_site(&f->origin, &f->urls.p[i])) {
                site = "cross-site";
                break;
            }
            site = "same-site";
        }
    }
    static const char* const modes[] = {"navigate", "no-cors", "cors", "same-origin"};
    headers_add(h, S("Sec-Fetch-Site"), str_c(site));
    headers_add(h, S("Sec-Fetch-Mode"), str_c(modes[f->in_preflight ? MODE_CORS : f->mode]));
    if (f->mode == MODE_NAVIGATE && (!f->origin.present || f->by_user))
        headers_add(h, S("Sec-Fetch-User"), S("?1"));
    headers_add(h, S("Sec-Fetch-Dest"),
                f->dest.n                  ? f->dest
                : f->mode == MODE_NAVIGATE ? S("document")
                                           : S("empty"));
}

/**
 * Fetch "append a request Origin header", cut down to "null" by the referrer policy.
 * @param f (Fetch*)
 * @param h (Headers*)
 * @return (void)
 */
static void add_origin_header(Fetch* f, Headers* h) {
    if (f->taint == T_CORS) {
        headers_set(h, S("Origin"), serialized_origin(f));
        return;
    }
    if (str_eq(f->method, S("GET")) || str_eq(f->method, S("HEAD")) || !f->origin.present)
        return;
    Str o = serialized_origin(f), p = f->policy;
    if (f->mode != MODE_CORS) {
        bool down = !f->origin.opaque && str_eq(f->origin.url.scheme, S("https")) &&
                    !str_eq(cur(f)->scheme, S("https"));
        if (str_eq(p, S("no-referrer")))
            o = S("null");
        else if (str_eq(p, S("same-origin"))) {
            if (!origin_same(&f->origin, cur(f)))
                o = S("null");
        } else if (down && (!p.n || str_eq(p, S("no-referrer-when-downgrade")) ||
                            str_eq(p, S("strict-origin")) ||
                            str_eq(p, S("strict-origin-when-cross-origin"))))
            o = S("null");
    }
    headers_set(h, S("Origin"), o);
}

/**
 * Describe the request to the cookie jar; the result borrows from the fetch.
 * @param f (Fetch*)
 * @return (CookieCtx)
 */
static CookieCtx cookie_ctx(Fetch* f) {
    const Url* u = cur(f);
    bool nav = f->mode == MODE_NAVIGATE, top = top_navigation(f), cross = false;
    const bool granted = f->verdict && f->verdict->granted;
    if (f->origin.present)
        cross = !origin_same_site(&f->origin, u);
    if (!top && f->top.present)
        cross |= !origin_same_site(&f->top, u);
    cross &= !granted;
    const Origin* doc = top_document(f);
    return (CookieCtx){.url           = u,
                       .http_api      = true,
                       .cross_site    = cross,
                       .top_level_nav = nav && top,
                       .partition     = f->partition,
                       .third_party   = !granted && doc &&
                                        third_party_refused(f->net, doc, &f->origin, u, f->barred),
                       .safe_method = str_eq(f->method, S("GET")) || str_eq(f->method, S("HEAD")) ||
                                      str_eq(f->method, S("OPTIONS"))};
}

/**
 * Append the key for stored credentials: partition and origin.
 * @param f (Fetch*)
 * @param b (Buf*)
 * @return (void)
 */
static void auth_key(Fetch* f, Buf* b) {
    buf_puts(b, f->partition);
    buf_putc(b, '|');
    url_origin(cur(f), b);
}

/**
 * Tell whether a request has a conditional header, which turns the cache off.
 * @param h (const Headers*)
 * @return (bool)
 */
static bool is_conditional(const Headers* h) {
    static const char* const names[] = {"If-Modified-Since", "If-None-Match", "If-Unmodified-Since",
                                        "If-Match", "If-Range"};
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        if (headers_get(h, str_c(names[i])).p)
            return true;
    return false;
}

/**
 * Tell whether the current hop only counts a visit on the way: a short link that is opened.
 * @param f (Fetch*)
 * @return (bool)
 */
static bool counts_visit(Fetch* f) {
    return f->discreet && top_navigation(f) && str_eq(f->method, S("GET")) && url_is_short(cur(f));
}

/**
 * Add the cookies and the remembered HTTP authentication for the current hop, if it gets any.
 * @param f (Fetch*)
 * @param h (Headers*)
 * @return (void)
 */
static void add_credentials(Fetch* f, Headers* h) {
    const Url* u = cur(f);
    f->creds     = f->cred == CRED_INCLUDE || (f->cred == CRED_SAME_ORIGIN && f->taint == T_BASIC &&
                                               !(f->verdict && f->verdict->granted));
    f->creds &= !(f->embed == EMBED_UNSIGNED && f->taint == T_OPAQUE);
    f->creds &= !counts_visit(f);
    if (!f->creds)
        return;
    Buf b       = {0};
    CookieCtx c = cookie_ctx(f);
    cookie_jar_get(f->net->jar, &c, &b);
    if (b.n)
        headers_set(h, S("Cookie"), buf_str(&b));
    b.n = 0;
    auth_key(f, &b);
    const char* auth = map_get(&f->net->auth, buf_str(&b));
    if (auth && (f->auth_tried || (!u->username.n && !u->password.n)))
        add_default(h, S("Authorization"), str_c(auth));
    buf_free(&b);
}

/**
 * Fill in the headers of the current hop, with cookies and credentials, and its cache mode.
 * @param f (Fetch*)
 * @return (void)
 */
static void build_headers(Fetch* f) {
    Headers* h = &f->x.h;
    Str agent  = headers_get(&f->h, S("User-Agent"));
    headers_free(h);
    if (f->mode == MODE_NAVIGATE)
        headers_add(h, S("Upgrade-Insecure-Requests"), S("1"));
    add_default(h, S("User-Agent"), agent.p ? agent : str_c(f->net->user_agent));
    if (!headers_get(&f->h, S("Accept")).p)
        headers_add(h, S("Accept"), net_accept(f->mode, f->dest));
    for (size_t i = 0; i < f->h.n; i++)
        if (!str_ieq(f->h.p[i].name, S("User-Agent")))
            headers_add(h, f->h.p[i].name, f->h.p[i].value);
    if (f->body.n || str_eq(f->method, S("POST")) || str_eq(f->method, S("PUT"))) {
        char len[24];
        snprintf(len, sizeof len, "%zu", f->body.n);
        headers_add(h, S("Content-Length"), str_c(len));
    }
    add_origin_header(f, h);
    add_fetch_metadata(f, h);
    if (f->referrer.n && !counts_visit(f))
        headers_set(h, S("Referer"), f->referrer);
    f->cmode = f->cache == CACHE_DEFAULT && is_conditional(h) ? CACHE_NO_STORE : f->cache;
    if (f->cmode == CACHE_NO_CACHE && f->r)
        add_default(h, S("Cache-Control"), S("max-age=0"));
    if (f->cmode == CACHE_NO_STORE || f->cmode == CACHE_RELOAD) {
        add_default(h, S("Pragma"), S("no-cache"));
        add_default(h, S("Cache-Control"), S("no-cache"));
    }
    bool plain =
        headers_get(h, S("Range")).p || str_eq(headers_get(h, S("Accept")), S("text/event-stream"));
    add_default(h, S("Accept-Encoding"),
                plain                     ? S("identity")
                : url_trustworthy(cur(f)) ? S("gzip, deflate, br, zstd")
                                          : S("gzip, deflate"));
    add_default(h, S("Accept-Language"), S("en-US,en;q=0.9"));
    if (f->net->gpc)
        headers_set(h, S("Sec-GPC"), S("1"));
    add_credentials(f, h);
    add_client_hints(f, h);
    if (f->verdict)
        header_edits_apply(h, &f->verdict->send);
    sort_headers(h, f->mode == MODE_NAVIGATE ? order_document : order_other);
}

/**
 * Set how urgent the exchange is (RFC 9218), by what it is for.
 * @param f (Fetch*)
 * @return (void)
 */
static void set_urgency(Fetch* f) {
    static const struct {
        const char* dest;
        int urgency;
        bool incremental;
    } usual[] = {
        {"", 1, true},
        {"style", 0, false},
        {"font", 0, false},
        {"script", 1, false},
        {"worker", 4, true},
        {"sharedworker", 4, true},
        {"serviceworker", 4, true},
    };

    Xfer* x        = &f->x;
    x->urgency     = 3;
    x->incremental = true;
    for (size_t i = 0; i < ARRAY_LEN(usual); i++)
        if (is_dest(f, usual[i].dest)) {
            x->urgency     = usual[i].urgency;
            x->incremental = usual[i].incremental;
        }
    if (f->mode == MODE_NAVIGATE)
        x->urgency = 0;
    else if (is_dest(f, "script") && f->priority <= 3)
        x->urgency = 3;
    else if (is_dest(f, "image") && f->priority >= 5)
        x->urgency = 2;
    else if (f->keepalive && !f->dest.n)
        x->urgency = 4;
    x->priority = CLAMP(f->priority, -1000, 1000) * 10 + 4 - x->urgency;
}

static const XferOps fetch_ops;

/**
 * Tell where a request may not go when it asks for an address.
 * @param f (const Fetch*)
 * @param u (const Url*)
 * @return (u8) NEAR_ bits
 */
static u8 far_from(const Fetch* f, const Url* u) {
    return near_own(&f->origin, u) ? 0 : f->outside;
}

/**
 * Queue the wire exchange for the current URL with the headers already in f->x.h.
 * @param f (Fetch*)
 * @param method (Str)
 * @param body (Str)
 * @return (void)
 */
static void start_xfer(Fetch* f, Str method, Str body) {
    Url* u = cur(f);
    Buf b  = {0};
    url_part_text(u, URL_HOST, &b);
    f->x.ops       = &fetch_ops;
    f->x.owner     = f;
    f->x.method    = method;
    f->x.scheme    = u->scheme;
    f->x.host      = u->host;
    f->x.port      = u->port >= 0 ? u->port : str_eq(u->scheme, S("https")) ? 443 : 80;
    f->x.target    = request_target(f);
    f->x.authority = arena_str(&f->a, buf_str(&b));
    f->x.partition = f->partition;
    f->x.body      = body;
    f->x.cred      = f->creds;
    f->x.outside   = far_from(f, u);
    f->x.unused    = f->fresh_tried || f->apart;
    f->x.decode    = f->in_preflight || str_eq(method, S("HEAD")) ? DECODE_NOT
                     : f->mode == MODE_NAVIGATE                   ? DECODE_EARLY
                                                                  : DECODE_WHOLE;
    set_urgency(f);
    buf_free(&b);
    f->t_req = now_ms();
    if (f->connect_only) {
        xfer_connect(f->net, &f->x);
        finish(f, NULL);
    } else
        xfer_start(f->net, &f->x);
}

/**
 * Send the OPTIONS request of a CORS preflight for these unsafe header names.
 * @param f (Fetch*)
 * @param unsafe (const Headers*)
 * @return (void)
 */
static void start_preflight(Fetch* f, const Headers* unsafe) {
    Headers* h      = &f->x.h;
    Buf b           = {0};
    f->in_preflight = true;
    f->creds        = false;
    headers_free(h);
    headers_add(h, S("User-Agent"), str_c(f->net->user_agent));
    headers_add(h, S("Accept"), S("*/*"));
    headers_add(h, S("Access-Control-Request-Method"), f->method);
    for (size_t i = 0; i < unsafe->n; i++) {
        if (i)
            buf_putc(&b, ',');
        buf_puts(&b, unsafe->p[i].name);
    }
    if (b.n)
        headers_add(h, S("Access-Control-Request-Headers"), buf_str(&b));
    headers_add(h, S("Origin"), serialized_origin(f));
    add_fetch_metadata(f, h);
    if (f->referrer.n)
        headers_add(h, S("Referer"), f->referrer);
    headers_add(h, S("Accept-Encoding"),
                url_trustworthy(cur(f)) ? S("gzip, deflate, br, zstd") : S("gzip, deflate"));
    headers_add(h, S("Accept-Language"), S("en-US,en;q=0.9"));
    if (f->net->gpc)
        headers_add(h, S("Sec-GPC"), S("1"));
    sort_headers(h, order_preflight);
    buf_free(&b);
    start_xfer(f, S("OPTIONS"), (Str){0});
}

/**
 * Check and cache a preflight answer, then send the real request or fail.
 * @param f (Fetch*)
 * @param status (int)
 * @param h (const Headers*)
 * @return (void)
 */
static void preflight_answer(Fetch* f, int status, const Headers* h) {
    const char* why = NULL;
    Headers unsafe  = {0};
    Preflight p     = {0};
    bool inc        = f->cred == CRED_INCLUDE, ok;
    cors_unsafe_names(&f->h, &unsafe);
    ok = cors_check(h, serialized_origin(f), inc, &why);
    if (ok && (status < 200 || status > 299)) {
        ok  = false;
        why = "cors: preflight was not answered with a success status";
    }
    if (ok && !preflight_parse(h, f->method, f->force_preflight, &p)) {
        ok  = false;
        why = "cors: malformed preflight answer";
    }
    if (ok && !preflight_allows(&p, f->method, &unsafe, inc, false, &why))
        ok = false;
    headers_free(&unsafe);
    if (!ok) {
        preflight_free(&p);
        finish(f, why);
        return;
    }
    if (f->net->preflight.n > 1000)
        preflight_cache_clear(f->net);
    Buf k           = {0};
    Preflight *slot = xcalloc(1, sizeof *slot), *old;
    preflight_key(f, inc, &k);
    if ((old = map_get(&f->net->preflight, buf_str(&k)))) {
        preflight_free(old);
        free(old);
    }
    *slot = p;
    map_set(&f->net->preflight, buf_str(&k), slot);
    buf_free(&k);
    f->in_preflight = false;
    network_or_cache(f);
}

/**
 * Set the cache key: partition, whether credentials are sent, and the URL.
 * @param f (Fetch*)
 * @return (void)
 */
static void set_cache_key(Fetch* f) {
    Url* u   = cur(f);
    Str href = u->href;
    Buf b    = {0};
    if (u->has_fragment)
        href.n -= u->fragment.n + 1;
    buf_printf(&b, STR_FMT "|%d|" STR_FMT, STR_ARG(f->partition), f->creds, STR_ARG(href));
    str_free(&f->key);
    f->key = str_own(buf_str(&b));
    buf_free(&b);
}

/**
 * Answer from a stored response, whole or by Range; false when it cannot satisfy the Range.
 * @param f (Fetch*)
 * @param e (CacheEnt*)
 * @return (bool)
 */
static bool serve_stored(Fetch* f, CacheEnt* e) {
    size_t a = 0, b = e->body.n;
    char num[96];
    bool part = false;
    Str range = headers_get(&f->x.h, S("Range"));
    if (range.p) {
        if (e->status != 200 || body_encoded(&e->h))
            return false;
        int r = range_parse(range, e->body.n, &a, &b);
        if (r < 0)
            return false;
        part = r == 1;
    }
    str_free(&f->reason);
    headers_free(&f->rh);
    f->status = part ? 206 : e->status;
    f->reason = str_own(part ? S("Partial Content") : e->reason);
    headers_copy(&f->rh, &e->h);
    if (part) {
        snprintf(num, sizeof num, "%zu", b - a);
        headers_set(&f->rh, S("Content-Length"), str_c(num));
        snprintf(num, sizeof num, "bytes %zu-%zu/%zu", a, b - 1, e->body.n);
        headers_set(&f->rh, S("Content-Range"), str_c(num));
    }
    f->from_cache = true;
    f->use_stored = f->unpacked = false;
    f->plain.n                  = 0;
    e->refs++;
    if (commit_response(f) && body_chunk(f, str_sub(e->body, a, b)))
        body_end(f);
    cache_release(e);
    return true;
}

/**
 * Refresh a stale entry with a background fetch that nobody listens to, one at a time.
 * @param f (Fetch*)
 * @param e (CacheEnt*)
 * @return (void)
 */
static void revalidate_later(Fetch* f, CacheEnt* e) {
    if (e->revalidating)
        return;
    e->revalidating = true;
    Fetch* g        = xcalloc(1, sizeof *g);
    Url u;
    g->net      = f->net;
    g->method   = S("GET");
    g->origin_s = arena_str(&g->a, f->origin_s);
    g->referrer = arena_str(&g->a, f->referrer);
    g->policy   = arena_str(&g->a, f->policy);
    g->dest     = arena_str(&g->a, f->dest);
    g->mode     = f->mode;
    g->cred     = f->cred;
    g->redirect = REDIR_FOLLOW;
    g->cache    = CACHE_NO_CACHE;
    g->priority = -10;
    g->discreet = f->discreet;
    g->embed    = f->embed;
    g->outside  = f->outside;
    g->upgrade  = UP_KEEP;
    headers_copy(&g->h, &f->h);
    origin_parse(g->origin_s, &g->origin);
    if (f->top.present) {
        g->top = f->top;
        if (!f->top.opaque)
            url_copy(&f->top.url, &g->top.url);
        else
            g->top.part = str_own(f->top.part);
    }
    url_copy(cur(f), &u);
    vec_push(&g->urls, u);
    fetch_begin(f->net, g);
}

/**
 * Send the CORS preflight the request needs, once; true when the request has to wait for it.
 * @param f (Fetch*)
 * @return (bool)
 */
static bool preflight_first(Fetch* f) {
    if (f->taint != T_CORS)
        return false;
    Headers unsafe = {0};
    cors_unsafe_names(&f->h, &unsafe);
    bool need = (f->force_preflight || !method_safelisted(f->method) || unsafe.n) &&
                !preflight_cached(f, &unsafe);
    bool send = need && !f->preflighted;
    if (send) {
        f->preflighted = true;
        start_preflight(f, &unsafe);
    }
    headers_free(&unsafe);
    return send;
}

/**
 * Make the request conditional on the validators of a stored response, if it has any.
 * @param f (Fetch*)
 * @param e (const CacheEnt*)
 * @return (void)
 */
static void add_validators(Fetch* f, const CacheEnt* e) {
    Str tag = headers_get(&e->h, S("ETag")), lm = headers_get(&e->h, S("Last-Modified"));
    if (tag.n)
        headers_add(&f->x.h, S("If-None-Match"), tag);
    if (lm.n)
        headers_add(&f->x.h, S("If-Modified-Since"), lm);
    f->validating = tag.n || lm.n;
}

/**
 * Fetch "HTTP-network-or-cache fetch", after a CORS preflight where one is needed.
 * @param f (Fetch*)
 * @return (void)
 */
static void network_or_cache(Fetch* f) {
    if (preflight_first(f))
        return;
    build_headers(f);
    set_cache_key(f);
    cache_release(f->stored);
    f->stored     = NULL;
    f->validating = f->use_stored = f->from_cache = false;
    CacheReq rq                                   = {f->key, &f->x.h};
    bool get                                      = str_eq(f->method, S("GET"));
    if (get && f->cmode != CACHE_NO_STORE && f->cmode != CACHE_RELOAD)
        f->stored = cache_find(f->net->cache, &rq);
    CacheEnt* e = f->stored;
    if (e) {
        Freshness fr = cache_freshness(e, &f->x.h, wall_ms());
        bool any     = f->cmode == CACHE_FORCE || f->cmode == CACHE_ONLY,
             use     = any || (f->cmode == CACHE_DEFAULT && fr != STALE);
        if (use && f->connect_only) {
            finish(f, NULL);
            return;
        }
        if (use && near_noted(&e->h) & far_from(f, cur(f))) {
            near_stop(f, near_noted(&e->h));
            return;
        }
        if (use && f->cmode == CACHE_DEFAULT && fr == STALE_OK)
            revalidate_later(f, e);
        if (use && serve_stored(f, e))
            return;
        if (!use && !headers_get(&f->x.h, S("Range")).p)
            add_validators(f, e);
    }
    if (f->cmode == CACHE_ONLY) {
        finish(f, "cache: not stored");
        return;
    }
    if (get && cc_has(&f->x.h, "only-if-cached")) {
        synthetic(f, 504, S(""), S(""));
        return;
    }
    start_xfer(f, f->method, f->body);
}

/**
 * Append the Authorization value for the user name and password in a URL.
 * @param u (const Url*)
 * @param out (Buf*)
 * @return (void)
 */
void basic_auth(const Url* u, Buf* out) {
    Buf user = {0}, password = {0};
    url_percent_decode(u->username, &user);
    url_percent_decode(u->password, &password);
    basic_put(buf_str(&user), buf_str(&password), out);
    buf_free(&user);
    buf_free(&password);
}

/**
 * Remember the credentials of the current URL for its origin within this partition.
 * @param f (Fetch*)
 * @return (void)
 */
static void learn_auth(Fetch* f) {
    Buf v = {0}, k = {0};
    basic_auth(cur(f), &v);
    buf_putc(&v, 0);
    auth_key(f, &k);
    free(map_get(&f->net->auth, buf_str(&k)));
    map_set(&f->net->auth, buf_str(&k), v.p);
    buf_free(&k);
}

/**
 * Tell whether to read the body of a response we will not use to its end: wait for a short one to
 * keep the connection, cut off anything else.
 * @param status (int)
 * @param h (const Headers*)
 * @return (bool)
 */
static bool worth_draining(int status, const Headers* h) {
    i64 n = h1_content_length(h);
    return status == 204 || status == 304 ||
           (n >= 0 && n <= 65536 && !headers_get(h, S("Transfer-Encoding")).p);
}

typedef enum { AFTER_NONE, AFTER_PREFLIGHT, AFTER_RETRY, AFTER_REDIRECT } After;

/**
 * Learn what the response says about the future: Strict-Transport-Security and cookies.
 * @param f (Fetch*)
 * @return (void)
 */
static void note_state(Fetch* f) {
    const Url* u = cur(f);
    Str sts      = headers_get(&f->rh, S("Strict-Transport-Security"));
    if (sts.p && str_eq(u->scheme, S("https")) && may_use_hsts(f))
        hsts_note(f->net->hsts, u->host, sts);
    if (!f->creds || f->forgotten)
        return;
    CookieCtx c = cookie_ctx(f);
    c.answer    = true;
    for (size_t i = 0; i < f->rh.n; i++)
        if (str_ieq(f->rh.p[i].name, S("Set-Cookie")))
            cookie_jar_set(f->net->jar, &c, f->rh.p[i].value);
}

/**
 * Drop, after an unsafe method, what is stored for this URL and for same-origin URLs that the
 * response names (RFC 9111, 4.4).
 * @param f (Fetch*)
 * @return (void)
 */
static void invalidate_stored(Fetch* f) {
    static const char* const named[] = {NULL, "Location", "Content-Location"};
    const Url* u                     = cur(f);
    for (size_t i = 0; i < ARRAY_LEN(named); i++) {
        Url t;
        Str loc = named[i] ? headers_get(&f->rh, str_c(named[i])) : S("");
        if (!loc.p || !url_parse(loc, u, &t))
            continue;
        Str href = t.href;
        if (t.has_fragment)
            href.n -= t.fragment.n + 1;
        for (int cred = 0; cred < 2 && url_same_origin(&t, u); cred++) {
            Buf k = {0};
            buf_printf(&k, STR_FMT "|%d|" STR_FMT, STR_ARG(f->partition), cred, STR_ARG(href));
            cache_invalidate(f->net->cache, buf_str(&k));
            buf_free(&k);
        }
        url_free(&t);
    }
}

/**
 * Judge https by its first answer: a server that has https only by accident knows no such page.
 * @param f (Fetch*)
 * @return (bool) true when the request goes over http now
 */
static bool trial_answer(Fetch* f) {
    if (f->upgrade == UP_REFUSED && !str_starts(headers_get(&f->rh, S("Location")), S("https:")))
        note_plain_host(f->net, cur(f)->host);
    bool lost = f->status == 404 || f->status >= 500;
    if (lost && !headers_get(&f->rh, S("Strict-Transport-Security")).p && fall_back(f, UP_KEEP))
        return true;
    trial_settle(f, UP_KEEP);
    return false;
}

/**
 * Handle a response head: preflight, cookies, HSTS, 304, 401, 421, then commit_response.
 * @param x (Xfer*)
 * @param status (int)
 * @param reason (Str)
 * @param h (Headers*)
 * @return (void)
 */
static void on_headers(Xfer* x, int status, Str reason, Headers* h) {
    Fetch* f = x->owner;
    Url* u   = cur(f);
    str_free(&f->reason);
    headers_free(&f->rh);
    f->status  = status;
    f->reason  = str_own(reason);
    f->rh      = *h;
    *h         = (Headers){0};
    f->t_resp  = now_ms();
    f->plain.n = 0;
    near_note(&f->rh, status == 304 ? 0 : x->reach);
    if (f->in_preflight) {
        if (!worth_draining(status, &f->rh)) {
            xfer_cancel(x);
            Headers hs = f->rh;
            f->rh      = (Headers){0};
            preflight_answer(f, status, &hs);
            headers_free(&hs);
        }
        return;
    }
    if (trial_answer(f))
        return;
    note_state(f);
    if (f->validating && status == 304) {
        f64 off     = wall_ms() - f->t_resp;
        CacheReq rq = {f->key, &f->x.h};
        f->stored =
            cache_update(f->net->cache, &rq, f->stored, &f->rh, f->t_req + off, f->t_resp + off);
        f->use_stored = true;
        return;
    }
    bool safe = str_eq(f->method, S("GET")) || str_eq(f->method, S("HEAD")) ||
                str_eq(f->method, S("OPTIONS"));
    if (!safe && status >= 200 && status < 400)
        invalidate_stored(f);
    bool url_cred = u->username.n || u->password.n;
    if (status == 401 && f->taint != T_CORS && f->creds && url_cred && !f->auth_tried &&
        basic_wanted(&f->rh, S("WWW-Authenticate"))) {
        f->auth_tried = true;
        if (!f->forgotten)
            learn_auth(f);
        xfer_cancel(x);
        network_or_cache(f);
        return;
    }
    if (status == 421 && !f->fresh_tried) {
        f->fresh_tried = true;
        xfer_cancel(x);
        start_xfer(f, f->method, f->body);
        return;
    }
    commit_response(f);
}

static void do_redirect(Fetch* f);

/**
 * Pass a body chunk on, unless the body belongs to an answer that is not used.
 * @param x (Xfer*)
 * @param c (Str)
 * @return (void)
 */
static void on_data(Xfer* x, Str c) {
    Fetch* f = x->owner;
    if (!f->in_preflight && !f->pending_redirect && !f->use_stored)
        body_chunk(f, c);
}

/**
 * Continue after the exchange: preflight, redirect, stored response, or the end of the body.
 * @param x (Xfer*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(Xfer* x, const char* err) {
    Fetch* f = x->owner;
    if (err && x->proxy && str_eq(str_c(err), S(NET_PROXY_ASKS))) {
        proxy_asked(f->net, x->proxy);
        if (f->r && f->verdict && f->verdict->ask) {
            f->proxy_waits  = true;
            f->in_preflight = false;
            f->status       = 407;
            headers_free(&f->rh);
            f->rh = (Headers){0};
            park(f, false);
            return;
        }
    }
    if (err && near_refused(err)) {
        near_stop(f, near_refused(err));
        return;
    }
    if (f->in_preflight) {
        if (err) {
            finish(f, err);
            return;
        }
        Headers hs = f->rh;
        f->rh      = (Headers){0};
        preflight_answer(f, f->status, &hs);
        headers_free(&hs);
    } else if (f->unpacked && err)
        finish(f, err);
    else if (f->pending_redirect)
        do_redirect(f);
    else if (err) {
        const bool ours = str_starts(str_c(err), S("dns:")) || str_starts(str_c(err), S("proxy:"));
        if (ours ? !refused_by_proxy(f, str_c(err)) : !fall_back(f, UP_REFUSED))
            finish(f, err);
    } else if (f->use_stored) {
        if (!serve_stored(f, f->stored))
            finish(f, "http: unusable stored response");
    } else
        body_end(f);
}

/**
 * Report upload progress, every 50 ms at most and at the end.
 * @param x (Xfer*)
 * @return (void)
 */
static void on_sent(Xfer* x) {
    Fetch* f = x->owner;
    f64 now  = now_ms();
    if (!f->r || f->in_preflight || (now - f->last_progress < 50 && x->body_off < x->body.n))
        return;
    f->last_progress = now;
    Event* e         = xcalloc(1, sizeof *e);
    *e               = (Event){.type = EV_SENT, .r = f->r, .a = x->body_off, .b = x->body.n};
    post_event(f->net, e);
}

/**
 * Keep a part of the body that comes decoded, and pass it on if that may be.
 * @param x (Xfer*)
 * @param c (Str)
 * @return (void)
 */
static void on_plain(Xfer* x, Str c) {
    Fetch* f = x->owner;
    if (f->in_preflight || f->pending_redirect || f->use_stored)
        return;
    buf_puts(&f->plain, c);
    plain_give(f);
}

static const XferOps fetch_ops = {on_headers, on_data, on_done, on_sent, on_plain};

/**
 * The request has come to a place where it must not go: ask the host if it may decide that, else
 * end it.
 * @param f (Fetch*)
 * @param bit (u8) one of NEAR_
 * @return (void)
 */
static void near_stop(Fetch* f, u8 bit) {
    if (!(f->near_ask & bit) || !f->r) {
        finish(f, near_error(bit));
        return;
    }
    f->at_door = true;
    f->near_ask &= (u8)~bit;
    Event* e = xcalloc(1, sizeof *e);
    *e       = (Event){.type = EV_NEAR, .r = f->r, .a = f->id, .b = f->near_from, .code = bit};
    buf_puts(&e->data, cur(f)->href);
    post_event(f->net, e);
}

/**
 * Take the answer of the host: go on with the address that the request has come to, or end it.
 * @param n (Net*)
 * @param id (u64)
 * @param bit (u8) what it may go to, or 0
 * @return (bool) false when there is no such request
 */
bool fetch_near(Net* n, u64 id, u8 bit) {
    Fetch* f = n->fetches;
    while (f && f->id != id)
        f = f->next;
    if (!f || !f->at_door)
        return false;
    f->at_door = false;
    if (!bit) {
        finish(f, near_error(NEAR_NETWORK));
        return true;
    }
    f->outside &= (u8)~bit;
    f->in_preflight = f->preflighted = false;
    main_fetch(f);
    return true;
}

/**
 * Resolve the Location of the response, keeping the fragment of the current URL when it has none.
 * @param f (Fetch*)
 * @param next (Url*)
 * @return (const char*) NULL on success, else a static error
 */
static const char* redirect_target(Fetch* f, Url* next) {
    const Url* u = cur(f);
    Str loc      = headers_get(&f->rh, S("Location"));
    for (size_t i = 0; i < f->rh.n; i++)
        if (str_ieq(f->rh.p[i].name, S("Location")) && !str_eq(f->rh.p[i].value, loc))
            return "http: conflicting Location headers";
    Buf enc = {0};
    for (size_t i = 0; i < loc.n; i++)
        if ((u8)loc.p[i] >= 0x80)
            buf_printf(&enc, "%%%02X", (u8)loc.p[i]);
        else
            buf_putc(&enc, loc.p[i]);
    bool ok = url_parse(enc.p ? buf_str(&enc) : S(""), u, next);
    buf_free(&enc);
    if (!ok)
        return "http: malformed redirect address";
    if (u->has_fragment && !next->has_fragment)
        url_set(next, URL_HASH, u->fragment);
    return NULL;
}

/**
 * Count a redirect to next and tell why it must not be followed, as a static error, or NULL.
 * @param f (Fetch*)
 * @param next (const Url*)
 * @return (const char*)
 */
static const char* redirect_refused(Fetch* f, const Url* next) {
    if (!url_is_http(next))
        return "http: redirect to a non-HTTP address";
    if (++f->redirects > MAX_REDIRECTS)
        return "http: too many redirects";
    if (f->same_site && !url_near(next, cur(f)))
        return "blocked: redirect to another site";
    if (far_from(f, next) & ~f->near_ask & host_near(next->host))
        return "blocked: redirect into the local network";
    bool cred  = next->username.n || next->password.n;
    bool cross = f->mode == MODE_CORS && f->origin.present && !origin_same(&f->origin, next);
    return cred && (cross || f->taint == T_CORS) ? "cors: redirect to an address with credentials"
                                                 : NULL;
}

/**
 * Turn the request into a GET without a body where the redirect status asks for that.
 * @param f (Fetch*)
 * @return (void)
 */
static void redirect_method(Fetch* f) {
    static const char* const body_headers[] = {"Content-Encoding", "Content-Language",
                                               "Content-Location", "Content-Type",
                                               "Content-Length"};
    bool post                               = str_eq(f->method, S("POST")),
         reader = str_eq(f->method, S("GET")) || str_eq(f->method, S("HEAD"));
    if (!((f->status == 301 || f->status == 302) && post) && !(f->status == 303 && !reader))
        return;
    f->method = S("GET");
    f->body   = (Str){0};
    for (size_t i = 0; i < ARRAY_LEN(body_headers); i++)
        headers_del(&f->h, str_c(body_headers[i]));
}

static void send_headers(Fetch* f, RespType type);

/**
 * Fetch "HTTP-redirect fetch": follow the Location of the current response.
 * @param f (Fetch*)
 * @return (void)
 */
static void do_redirect(Fetch* f) {
    Url next;
    f->pending_redirect = false;
    const char* err     = redirect_target(f, &next);
    if (err) {
        finish(f, err);
        return;
    }
    if (f->redirect == REDIR_WEB && !url_is_http(&next)) {
        url_free(&next);
        send_headers(f, RESP_OPAQUE_REDIRECT);
        finish(f, NULL);
        return;
    }
    err = redirect_refused(f, &next);
    if (err) {
        url_free(&next);
        finish(f, err);
        return;
    }
    redirect_method(f);
    tidy_redirect(f, &next);
    if (!url_same_origin(cur(f), &next)) {
        headers_del(&f->h, S("Authorization"));
        f->auth_tried = false;
    }
    Str pol = referrer_policy_parse(&f->rh);
    if (pol.n)
        f->policy = pol;
    vec_push(&f->urls, next);
    if (f->proxy_waits)
        f->trial_end = now_ms() + TRIAL_MS;
    else
        trial_settle(f, UP_NEW);
    f->proxy_waits = false;
    f->fresh_tried = f->preflighted = false;
    if (f->verdict && f->r)
        park(f, true);
    else
        main_fetch(f);
}

/**
 * Tell whether a response header is forbidden to script.
 * @param n (Str)
 * @return (bool)
 */
static bool hidden_header(Str n) {
    return str_ieq(n, S("Set-Cookie")) || str_ieq(n, S("Set-Cookie2"));
}

/**
 * Post the response head, filtered for script, with the raw one beside it.
 * @param f (Fetch*)
 * @param type (RespType)
 * @return (void)
 */
static void send_headers(Fetch* f, RespType type) {
    f->headers_sent = true;
    if (!f->r)
        return;
    NetResponse* p = xcalloc(1, sizeof *p);
    Url* u         = cur(f);
    p->type        = type;
    p->t_headers   = f->t_resp;
    p->from_cache  = f->from_cache;
    p->protocol    = spoken(f);
    p->raw_status  = f->status;
    p->raw_near    = MAX(near_noted(&f->rh), net_host_near(f->net, u->host));
    note_sent(f, p);
    url_copy(u, &p->raw_url);
    p->raw_redirected = f->urls.n > 1;
    note_via(f, p);
    for (size_t i = 1; i < f->urls.n; i++)
        p->raw_crossed |= !url_same_origin(&f->urls.p[0], &f->urls.p[i]);
    for (size_t i = 0; i < f->urls.n; i++)
        p->raw_mixed |= mixed_blocked(&f->origin, &f->top, &f->urls.p[i]);
    const Headers* h = head_seen(f);
    for (size_t i = 0; i < h->n; i++) {
        Str n = h->p[i].name, v = h->p[i].value;
        if (str_eq(n, NEAR_NOTE))
            continue;
        headers_add(&p->raw_headers, n, v);
        if (type == RESP_BASIC ? !hidden_header(n)
                               : type == RESP_CORS && !hidden_header(n) &&
                                     header_exposed(h, n, f->cred == CRED_INCLUDE))
            headers_add(&p->headers, n, v);
    }
    if (type == RESP_BASIC || type == RESP_CORS) {
        p->status      = f->status;
        p->status_text = str_own(f->reason);
        p->redirected  = f->urls.n > 1;
        url_copy(u, &p->url);
    } else if (type == RESP_OPAQUE_REDIRECT)
        url_copy(u, &p->url);
    Event* e = xcalloc(1, sizeof *e);
    *e       = (Event){.type = EV_HEADERS, .r = f->r, .resp = p};
    post_event(f->net, e);
}

/**
 * Return the response type that script sees, from the taint.
 * @param f (const Fetch*)
 * @return (RespType)
 */
static RespType resp_type(const Fetch* f) {
    return f->taint == T_BASIC ? RESP_BASIC : f->taint == T_CORS ? RESP_CORS : RESP_OPAQUE;
}

/**
 * Post body bytes to the consumer and pause the exchange when too many are unread.
 * @param f (Fetch*)
 * @param c (Str)
 * @return (void)
 */
static void deliver(Fetch* f, Str c) {
    if (!c.n || !f->r || str_eq(f->method, S("HEAD")))
        return;
    if (f->taint == T_OPAQUE && !f->dest.n && !f->opaque_body)
        return;
    post_data(f->r, c);
    if (f->x.active && atomic_load(&f->r->queued) > f->r->window) {
        atomic_store(&f->r->paused, true);
        if (atomic_load(&f->r->queued) > f->r->window / 4 || !atomic_exchange(&f->r->paused, false))
            xfer_pause(&f->x, true);
    }
}

/**
 * Tell whether a status is a redirect status.
 * @param s (int)
 * @return (bool)
 */
static bool redirect_status(int s) {
    return s == 301 || s == 302 || s == 303 || s == 307 || s == 308;
}

/**
 * Store a redirect without its body, which nobody will read.
 * @param f (Fetch*)
 * @return (void)
 */
static void store_redirect(Fetch* f) {
    f64 off     = wall_ms() - now_ms();
    CacheReq rq = {f->key, &f->x.h};
    Headers h   = {0};
    headers_copy(&h, &f->rh);
    headers_del(&h, S("Content-Length"));
    headers_del(&h, S("Content-Encoding"));
    headers_del(&h, S("Transfer-Encoding"));
    cache_store(f->net->cache, &rq, f->status, f->reason, &h, (Str){0}, f->t_req + off,
                f->t_resp + off);
    headers_free(&h);
    f->store = false;
}

/**
 * Act on a redirect by the redirect mode; false when the response is to be delivered instead.
 * @param f (Fetch*)
 * @return (bool)
 */
static bool commit_redirect(Fetch* f) {
    if (!url_is_http(cur(f)) || !redirect_status(f->status))
        return false;
    if (f->redirect == REDIR_ERROR) {
        finish(f, "http: redirect not allowed");
        return true;
    }
    if (f->redirect == REDIR_MANUAL) {
        send_headers(f, RESP_OPAQUE_REDIRECT);
        finish(f, NULL);
        return true;
    }
    if (!headers_get(&f->rh, S("Location")).p)
        return false;
    if (f->store)
        store_redirect(f);
    f->pending_redirect = true;
    if (f->x.active && worth_draining(f->status, &f->rh))
        return true;
    xfer_cancel(&f->x);
    do_redirect(f);
    return true;
}

/**
 * Tell why a response must not reach the caller, as a static error, or return NULL: CORS check,
 * Cross-Origin-Resource-Policy.
 * @param f (Fetch*)
 * @return (const char*)
 */
static const char* origin_refused(Fetch* f) {
    const char* why = NULL;
    if (f->taint == T_CORS &&
        !cors_check(head_seen(f), serialized_origin(f), f->cred == CRED_INCLUDE, &why))
        return why;
    if (f->taint == T_OPAQUE && corp_blocked(&f->rh, &f->origin, cur(f), f->embed == EMBED_AGREED))
        return "blocked: Cross-Origin-Resource-Policy";
    return NULL;
}

/**
 * Tell whether the response may go to the cache.
 * @param f (const Fetch*)
 * @return (bool)
 */
static bool may_store(const Fetch* f) {
    return (f->x.active || f->held_live) && str_eq(f->method, S("GET")) &&
           f->cmode != CACHE_NO_STORE && cache_storable(f->status, &f->x.h, &f->rh);
}

/**
 * Turn an answer into a redirect to the same address when the host wants the request to be sent
 * again.
 * @param f (Fetch*)
 * @return (void)
 */
static void once_more(Fetch* f) {
    if (!f->verdict || !f->verdict->again)
        return;
    f->verdict->again = false;
    f->status         = 307;
    headers_del(&f->rh, S("Location"));
    headers_add(&f->rh, S("Location"), cur(f)->href);
}

/**
 * Go on once the host was asked what the proxy wants to know: with the same request, or not.
 * @param f (Fetch*)
 * @return (void)
 */
static void proxy_answered(Fetch* f) {
    if (f->verdict && f->verdict->again) {
        once_more(f);
        do_redirect(f);
    } else
        finish(f, NET_PROXY_ASKS);
}

/**
 * Check a response, whatever supplied it, and post its head; f->status, reason and rh are set.
 * @param f (Fetch*)
 * @return (bool) false when f is gone or has moved on, so that no body must follow
 */
static bool commit_response(Fetch* f) {
    if (f->verdict && f->verdict->ask && !f->asked && f->r) {
        park(f, false);
        return true;
    }
    edit_answer(f);
    once_more(f);
    const char* why = origin_refused(f);
    if (why) {
        finish(f, why);
        return false;
    }
    f->store = !f->forgotten && may_store(f);
    if (commit_redirect(f))
        return false;
    if (nosniff_blocked(&f->rh, f->dest)) {
        finish(f, "blocked: MIME type does not fit the destination");
        return false;
    }
    bool sri = f->integrity.n && sri_has_metadata(f->integrity);

    const bool secret = f->taint == T_OPAQUE && !str_eq(cur(f)->scheme, S("file"));
    if (sri && secret) {
        finish(f, "integrity: cross-origin resource without CORS");
        return false;
    }
    OrbVerdict orb = secret ? orb_headers(&f->rh, f->status) : ORB_ALLOW;
    if (orb == ORB_BLOCK) {
        finish(f, "blocked: opaque response");
        return false;
    }
    bool null_body =
        f->status == 204 || f->status == 205 || f->status == 304 || str_eq(f->method, S("HEAD"));
    f->coded     = !null_body && url_is_http(cur(f)) && body_encoded(&f->rh);
    f->whole     = f->coded || sri;
    f->sniff     = orb == ORB_SNIFF && !null_body;
    f->raw.n     = 0;
    f->delivered = 0;
    f->next_try  = 1024;
    if (!sri && !f->sniff)
        send_headers(f, resp_type(f));
    return true;
}

/**
 * Deliver the part of a compressed document that can be decoded already.
 * @param f (Fetch*)
 * @return (void)
 */
static void decode_early(Fetch* f) {
    enum { LARGE = 1 << 20, HUGE_PAGE = 16 << 20 };

    if (f->raw.n < f->next_try || !f->headers_sent || f->mode != MODE_NAVIGATE ||
        f->raw.n > (4u << 20))
        return;
    Buf a = {0}, b = {0};
    bool d;
    size_t n = 0;
    body_decode(&f->rh, buf_str(&f->raw), &a, &d);
    body_decode(&f->rh, str_sub(buf_str(&f->raw), 0, f->raw.n - 64), &b, &d);
    while (n < a.n && n < b.n && a.p[n] == b.p[n])
        n++;
    f->next_try = a.n > HUGE_PAGE ? SIZE_MAX : f->raw.n + (a.n > LARGE ? f->raw.n : f->raw.n / 4);
    if (n > f->delivered) {
        deliver(f, str_sub(buf_str(&a), f->delivered, n));
        f->delivered      = n;
        f->delivered_hash = str_hash(str_sub(buf_str(&a), 0, n));
    }
    buf_free(&a);
    buf_free(&b);
}

/**
 * Tell whether the body of an answer comes decoded beside its bytes.
 * @param f (const Fetch*)
 * @return (bool)
 */
static bool decoded_there(const Fetch* f) { return f->coded && f->net->wire; }

/**
 * Pass on what has come of a decoded body, unless its head is not out yet.
 * @param f (Fetch*)
 * @return (void)
 */
static void plain_give(Fetch* f) {
    if (f->parked || !f->headers_sent || !decoded_there(f))
        return;
    deliver(f, buf_str(&f->plain));
    buf_free(&f->plain);
}

/**
 * Take body bytes: buffer, sniff or deliver them.
 * @param f (Fetch*)
 * @param c (Str)
 * @return (bool) false when the fetch has ended
 */
static bool body_chunk(Fetch* f, Str c) {
    if (f->parked) {
        buf_puts(&f->held, c);
        return true;
    }
    if (f->store && f->raw.n + c.n > cache_max_entry(f->net->cache)) {
        f->store = false;
        if (!f->whole && !f->sniff)
            buf_free(&f->raw);
    }
    if (decoded_there(f) ? f->store || f->from_cache : f->whole || f->store || f->sniff)
        buf_puts(&f->raw, c);
    if (f->whole) {
        if (f->raw.n > MAX_BODY_BUFFER) {
            finish(f, "http: response too large");
            return false;
        }
        if (f->coded && !f->net->wire)
            decode_early(f);
        return true;
    }
    if (f->sniff) {
        if (f->raw.n < 1024)
            return true;
        if (orb_sniff_blocks(str_sub(buf_str(&f->raw), 0, 1024))) {
            finish(f, "blocked: opaque response");
            return false;
        }
        f->sniff = false;
        send_headers(f, resp_type(f));
        deliver(f, buf_str(&f->raw));
        if (!f->store)
            buf_free(&f->raw);
        return true;
    }
    deliver(f, c);
    return true;
}

/**
 * Have the coding of an answer from the cache undone in the process for that; on_done continues.
 * @param f (Fetch*)
 * @return (bool) false when there is nothing to undo, or it has been done
 */
static bool unpack_stored(Fetch* f) {
    if (!decoded_there(f) || !f->from_cache || f->unpacked)
        return false;
    f->unpacked = true;
    f->x.ops    = &fetch_ops;
    f->x.owner  = f;
    f->coding.n = 0;
    headers_get_all(&f->rh, S("Content-Encoding"), &f->coding);
    netwire_decode(f->net, &f->x, buf_str(&f->coding), buf_str(&f->raw));
    return true;
}

/**
 * Finish a complete body: decode, store, check integrity, deliver the rest.
 * @param f (Fetch*)
 * @return (void)
 */
static void body_end(Fetch* f) {
    if (f->parked) {
        f->held_end = true;
        return;
    }
    if (unpack_stored(f))
        return;
    Buf out      = {0};
    bool decoded = false, ok = true;
    const char* err = NULL;
    Str body        = buf_str(&f->raw);
    if (decoded_there(f))
        body = buf_str(&f->plain);
    else if (f->whole && f->coded) {
        ok = body_decode(&f->rh, body, &out, &decoded);
        if (decoded || !ok)
            body = buf_str(&out);
    }
    if (!ok)
        err = "http: corrupt compressed body";
    else if (f->store && !f->forgotten) {
        f64 off     = wall_ms() - now_ms();
        CacheReq rq = {f->key, &f->x.h};
        cache_store(f->net->cache, &rq, f->status, f->reason, &f->rh, buf_str(&f->raw),
                    f->t_req + off, f->t_resp + off);
    }
    if (ok && f->integrity.n && !sri_check(f->integrity, body) && f->whole) {
        buf_free(&out);
        finish(f, "integrity: digest does not match");
        return;
    }
    if (f->sniff && orb_sniff_blocks(str_sub(body, 0, 1024))) {
        buf_free(&out);
        finish(f, "blocked: opaque response");
        return;
    }
    if (!f->headers_sent && !err)
        send_headers(f, resp_type(f));
    if (f->whole || f->sniff) {
        if (f->delivered > body.n ||
            (f->delivered && str_hash(str_sub(body, 0, f->delivered)) != f->delivered_hash))
            err = "http: corrupt compressed body";
        else if (f->headers_sent)
            deliver(f, str_sub(body, f->delivered, body.n));
    }
    buf_free(&out);
    finish(f, err);
}
