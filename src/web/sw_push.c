#include "cachedisk.h"
#include "sw_push.h"
#include "json.h"
#include "os.h"
#include <math.h>
#include <openssl/rand.h>
#include <stdlib.h>

#define DEAF_MS 150000.0
#define ASK_MS 20000.0
#define RETRY_MS 2000.0
#define RETRY_MAX 900000.0
#define RENEW_MS 1000.0
#define EVENTS_MAX 20
#define SILENT_MAX 10
#define STEP_S 10.0
#define PART_MAX (64u << 10)

enum { SUBS_MAX = 100, IDS = 64, ID_MAX = 32 };

typedef struct Asker {
    u64 reg;
    u32 ticket;
    WebInbox* reply;
    f64 until;
} Asker;

struct SwStream {
    NetRequest* r;
    Buf part;
    bool ok, open, renew;
    f64 heard, retry, asked;
    int fails;
    f64 time;
    char ids[IDS][ID_MAX];
    int at;
    VEC(Asker) askers;
    VEC(struct Attached*) attached;
};

typedef struct Attached {
    SwHost* h;
    NetRequest* r;
    Buf body;
    char topic[PUSH_TOPIC + 1];
    bool ok;
} Attached;

/**
 * Return the stream of a host, made on demand.
 * @param h (SwHost*)
 * @return (struct SwStream*)
 */
static struct SwStream* stream(SwHost* h) {
    if (!h->push)
        h->push = xcalloc(1, sizeof *h->push);
    return h->push;
}

/**
 * Count the subscriptions of a browser.
 * @param h (const SwHost*)
 * @return (int)
 */
static int count(const SwHost* h) {
    int n = 0;
    for (size_t i = 0; i < h->regs.n; i++)
        n += h->regs.p[i]->sub != NULL;
    return n;
}

/**
 * Append the path of the file that notes what was read last.
 * @param dir (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void path_of(Str dir, Buf* out) {
    buf_printf(out, STR_FMT "/pushed", STR_ARG(dir));
    buf_putc(out, 0);
}

/**
 * Tell whether a profile has subscriptions.
 * @param dir (Str)
 * @return (bool)
 */
bool sw_push_kept(Str dir) {
    Buf path = {0};
    if (!dir.n)
        return false;
    path_of(dir, &path);
    bool there = os_exists(path.p);
    buf_free(&path);
    return there;
}

/**
 * Note what was read last, or that there are no subscriptions any more.
 * @param h (SwHost*)
 * @return (void)
 */
static void note(SwHost* h) {
    const struct SwStream* s = stream(h);
    Buf path = {0}, b = {0};
    if (!net_profile_dir(h->net).n)
        return;
    path_of(net_profile_dir(h->net), &path);
    if (count(h)) {
        buf_printf(&b, "%.0f\n", s->time);
        for (int i = 0; i < IDS; i++)
            if (s->ids[i][0])
                buf_printf(&b, "%s\n", s->ids[i]);
        cache_write_file(path.p, buf_str(&b), S(""));
    } else
        os_remove(path.p);
    buf_free(&path);
    buf_free(&b);
}

/**
 * Remember a message, so that it does not come twice.
 * @param s (struct SwStream*)
 * @param id (Str)
 * @return (bool) false: it has come already, or has no usable name
 */
static bool first_time(struct SwStream* s, Str id) {
    if (!id.n || id.n >= ID_MAX)
        return false;
    for (size_t i = 0; i < id.n; i++)
        if (id.p[i] <= ' ')
            return false;
    for (int i = 0; i < IDS; i++)
        if (str_eq(str_c(s->ids[i]), id))
            return false;
    snprintf(s->ids[s->at], ID_MAX, STR_FMT, STR_ARG(id));
    s->at = (s->at + 1) % IDS;
    return true;
}

/**
 * The registrations of a profile are there: go on where the last run ended.
 * @param h (SwHost*)
 * @return (void)
 */
void sw_push_begin(SwHost* h) {
    if (web_is_sealed())
        return;
    Buf path = {0}, b = {0};
    if (!count(h)) {
        if (sw_push_kept(net_profile_dir(h->net)))
            note(h);
        return;
    }
    struct SwStream* s = stream(h);
    s->renew           = true;
    path_of(net_profile_dir(h->net), &path);
    if (file_read(path.p, &b)) {
        Str all = buf_str(&b);
        for (int i = 0; all.n && i <= IDS; i++) {
            ptrdiff_t end = str_find_ch(all, '\n');
            Str line      = end < 0 ? all : str_sub(all, 0, (size_t)end);
            all           = str_sub(all, MIN(line.n + 1, all.n), all.n);
            char num[24];
            snprintf(num, sizeof num, STR_FMT, STR_ARG(str_cut(line, sizeof num - 1)));
            if (i)
                first_time(s, line);
            else
                s->time = atof(num);
        }
    }
    if (!(s->time >= 0 && s->time < 1e11))
        s->time = 0;
    buf_free(&path);
    buf_free(&b);
}

/**
 * Forget a subscription.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_push_forget(SwReg* r) {
    if (r->sub)
        OPENSSL_cleanse(r->sub, sizeof *r->sub);
    free(r->sub);
    r->sub = NULL;
}

/**
 * Tell the service of other subscriptions than before.
 * @param h (SwHost*)
 * @return (void)
 */
void sw_push_renew(SwHost* h) {
    if (web_is_sealed())
        return;
    stream(h)->renew = true;
    note(h);
}

/**
 * Take a subscription away.
 * @param r (SwReg*)
 * @return (void)
 */
void sw_push_end(SwReg* r) {
    if (!r->sub)
        return;
    sw_push_forget(r);
    if (r->h->ending)
        return;
    if (!r->gone)
        sw_save(r);
    sw_push_renew(r->h);
}

/**
 * Tell whether the user lets the site of a registration send push messages.
 * @param r (const SwReg*)
 * @return (PermState)
 */
static PermState allowed(const SwReg* r) {
    if (!str_eq(r->top, r->origin))
        return PERM_BLOCK;
    PermState a = browser_service_permission(r->h->b, r->origin, PERM_NOTIFY);
    PermState b = browser_service_permission(r->h->b, r->origin, PERM_PUSH);
    return a == PERM_BLOCK || b == PERM_BLOCK   ? PERM_BLOCK
           : a == PERM_ALLOW && b == PERM_ALLOW ? PERM_ALLOW
                                                : PERM_ASK;
}

/**
 * End the subscriptions of sites that may not have them any more.
 * @param h (SwHost*)
 * @return (void)
 */
void sw_push_check(SwHost* h) {
    for (size_t i = 0; i < h->regs.n; i++)
        if (h->regs.p[i]->sub && allowed(h->regs.p[i]) != PERM_ALLOW)
            sw_push_end(h->regs.p[i]);
}

/**
 * Append a subscription as the file of its registration holds it.
 * @param r (const SwReg*)
 * @param out (Buf*) nothing is appended when there is none
 * @return (void)
 */
void sw_sub_put(const SwReg* r, Buf* out) {
    const SwSub* s = r->sub;
    if (!s)
        return;
    buf_put(out, s->keys.secret, PUSH_SECRET);
    buf_put(out, s->keys.point, PUSH_POINT);
    buf_put(out, s->keys.auth, PUSH_AUTH);
    buf_putc(out, (char)s->visible);
    buf_put(out, s->topic, PUSH_TOPIC);
    if (s->has_app)
        buf_put(out, s->app, PUSH_POINT);
}

/**
 * Read a subscription.
 * @param r (SwReg*) gets it
 * @param s (Str) what sw_sub_put wrote
 * @return (bool) false when it is damaged
 */
bool sw_sub_take(SwReg* r, Str s) {
    enum { FIXED = PUSH_SECRET + PUSH_POINT + PUSH_AUTH + 1 + PUSH_TOPIC };

    if (!s.n)
        return true;
    if (s.n != FIXED && s.n != FIXED + PUSH_POINT)
        return false;
    for (size_t i = FIXED - PUSH_TOPIC; i < FIXED; i++)
        if (!ch_digit(s.p[i]) && !ch_alpha(s.p[i]))
            return false;
    SwSub* sub    = xcalloc(1, sizeof *sub);
    const char* p = s.p;
    memcpy(sub->keys.secret, p, PUSH_SECRET);
    memcpy(sub->keys.point, p += PUSH_SECRET, PUSH_POINT);
    memcpy(sub->keys.auth, p += PUSH_POINT, PUSH_AUTH);
    sub->visible = *(p += PUSH_AUTH) != 0;
    memcpy(sub->topic, p + 1, PUSH_TOPIC);
    sub->has_app = s.n > FIXED;
    if (sub->has_app)
        memcpy(sub->app, s.p + FIXED, PUSH_POINT);
    r->sub = sub;
    return true;
}

/**
 * Return the registration that a topic is for, or NULL.
 * @param h (const SwHost*)
 * @param topic (Str)
 * @return (SwReg*)
 */
static SwReg* subscribed(const SwHost* h, Str topic) {
    SwReg* r = NULL;
    for (size_t i = 0; i < h->regs.n; i++)
        if (h->regs.p[i]->sub && str_eq(str_c(h->regs.p[i]->sub->topic), topic))
            r = h->regs.p[i];
    return r && r->at[SW_ACTIVE] ? r : NULL;
}

/**
 * Give a message to its service worker.
 * @param h (SwHost*)
 * @param r (SwReg*)
 * @param has (bool) it has a body
 * @param wire (const Str*) that body as it was sent; NULL: it cannot be read
 * @return (void)
 */
static void hand_on(SwHost* h, SwReg* r, bool has, const Str* wire) {
    if (allowed(r) != PERM_ALLOW) {
        sw_push_end(r);
        return;
    }
    int waiting = 0;
    for (size_t i = 0; i < h->pending.n; i++)
        waiting += h->pending.p[i].kind == SWE_PUSH && h->pending.p[i].v->reg == r;
    Buf text = {0};
    bool ok  = wire && (!has || sw_push_open(&r->sub->keys, *wire, &text));
    if (!ok || waiting >= EVENTS_MAX) {
        LOGD("web", "push: a message for " STR_FMT " was dropped", STR_ARG(r->scope));
        buf_free(&text);
        return;
    }
    if (browser_service_apart(h->b)) {
        browser_service_pushed(h->b, r->key, r->scope, has, buf_str(&text));
        buf_free(&text);
        return;
    }
    SwEvent* e = sw_event_new(r->at[SW_ACTIVE], SWE_PUSH);
    e->has     = has;
    e->data    = text;
    sw_send(r->at[SW_ACTIVE], e);
}

/**
 * Drop the request for an attached message.
 * @param a (Attached*) freed
 * @return (void)
 */
static void attached_free(Attached* a) {
    struct SwStream* s = a->h->push;
    for (size_t i = 0; i < s->attached.n; i++)
        if (s->attached.p[i] == a)
            vec_remove(&s->attached, i--);
    buf_free(&a->body);
    free(a);
}

/**
 * NetCallbacks.headers of an attached message.
 * @param ud (void*) Attached
 * @param r (const NetResponse*)
 * @return (void)
 */
static void attached_head(void* ud, const NetResponse* r) {
    ((Attached*)ud)->ok = r->status == 200;
}

/**
 * NetCallbacks.data of an attached message.
 * @param ud (void*) Attached
 * @param c (Str)
 * @return (void)
 */
static void attached_data(void* ud, Str c) {
    Attached* a = ud;
    if (a->body.n <= PART_MAX)
        buf_puts(&a->body, c);
}

/**
 * NetCallbacks.done of an attached message: it is whole.
 * @param ud (void*) Attached
 * @param err (const char*)
 * @return (void)
 */
static void attached_done(void* ud, const char* err) {
    Attached* a     = ud;
    SwReg* r        = subscribed(a->h, str_c(a->topic));
    const Str whole = buf_str(&a->body);
    if (r)
        hand_on(a->h, r, true, !err && a->ok && a->body.n <= PART_MAX ? &whole : NULL);
    attached_free(a);
}

/**
 * Fetch a message that the service keeps as a file, being too long for a line. Only a file of the
 * service itself is asked for.
 * @param h (SwHost*)
 * @param l (const SwPushLine*)
 * @return (void)
 */
static void fetch_attached(SwHost* h, const SwPushLine* l) {
    struct SwStream* s = h->push;
    Arena ar           = {0};
    const Str url      = json_text(json_parse(&ar, l->attachment), "url");
    Buf base           = {0};
    buf_printf(&base, "%s/file/", browser_push_service(h->b));
    if (str_starts(url, buf_str(&base)) && l->topic.n == PUSH_TOPIC && s->attached.n < EVENTS_MAX) {
        Attached* a = xcalloc(1, sizeof *a);
        a->h        = h;
        memcpy(a->topic, l->topic.p, PUSH_TOPIC);
        NetFetch f      = {.method   = S("GET"),
                           .url      = url,
                           .mode     = MODE_NO_CORS,
                           .cred     = CRED_OMIT,
                           .cache    = CACHE_NO_STORE,
                           .redirect = REDIR_ERROR,
                           .dest     = S("empty"),
                           .priority = -1};
        NetCallbacks cb = {a, attached_head, attached_data, attached_done, NULL};
        vec_push(&s->attached, a);
        a->r = net_fetch(h->net, &f, &cb);
        if (!a->r)
            attached_free(a);
    }
    buf_free(&base);
    arena_free(&ar);
}

/**
 * Give a message to the service worker that it is for.
 * @param h (SwHost*)
 * @param l (const SwPushLine*)
 * @return (void)
 */
static void deliver(SwHost* h, const SwPushLine* l) {
    SwReg* r = subscribed(h, l->topic);
    if (!r)
        return;
    if (l->attachment.n) {
        fetch_attached(h, l);
        return;
    }
    Buf body       = {0};
    const bool in  = str_eq(l->encoding, S("base64"));
    const bool ok  = in ? web_base64_decode(l->message, &body) : str_eq(l->message, S("triggered"));
    const Str wire = buf_str(&body);
    hand_on(h, r, in, ok ? &wire : NULL);
    buf_free(&body);
}

/**
 * A push event is over: end the subscription of a site that keeps waking its service worker without
 * showing the user anything.
 * @param h (SwHost*)
 * @param p (const SwPending*)
 * @return (void)
 */
void sw_push_over(SwHost* h, const SwPending* p) {
    SwReg* r = p->v->reg;
    if (!r->sub)
        return;
    bool seen       = r->shown >= p->since;
    const WebRT* rt = web_rt(h->rt);
    for (size_t i = 0; i < rt->webs.n && !seen; i++) {
        Web* w = rt->webs.p[i];
        seen   = sw_is_client(h, w) && !page_hidden(w->page) && sw_same_key(r, w);
    }
    r->sub->silent = seen ? 0 : r->sub->silent + 1;
    if (r->sub->silent >= SILENT_MAX)
        sw_push_end(r);
}

/**
 * Answer with the subscription of a registration.
 * @param to (WebInbox*)
 * @param ticket (u32)
 * @param r (const SwReg*) with one
 * @return (void)
 */
static void give(WebInbox* to, u32 ticket, const SwReg* r) {
    SwTell* t = sw_tell(SWT_REPLY);
    Buf url   = {0};
    buf_printf(&url, "%s/%s?up=1", browser_push_service(r->h->b), r->sub->topic);
    t->text  = sw_own(buf_str(&url));
    t->event = r->id;
    t->sub   = xmalloc(sizeof *t->sub);
    *t->sub  = *r->sub;
    memset(t->sub->keys.secret, 0, PUSH_SECRET);
    sw_reply_to(to, ticket, t);
    buf_free(&url);
}

/**
 * Answer those who wait for a new subscription.
 * @param h (SwHost*)
 * @param now (f64) those whose time is up get an error; INFINITY: all of them
 * @return (void)
 */
static void answer(SwHost* h, f64 now) {
    struct SwStream* s = h->push;
    for (size_t i = 0; i < s->askers.n;) {
        Asker a  = s->askers.p[i];
        SwReg* r = sw_reg(h, a.reg);
        bool has = r && r->sub, ok = has && s->open && !s->renew;
        if (!ok && has && now < a.until) {
            i++;
            continue;
        }
        vec_remove(&s->askers, i);
        if (ok)
            give(a.reply, a.ticket, r);
        else {
            SwTell* t = sw_tell(SWT_REPLY);
            t->error  = "AbortError";
            t->text   = sw_own(S("Registration failed - push service error"));
            sw_reply_to(a.reply, a.ticket, t);
            if (has)
                sw_push_end(r);
        }
        web_inbox_unref(a.reply);
    }
}

/**
 * Tell whether a registration has a subscription that the service knows.
 * @param r (const SwReg*)
 * @return (bool)
 */
static bool settled(const SwReg* r) {
    const struct SwStream* s = r->h->push;
    for (size_t i = 0; s && i < s->askers.n; i++)
        if (s->askers.p[i].reg == r->id)
            return false;
    return r->sub;
}

/**
 * Hear a line of the service.
 * @param h (SwHost*)
 * @param line (Str)
 * @return (void)
 */
static void hear(SwHost* h, Str line) {
    struct SwStream* s = h->push;
    SwPushLine l;
    if (!sw_push_line(line, &l))
        return;
    bool said = str_eq(l.event, S("message"));
    if (str_eq(l.event, S("open"))) {
        s->open  = true;
        s->fails = 0;
        if (s->time <= 0)
            s->time = l.time;
        note(h);
    }
    if (said && !first_time(s, l.id))
        return;
    if (l.time > s->time && l.time < 1e11)
        s->time = l.time;
    if (said) {
        note(h);
        deliver(h, &l);
    }
}

/**
 * Fetch callback: is it the service, or something in its place?
 * @param ud (void*) SwHost*
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_head(void* ud, const NetResponse* r) {
    struct SwStream* s = ((SwHost*)ud)->push;
    s->ok              = r->status == 200;
    s->heard           = now_ms();
}

/**
 * Fetch callback: lines, in pieces.
 * @param ud (void*) SwHost*
 * @param c (Str)
 * @return (void)
 */
static void on_data(void* ud, Str c) {
    SwHost* h          = ud;
    struct SwStream* s = h->push;
    s->heard           = now_ms();
    while (s->ok && c.n) {
        ptrdiff_t end = str_find_ch(c, '\n');
        Str piece     = end < 0 ? c : str_sub(c, 0, (size_t)end);
        c             = str_sub(c, MIN(piece.n + 1, c.n), c.n);
        if (s->part.n <= PART_MAX)
            buf_puts(&s->part, piece);
        if (end < 0)
            return;
        if (s->part.n <= PART_MAX)
            hear(h, buf_str(&s->part));
        s->part.n = 0;
    }
}

/**
 * The request has ended: try again later, less often each time.
 * @param s (struct SwStream*)
 * @return (void)
 */
static void failed(struct SwStream* s) {
    u8 dice  = 0;
    f64 wait = MIN(RETRY_MS * pow(2, MIN(s->fails, 20)), RETRY_MAX);
    RAND_bytes(&dice, 1);
    s->r     = NULL;
    s->open  = false;
    s->retry = now_ms() + wait * (.75 + dice / 512.);
    s->fails++;
}

/**
 * Fetch callback: it is over.
 * @param ud (void*) SwHost*
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    SwHost* h = ud;
    LOGD("web", "push: %s", err ? err : "the service closed the connection");
    failed(h->push);
    answer(h, INFINITY);
}

/**
 * Open the request for all topics, in place of the one there is.
 * @param h (SwHost*)
 * @return (void)
 */
static void listen_all(SwHost* h) {
    struct SwStream* s = h->push;
    if (s->r)
        net_cancel(s->r);
    s->r      = NULL;
    s->part.n = 0;
    s->ok = s->open = s->renew = false;
    sw_push_check(h);
    s->renew = false;
    if (!count(h))
        return;
    Buf url = {0};
    buf_printf(&url, "%s/", browser_push_service(h->b));
    for (size_t i = 0, n = 0; i < h->regs.n; i++)
        if (h->regs.p[i]->sub)
            buf_printf(&url, "%s%s", n++ ? "," : "", h->regs.p[i]->sub->topic);
    buf_puts(&url, S("/json?up=1"));
    if (s->time > STEP_S)
        buf_printf(&url, "&since=%.0f", s->time - STEP_S);
    Headers plain = {0};
    headers_add(&plain, S("Accept-Encoding"), S("identity"));
    NetFetch f      = {.method   = S("GET"),
                       .headers  = &plain,
                       .url      = buf_str(&url),
                       .mode     = MODE_NO_CORS,
                       .cred     = CRED_OMIT,
                       .cache    = CACHE_NO_STORE,
                       .redirect = REDIR_ERROR,
                       .dest     = S("empty"),
                       .priority = -1};
    NetCallbacks cb = {.ud = h, .headers = on_head, .data = on_data, .done = on_done};
    s->heard = s->asked = now_ms();
    s->r                = net_fetch(h->net, &f, &cb);
    if (!s->r)
        failed(s);
    headers_free(&plain);
    buf_free(&url);
}

/**
 * Return when a request for other topics may begin.
 * @param h (const SwHost*)
 * @return (f64)
 */
static f64 renewal(const SwHost* h) { return count(h) ? h->push->asked + RENEW_MS : 0; }

/**
 * Keep the request open while there are subscriptions.
 * @param h (SwHost*)
 * @param now (f64)
 * @return (void)
 */
void sw_push_turn(SwHost* h, f64 now) {
    struct SwStream* s = h->push;
    if (!s)
        return;
    if (s->r && now > s->heard + DEAF_MS) {
        net_cancel(s->r);
        failed(s);
    }
    if ((s->renew && now >= renewal(h)) || (!s->renew && !s->r && count(h) && now >= s->retry))
        listen_all(h);
    answer(h, now);
}

/**
 * Return when sw_push_turn has something to do, or INFINITY.
 * @param h (const SwHost*)
 * @return (f64)
 */
f64 sw_push_wake(const SwHost* h) {
    const struct SwStream* s = h->push;
    if (!s)
        return INFINITY;
    f64 t = s->renew ? renewal(h) : s->r ? s->heard + DEAF_MS + 1 : count(h) ? s->retry : INFINITY;
    for (size_t i = 0; i < s->askers.n; i++)
        t = MIN(t, s->askers.p[i].until);
    return t;
}

/**
 * Close the request: the browser ends.
 * @param h (SwHost*)
 * @return (void)
 */
void sw_push_free(SwHost* h) {
    struct SwStream* s = h->push;
    if (!s)
        return;
    if (s->r)
        net_cancel(s->r);
    while (s->attached.n) {
        net_cancel(vec_last(&s->attached)->r);
        attached_free(vec_last(&s->attached));
    }
    vec_free(&s->attached);
    for (size_t i = 0; i < s->askers.n; i++)
        web_inbox_unref(s->askers.p[i].reply);
    vec_free(&s->askers);
    buf_free(&s->part);
    free(s);
    h->push = NULL;
}

/**
 * Make a topic that nobody can guess: "up", which the service knows such topics by, and 71 bits.
 * @param out (char*) PUSH_TOPIC + 1 bytes
 * @return (bool)
 */
static bool topic_new(char* out) {
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    u8 b;
    size_t n = 2;
    memcpy(out, "up", 2);
    while (n < PUSH_TOPIC) {
        if (RAND_bytes(&b, 1) != 1)
            return false;
        if (b < 248)
            out[n++] = set[b % 62];
    }
    out[n] = 0;
    return true;
}

/**
 * subscribe(): find the subscription or make one, and answer when the service has heard of it.
 * @param h (SwHost*)
 * @param c (SwCmd*)
 * @param r (SwReg*)
 * @return (void)
 */
static void subscribe(SwHost* h, SwCmd* c, SwReg* r) {
    if (!r->at[SW_ACTIVE] || r->gone) {
        sw_reply(c, "InvalidStateError", "The registration has no active service worker.");
        return;
    }
    if (allowed(r) != PERM_ALLOW) {
        sw_reply(c, "NotAllowedError", "Registration failed - permission denied");
        return;
    }
    const SwSub* old = r->sub;
    if (old && (old->visible != c->flag || old->has_app != c->has ||
                (c->has && memcmp(old->app, c->a.p, PUSH_POINT) != 0))) {
        sw_reply(c, "InvalidStateError",
                 "There is a subscription with other options already; unsubscribe it first.");
        return;
    }
    if (settled(r)) {
        give(c->reply, c->ticket, r);
        return;
    }
    if (!old) {
        SwSub* s = xcalloc(1, sizeof *s);
        bool can = *browser_push_service(h->b) && (web_is_sealed() || net_profile_dir(h->net).n) &&
                   count(h) < SUBS_MAX;
        if (!can || !sw_keys_new(&s->keys) || !topic_new(s->topic)) {
            free(s);
            sw_reply(c, "AbortError", "Registration failed - push service not available");
            return;
        }
        s->visible = c->flag;
        s->has_app = c->has;
        if (c->has)
            memcpy(s->app, c->a.p, PUSH_POINT);
        r->sub = s;
        if (!web_is_sealed())
            stream(h)->renew = true;
        sw_save(r);
    }
    if (web_is_sealed()) {
        give(c->reply, c->ticket, r);
        return;
    }
    Asker a = {r->id, c->ticket, web_inbox_ref(c->reply), now_ms() + ASK_MS};
    vec_push(&stream(h)->askers, a);
}

/**
 * Do what a site asks about its subscription.
 * @param h (SwHost*)
 * @param c (SwCmd*)
 * @param r (SwReg*)
 * @return (void)
 */
void sw_push_cmd(SwHost* h, SwCmd* c, SwReg* r) {
    static const char* const states[] = {
        [PERM_ASK] = "prompt", [PERM_ALLOW] = "granted", [PERM_BLOCK] = "denied"};
    if (c->kind == SWC_PUSH) {
        subscribe(h, c, r);
        return;
    }
    if (c->kind == SWC_PUSH_GET && settled(r) && allowed(r) == PERM_ALLOW) {
        give(c->reply, c->ticket, r);
        return;
    }
    SwTell* t = sw_tell(SWT_REPLY);
    if (c->kind == SWC_PUSH_STATE)
        t->text = sw_own(str_c(states[allowed(r)]));
    if (c->kind == SWC_PUSH_END && r->sub && str_find(c->a, str_c(r->sub->topic)) >= 0) {
        t->flag = true;
        sw_push_end(r);
    }
    sw_reply_to(c->reply, c->ticket, t);
}
