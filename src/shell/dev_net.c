#include "dev.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { KEPT_MAX = 2000, ASKERS_MAX = 300, ASKER_BYTES = 64 << 10 };

static const char BLOCKED[] = "net::ERR_BLOCKED_BY_CLIENT";

#define BODY_MAX ((size_t)10 << 20)
#define BODIES_MAX ((size_t)100 << 20)

typedef struct Asked {
    u64 id, loader;
    int tab;
    u32 frame, place;
    bool document, told;
    bool extra;
    int status;
    char *type, *url, *mime, *posted;
    char* who;
    u64 wire;
    const char* failed;
    const char* why;
    Buf body;
    u64 size;
    bool cut, cached;
    bool waits;
    Url to;
    char *method, *referrer;
    Buf sends;
    Headers head;
    bool auth;
    char* logs;
    char* proxy;
    bool offline;
    bool held;
    int session;
} Asked;

static VEC(Asked) asked;

typedef struct Asker {
    int tab;
    char *url, *who;
} Asker;

static VEC(Asker) askers;
static size_t held;

/**
 * Return the network that the requests of a tab go through.
 * @param tab (int)
 * @return (Net*) NULL when the tab has gone
 */
static Net* net_of(int tab) {
    Tab* t = dev_tab(tab);
    return t ? browser_net(tab_browser(t)) : NULL;
}

/**
 * Send a request on that waits for a tool which will not answer any more.
 * @param a (Asked*)
 * @return (void)
 */
static void let_go(Asked* a) {
    NetTap q = {.stage = TAP_SEND, .cancel = a->offline};
    Net* n   = a->held ? net_of(a->tab) : NULL;
    a->held  = false;
    if (n)
        net_tap_go(n, a->id, &q, NULL);
}

/**
 * Forget what was kept of a request that waited for the tools of its tab.
 * @param a (Asked*)
 * @return (void)
 */
static void first_free(Asked* a) {
    url_free(&a->to);
    free(a->referrer);
    a->referrer = NULL;
    buf_free(&a->sends);
    a->to = (Url){0};
}

/**
 * Free one of the requests.
 * @param i (size_t)
 * @return (void)
 */
static void drop(size_t i) {
    Asked* a = &asked.p[i];
    let_go(a);
    held -= a->body.n;
    buf_free(&a->body);
    free(a->type);
    free(a->url);
    free(a->mime);
    free(a->posted);
    free(a->who);
    free(a->method);
    free(a->logs);
    free(a->proxy);
    headers_free(&a->head);
    first_free(a);
    vec_remove(&asked, i);
}

/**
 * Return an address without its fragment, which no request has.
 * @param url (Str)
 * @return (Str)
 */
static Str no_fragment(Str url) {
    const ptrdiff_t at = str_find_ch(url, '#');
    return at < 0 ? url : str_sub(url, 0, (size_t)at);
}

/**
 * Free one of those who ask.
 * @param i (size_t)
 * @return (char*) who it is, to be freed
 */
static char* asker_take(size_t i) {
    char* who = askers.p[i].who;
    free(askers.p[i].url);
    vec_remove(&askers, i);
    return who;
}

/**
 * Note who asks for the next request to an address.
 * @param t (Tab*)
 * @param url (Str)
 * @param who (Str) an Initiator
 * @return (void)
 */
void dev_net_asker(Tab* t, Str url, Str who) {
    if (who.n > ASKER_BYTES || !dev_wants(t->id, DEV_NETWORK))
        return;
    if (askers.n >= ASKERS_MAX)
        free(asker_take(0));
    vec_push(&askers, (Asker){t->id, str_dupz(no_fragment(url)), str_dupz(who)});
}

/**
 * Return who asked for an address, or for the one before that led to it.
 * @param a (Asked*)
 * @return (Str) an Initiator
 */
static Str who_asked(Asked* a) {
    for (size_t i = 0; i < askers.n && !a->who; i++)
        if (askers.p[i].tab == a->tab && str_eq(str_c(askers.p[i].url), no_fragment(str_c(a->url))))
            a->who = asker_take(i);
    return a->who ? str_c(a->who) : S("{\"type\":\"other\"}");
}

/**
 * Forget the requests of a tab.
 * @param tab (int) 0: of all
 * @return (void)
 */
void dev_net_drop(int tab) {
    for (size_t i = asked.n; i-- > 0;)
        if (!tab || asked.p[i].tab == tab)
            drop(i);
    for (size_t i = askers.n; i-- > 0;)
        if (!tab || askers.p[i].tab == tab)
            free(asker_take(i));
    if (!asked.n)
        vec_free(&asked);
    if (!askers.n)
        vec_free(&askers);
}

/**
 * Append the id of a request.
 * @param a (const Asked*)
 * @param b (Buf*)
 * @return (void)
 */
static void put_id(const Asked* a, Buf* b) {
    if (a->document)
        dev_put(b, "'%f'", (f64)a->loader);
    else
        dev_put(b, "'r%f'", (f64)a->id);
}

/**
 * Append the id of the frame that asked.
 * @param a (const Asked*)
 * @param p (const Page*) as this process has it
 * @param out (Buf*)
 * @return (void)
 */
static void put_frame(const Asked* a, const Page* p, Buf* out) {
    if (a->frame)
        dev_put_frame_id(a->place, a->frame, out);
    else
        dev_frame_id(p, out);
}

/**
 * Return the ResourceType of a request.
 * @param q (const NetTap*)
 * @return (const char*)
 */
static const char* type_of(const NetTap* q) {
    static const struct {
        const char *dest, *type;
    } types[] = {{"document", "Document"}, {"iframe", "Document"}, {"frame", "Document"},
                 {"script", "Script"},     {"worker", "Script"},   {"style", "Stylesheet"},
                 {"image", "Image"},       {"font", "Font"},       {"video", "Media"},
                 {"audio", "Media"},       {"track", "TextTrack"}, {"manifest", "Manifest"}};

    for (size_t i = 0; i < ARRAY_LEN(types); i++)
        if (str_eq(q->dest, str_c(types[i].dest)))
            return types[i].type;
    for (size_t i = 0; q->headers && i < q->headers->n; i++)
        if (str_ieq(q->headers->p[i].name, S("Accept")) &&
            str_eq(q->headers->p[i].value, S("text/event-stream")))
            return "EventSource";
    return "Fetch";
}

/**
 * Append headers as an object; those of the same name in one line each.
 * @param h (const Headers*) may be NULL
 * @param out (Buf*)
 * @return (void)
 */
static void put_headers(const Headers* h, Buf* out) {
    int n = 0;
    buf_putc(out, '{');
    for (size_t i = 0; h && i < h->n; i++) {
        bool seen = false;
        for (size_t k = 0; k < i; k++)
            seen |= str_ieq(h->p[k].name, h->p[i].name);
        if (seen)
            continue;
        Buf v = {0};
        for (size_t k = i; k < h->n; k++)
            if (str_ieq(h->p[k].name, h->p[i].name)) {
                if (k != i)
                    buf_putc(&v, '\n');
                buf_puts(&v, h->p[k].value);
            }
        dev_put(out, "%r%s:%s", n++ ? S(",") : S(""), h->p[i].name, buf_str(&v));
        buf_free(&v);
    }
    buf_putc(out, '}');
}

/**
 * Append a Response.
 * @param q (const NetTap*)
 * @param mime (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void put_response(const NetTap* q, Str mime, Buf* out) {
    dev_put(out, "{'url':%s,'status':%d,'statusText':%s,'headers':", q->url->href, q->status,
            q->status_text);
    put_headers(q->headers, out);
    dev_put(out,
            ",'mimeType':%s,'charset':'','connectionReused':false,'connectionId':0,"
            "'protocol':%z,'fromDiskCache':%b,'encodedDataLength':0,'responseTime':%f,'"
            "securityState':%z}",
            mime, q->protocol ? q->protocol : "", q->cached, wall_ms(),
            str_eq(q->url->scheme, S("https")) ? "secure" : "insecure");
}

/**
 * Send an event about a request.
 * @param a (const Asked*)
 * @param method (const char*)
 * @param rest (Str) members after its id
 * @return (void)
 */
static void tell(const Asked* a, const char* method, Str rest) {
    Buf b = {0};
    buf_puts(&b, S("{\"requestId\":"));
    put_id(a, &b);
    dev_put(&b, ",'timestamp':%f%r}", dev_stamp(), rest);
    dev_emit(a->tab, DEV_NETWORK, method, buf_str(&b));
    buf_free(&b);
}

/**
 * Tell all that went over the wire for a request, cookies included, now that it is known.
 * @param a (Asked*)
 * @param q (const NetTap*) an answer
 * @return (void)
 */
static void tell_wire(Asked* a, const NetTap* q) {
    Buf b    = {0};
    a->extra = q->sent != NULL;
    if (!q->sent)
        return;
    buf_puts(&b, S(",\"associatedCookies\":[],\"headers\":"));
    put_headers(q->sent, &b);
    dev_put(&b, ",'connectTiming':{'requestTime':%f}", dev_stamp());
    tell(a, "Network.requestWillBeSentExtraInfo", buf_str(&b));
    b.n = 0;
    buf_puts(&b, S(",\"blockedCookies\":[],\"headers\":"));
    put_headers(q->headers, &b);
    dev_put(&b, ",'resourceIPAddressSpace':'Unknown','statusCode':%d", q->status);
    tell(a, "Network.responseReceivedExtraInfo", buf_str(&b));
    buf_free(&b);
}

/**
 * Tell whether a wildcard pattern of a tool fits an address: * is any text, ? one character.
 * @param p (Str)
 * @param s (Str)
 * @return (bool)
 */
static bool fits(Str p, Str s) {
    size_t i = 0, k = 0, star = SIZE_MAX, from = 0;
    while (k < s.n) {
        if (i < p.n && p.p[i] == '*') {
            star = i++;
            from = k;
        } else if (i < p.n && (p.p[i] == '?' || p.p[i] == s.p[k])) {
            i++;
            k++;
        } else if (star != SIZE_MAX) {
            i = star + 1;
            k = ++from;
        } else
            return false;
    }
    while (i < p.n && p.p[i] == '*')
        i++;
    return i == p.n;
}

/**
 * Tell whether a session does not want an address to be asked for.
 * @param s (const DevSession*)
 * @param url (Str)
 * @return (bool)
 */
static bool is_blocked(const DevSession* s, Str url) {
    for (size_t i = 0; i < s->blocked.n; i++) {
        const Str p = str_c(s->blocked.p[i]);
        if (str_find_ch(p, '*') >= 0 ? fits(p, url) : str_find(url, p) >= 0)
            return true;
    }
    return false;
}

/**
 * Change what is about to be sent as tools want it: more headers, no cache.
 * @param a (Asked*)
 * @param t (const Tab*)
 * @param q (NetTap*)
 * @return (void)
 */
static void add_headers(Asked* a, const Tab* t, NetTap* q) {
    Str agent, languages;
    a->offline = dev_acts_send(t->id, &agent, &languages);
    if (agent.n)
        header_edit(&q->send, HEADER_SET, S("User-Agent"), agent);
    if (languages.n)
        header_edit(&q->send, HEADER_SET, S("Accept-Language"), languages);
    EACH_SESSION(s)
    q->ask_answer |= s->tab == t->id && s->auths;
    EACH_SESSION(s) {
        if (s->kind != DEV_TARGET || s->tab != t->id)
            continue;
        Str rest = str_c(s->headers);
        while (rest.n) {
            ptrdiff_t nl = str_find_ch(rest, '\n');
            Str line     = str_sub(rest, 0, nl < 0 ? rest.n : (size_t)nl);
            rest         = nl < 0 ? S("") : str_sub(rest, (size_t)nl + 1, rest.n);
            ptrdiff_t c  = str_find_ch(line, ':');
            if (c > 0)
                header_edit(&q->send, HEADER_SET, str_sub(line, 0, (size_t)c),
                            str_sub(line, (size_t)c + 1, line.n));
        }
        if (s->fresh)
            header_edit(&q->send, HEADER_SET, S("Cache-Control"), S("no-cache"));
        if (is_blocked(s, q->url->href)) {
            q->cancel = true;
            a->why    = BLOCKED;
        }
    }
}

/**
 * Append what a request sends, as a text and as bytes.
 * @param body (Str)
 * @param b (Buf*)
 * @return (void)
 */
static void put_body(Str body, Buf* b) {
    dev_put(b, ",'hasPostData':true,'postData':%s,'postDataEntries':[{'bytes':'", body);
    base64_put(body, b);
    buf_puts(b, S("\"}]"));
}

/**
 * Collect the headers of a request as far as they are known before it goes out.
 * @param a (const Asked*)
 * @param q (const NetTap*)
 * @param out (Headers*) to be freed
 * @return (void)
 */
static void known_headers(const Asked* a, const NetTap* q, Headers* out) {
    Str agent, languages;
    dev_acts_send(a->tab, &agent, &languages);
    if (q->mode == MODE_NAVIGATE)
        headers_add(out, S("Upgrade-Insecure-Requests"), S("1"));
    headers_add(out, S("User-Agent"), agent.n ? agent : str_c(net_default_user_agent()));
    if (!headers_get(&a->head, S("Accept")).p)
        headers_add(out, S("Accept"), net_accept(q->mode, q->dest));
    for (size_t i = 0; i < a->head.n; i++)
        headers_set(out, a->head.p[i].name, a->head.p[i].value);
    if (q->referrer.n)
        headers_set(out, S("Referer"), q->referrer);
    if (languages.n)
        headers_set(out, S("Accept-Language"), languages);
    for (size_t i = 0; i < q->send.n; i++)
        if (q->send.p[i].op == HEADER_SET)
            headers_set(out, q->send.p[i].name, q->send.p[i].value);
}

/**
 * A request is about to go out.
 * @param a (Asked*)
 * @param t (Tab*)
 * @param p (Page*)
 * @param q (NetTap*)
 * @return (void)
 */
static void sends(Asked* a, Tab* t, Page* p, NetTap* q) {
    Buf b = {0}, url = {0}, frame = {0};
    Headers known = {0};
    dev_url(p, &url);
    put_frame(a, p, &frame);
    set_z(&a->url, q->url->href);
    set_z(&a->method, q->method);
    add_headers(a, t, q);
    known_headers(a, q, &known);
    dev_put(&b, ",'loaderId':'%f','documentURL':%s,'request':{'url':%s,'method':%s,'headers':",
            (f64)a->loader, a->document ? q->url->href : buf_str(&url), q->url->href, q->method);
    put_headers(&known, &b);
    headers_free(&known);
    if (q->body.n && q->body.n < BODY_MAX) {
        put_body(q->body, &b);
        set_z(&a->posted, q->body);
    }
    dev_put(&b,
            ",'initialPriority':'Medium','referrerPolicy':'strict-origin-when-cross-origin'},"
            "'wallTime':%f,'initiator':%r,'redirectHasExtraInfo':%b,'type':%z,"
            "'frameId':%s,'hasUserGesture':false",
            wall_ms() / 1000, who_asked(a), a->mime && a->extra, a->type, buf_str(&frame));
    if (a->mime) {
        dev_put(&b, ",'redirectResponse':%r", str_c(a->mime));
        free(a->mime);
        a->mime = NULL;
    }
    tell(a, "Network.requestWillBeSent", buf_str(&b));
    buf_free(&b);
    buf_free(&url);
    buf_free(&frame);
    q->ask_done = q->ask_body = true;
}

/**
 * The answer to a request begins.
 * @param a (Asked*)
 * @param p (Page*)
 * @param q (const NetTap*)
 * @return (void)
 */
static void answers(Asked* a, Page* p, const NetTap* q) {
    MimeType m = {0};
    Buf b = {0}, frame = {0};
    if (q->headers) {
        const Str size = str_trim(headers_get(q->headers, S("Content-Length")));
        headers_extract_mime(q->headers, &m);
        for (size_t i = 0; i < size.n && ch_digit(size.p[i]) && a->wire < (u64)1 << 50; i++)
            a->wire = a->wire * 10 + (u64)(size.p[i] - '0');
    }
    a->cached = q->cached;
    set_z(&a->mime, m.essence);
    a->status = q->status;
    put_frame(a, p, &frame);
    dev_put(&b,
            ",'loaderId':'%f','type':%z,'hasExtraInfo':%b,'frameId':%s,'response':", (f64)a->loader,
            a->type, a->extra, buf_str(&frame));
    put_response(q, m.essence, &b);
    tell(a, "Network.responseReceived", buf_str(&b));
    a->told = true;
    mime_free(&m);
    buf_free(&b);
    buf_free(&frame);
}

/**
 * Keep a part of a body, as long as there is room.
 * @param a (Asked*)
 * @param chunk (Str)
 * @return (void)
 */
static void keep(Asked* a, Str chunk) {
    a->size += chunk.n;
    if (a->cut || a->body.n + chunk.n > BODY_MAX) {
        held -= a->body.n;
        buf_free(&a->body);
        a->cut = true;
        return;
    }
    buf_puts(&a->body, chunk);
    held += chunk.n;
    for (size_t i = 0; held > BODIES_MAX && i < asked.n; i++)
        if (&asked.p[i] != a && asked.p[i].body.n) {
            held -= asked.p[i].body.n;
            buf_free(&asked.p[i].body);
            asked.p[i].cut = true;
        }
}

/**
 * Name an error as the developer tools protocol does.
 * @param why (const char*) NetResponse.error
 * @return (const char*)
 */
const char* dev_net_error(const char* why) {
    static const struct {
        const char *ours, *theirs;
    } all[] = {{"proxy: ", "net::ERR_PROXY_CONNECTION_FAILED"},
               {"dns: ", "net::ERR_NAME_NOT_RESOLVED"},
               {"timeout: ", "net::ERR_TIMED_OUT"},
               {"connect: address unreachable", "net::ERR_ADDRESS_UNREACHABLE"},
               {"connect: ", "net::ERR_CONNECTION_REFUSED"},
               {"tls: certificate not trusted: ", "net::ERR_CERT_AUTHORITY_INVALID"},
               {"tls: host name", "net::ERR_CERT_COMMON_NAME_INVALID"},
               {"tls: ", "net::ERR_SSL_PROTOCOL_ERROR"},
               {"http: too many redirects", "net::ERR_TOO_MANY_REDIRECTS"},
               {"http: redirect to a non-HTTP address", "net::ERR_UNSAFE_REDIRECT"},
               {"http: connection closed by the server", "net::ERR_EMPTY_RESPONSE"},
               {"http: the answer ended before its headers", "net::ERR_EMPTY_RESPONSE"},
               {"http: malformed", "net::ERR_INVALID_HTTP_RESPONSE"},
               {"http: the answer was cut off", "net::ERR_CONTENT_LENGTH_MISMATCH"},
               {"http: body length", "net::ERR_CONTENT_LENGTH_MISMATCH"},
               {"blocked: content security policy", "net::ERR_BLOCKED_BY_CSP"},
               {"blocked: opaque response", "net::ERR_BLOCKED_BY_ORB"},
               {"blocked: ", "net::ERR_BLOCKED_BY_CLIENT"},
               {"url: unsupported scheme", "net::ERR_UNKNOWN_URL_SCHEME"},
               {"url: ", "net::ERR_INVALID_URL"},
               {"file: not found", "net::ERR_FILE_NOT_FOUND"},
               {"file: ", "net::ERR_ACCESS_DENIED"},
               {"canceled", "net::ERR_ABORTED"}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (str_starts(str_c(why), str_c(all[i].ours)))
            return all[i].theirs;
    return "net::ERR_FAILED";
}

/**
 * Tell why a page shows an error.
 * @param p (Page*)
 * @return (const char*)
 */
const char* dev_net_failure(Page* p) {
    const u64 loader = dev_doc(p)->loader;
    for (size_t i = asked.n; i-- > 0;)
        if (asked.p[i].document && asked.p[i].loader == loader) {
            if (asked.p[i].failed)
                return asked.p[i].failed;
            if (asked.p[i].status >= 400)
                return "net::ERR_HTTP_RESPONSE_CODE_FAILURE";
        }
    return "net::ERR_FAILED";
}

/**
 * A request is over.
 * @param a (Asked*)
 * @param error (const char*)
 * @return (void)
 */
static void ends(Asked* a, const char* error) {
    Buf b = {0};
    if (error) {
        a->failed = a->why ? a->why : dev_net_error(error);
        dev_put(&b, ",'type':%z,'errorText':%z,'canceled':%b", a->type, a->failed,
                str_starts(str_c(error), S("canceled")));
        if (a->why == BLOCKED)
            buf_puts(&b, S(",\"blockedReason\":\"inspector\""));
        tell(a, "Network.loadingFailed", buf_str(&b));
    } else {
        dev_put(&b, ",'encodedDataLength':%f", a->cached ? 0 : (f64)(a->wire ? a->wire : a->size));
        tell(a, "Network.loadingFinished", buf_str(&b));
    }
    buf_free(&b);
}

/**
 * Let a session that wants to decide about a request do so: it waits until then.
 * @param a (Asked*)
 * @param p (Page*)
 * @param q (NetTap*)
 * @return (void)
 */
static void asks_tool(Asked* a, Page* p, NetTap* q) {
    EACH_SESSION(s) {
        bool wants = false;
        if (q->cancel || a->held || s->kind != DEV_TARGET || s->tab != a->tab)
            continue;
        for (size_t i = 0; i < s->intercept.n; i++)
            wants |= fits(str_c(s->intercept.p[i]), q->url->href);
        if (!wants)
            continue;
        Buf b = {0}, frame = {0};
        Headers known = {0};
        put_frame(a, p, &frame);
        known_headers(a, q, &known);
        dev_put(&b, "{'requestId':'i%f','request':{'url':%s,'method':%s,'headers':", (f64)a->id,
                q->url->href, q->method);
        put_headers(&known, &b);
        headers_free(&known);
        if (q->body.n && q->body.n < BODY_MAX)
            put_body(q->body, &b);
        dev_put(&b,
                ",'initialPriority':'Medium','referrerPolicy':'strict-origin-when-cross-origin'},"
                "'frameId':%s,'resourceType':%z,'networkId':",
                buf_str(&frame), a->type);
        put_id(a, &b);
        buf_putc(&b, '}');
        a->held    = true;
        a->session = s->serial;
        q->hold    = true;
        dev_emit_to(s, "Fetch.requestPaused", buf_str(&b));
        buf_free(&b);
        buf_free(&frame);
    }
}

/**
 * Ask a tool for the password that a server wants, before anybody sees the answer.
 * @param a (Asked*)
 * @param p (Page*)
 * @param q (NetTap*) TAP_ANSWER
 * @return (void)
 */
static void asks_password(Asked* a, Page* p, NetTap* q) {
    Str how = q->headers ? headers_get(q->headers, S("WWW-Authenticate")) : S("");
    if (!q->proxy && (q->status != 401 || !how.n))
        return;
    EACH_SESSION(s) {
        if (s->tab != a->tab || !s->auths || a->held)
            continue;
        Buf b = {0}, frame = {0}, realm = {0}, origin = {0};
        const ptrdiff_t at = str_find(how, S("realm=\""));
        if (at >= 0) {
            const Str rest = str_sub(how, (size_t)at + 7, how.n);
            buf_puts(&realm, str_sub(rest, 0, (size_t)MAX(str_find_ch(rest, '"'), 0)));
        }
        if (q->proxy)
            buf_puts(&origin, str_c(q->proxy));
        else
            url_origin(q->url, &origin);
        put_frame(a, p, &frame);
        dev_put(&b, "{'requestId':'i%f','request':{'url':%s,'method':%z,'headers':{}},", (f64)a->id,
                q->url->href, a->method ? a->method : "GET");
        dev_put(&b,
                "'frameId':%s,'resourceType':%z,'authChallenge':{'source':%z,'origin':%s,"
                "'scheme':%z,'realm':%s}}",
                buf_str(&frame), a->type, q->proxy ? "Proxy" : "Server", buf_str(&origin),
                q->proxy || str_ieq(str_cut(how, 5), S("basic")) ? "basic" : "digest",
                buf_str(&realm));
        a->held = a->auth = q->hold = true;
        a->session                  = s->serial;
        free(a->proxy);
        a->proxy = q->proxy ? str_dupz(str_c(q->proxy)) : NULL;
        dev_emit_to(s, "Fetch.authRequired", buf_str(&b));
        buf_free(&b);
        buf_free(&frame);
        buf_free(&realm);
        buf_free(&origin);
    }
}

/**
 * A session no longer decides about requests: those that wait for it go on.
 * @param s (DevSession*)
 * @return (void)
 */
void dev_net_leave(DevSession* s) {
    for (size_t i = 0; i < s->intercept.n; i++)
        free(s->intercept.p[i]);
    vec_free(&s->intercept);
    s->auths = false;
    for (size_t i = 0; i < asked.n; i++)
        if (asked.p[i].held && asked.p[i].session == s->serial)
            let_go(&asked.p[i]);
}

/**
 * Stop a request where there is no network, unless a tool may still answer it.
 * @param a (Asked*)
 * @param q (NetTap*)
 * @return (void)
 */
static void stop_offline(Asked* a, NetTap* q) {
    if (!a->offline || q->hold)
        return;
    q->cancel = true;
    a->why    = "net::ERR_INTERNET_DISCONNECTED";
}

/**
 * Tell whether some session wants to decide about requests of a tab.
 * @param tab (int)
 * @return (bool)
 */
static bool decided(int tab) {
    EACH_SESSION(s)
    if (s->kind == DEV_TARGET && s->tab == tab && s->intercept.n)
        return true;
    return false;
}

/**
 * Begin to keep what tools may ask about a request.
 * @param t (Tab*)
 * @param p (Page*)
 * @param q (const NetTap*)
 * @return (Asked*)
 */
static Asked* note_request(Tab* t, Page* p, const NetTap* q) {
    const bool doc  = q->mode == MODE_NAVIGATE;
    const u32 frame = page_is_far(p) ? page_asking_frame() : 0;
    if (asked.n >= KEPT_MAX)
        drop(0);
    vec_push(&asked, (Asked){.id       = q->id,
                             .tab      = t->id,
                             .document = doc,
                             .frame    = frame,
                             .place    = (u32)page_process(p),
                             .loader   = doc     ? dev_next_loader(p, frame)
                                         : frame ? dev_far_loader(t, frame, false)
                                                 : dev_doc(p)->loader,
                             .type     = str_dupz(str_c(type_of(q)))});
    Asked* a = &vec_last(&asked);
    for (size_t k = 0; q->headers && k < q->headers->n; k++)
        headers_add(&a->head, q->headers->p[k].name, q->headers->p[k].value);
    return a;
}

/**
 * Tell tools what has come of a request.
 * @param a (Asked*)
 * @param p (Page*)
 * @param q (NetTap*) at any stage but the first
 * @return (void)
 */
static void came(Asked* a, Page* p, NetTap* q) {
    if (q->stage == TAP_REDIRECT && a->logs) {
        a->extra = false;
    } else if (q->stage == TAP_ANSWER) {
        asks_password(a, p, q);
    } else if (q->stage == TAP_REDIRECT) {
        Buf b = {0};
        tell_wire(a, q);
        put_response(q, S(""), &b);
        set_z(&a->mime, buf_str(&b));
        buf_free(&b);
    } else if (q->stage == TAP_STARTED) {
        tell_wire(a, q);
        answers(a, p, q);
    } else if (q->stage == TAP_DATA) {
        Buf b = {0};
        keep(a, q->chunk);
        dev_put(&b, ",'dataLength':%f,'encodedDataLength':0", (f64)q->chunk.n);
        tell(a, "Network.dataReceived", buf_str(&b));
        buf_free(&b);
    } else if (q->stage == TAP_DONE)
        ends(a, q->error);
}

/**
 * Tell whether some session is about a tab.
 * @param tab (int)
 * @return (bool)
 */
static bool watched(int tab) {
    EACH_SESSION(s)
    if (s->kind == DEV_TARGET && s->tab == tab)
        return true;
    return false;
}

/**
 * Tell tools about a request of a page, and keep what they may ask for.
 * @param t (Tab*)
 * @param p (Page*)
 * @param q (NetTap*)
 * @return (void)
 */
void dev_net_tap(Tab* t, Page* p, NetTap* q) {
    const bool waits = q->stage == TAP_SEND && q->mode == MODE_NAVIGATE && dev_waiting(t->id) &&
                       !page_asking_frame();
    const bool page  = q->mode == MODE_NAVIGATE && watched(t->id);
    if (!waits && !page && !dev_wants(t->id, DEV_NETWORK) && !decided(t->id))
        return;
    size_t i = asked.n;
    while (i > 0 && (asked.p[i - 1].id != q->id || asked.p[i - 1].tab != t->id))
        i--;
    if (!i && q->stage != TAP_SEND)
        return;
    Asked* a = i ? &asked.p[i - 1] : note_request(t, p, q);
    if (waits) {
        q->hold = a->waits = url_parse(q->url->href, NULL, &a->to);
        a->referrer        = str_dupz(q->referrer);
        a->method          = str_dupz(q->method);
        buf_puts(&a->sends, q->body);
        return;
    }
    if (q->stage == TAP_SEND && a->logs) {
        add_headers(a, t, q);
        stop_offline(a, q);
        if (*a->logs)
            header_edit(&q->send, HEADER_SET, S("Authorization"), str_c(a->logs));
        q->ask_done = q->ask_body = true;
        set_z(&a->logs, S(""));
        free(a->logs);
        a->logs = NULL;
    } else if (q->stage == TAP_SEND) {
        sends(a, t, p, q);
        asks_tool(a, p, q);
        stop_offline(a, q);
    } else {
        came(a, p, q);
    }
    a->held &= q->stage == TAP_SEND || q->stage == TAP_ANSWER;
}

/**
 * Tell whether the request for the first document of a tab waits until its tools are ready.
 * @param tab (int)
 * @return (bool)
 */
bool dev_net_holds(int tab) {
    for (size_t i = 0; i < asked.n; i++)
        if (asked.p[i].tab == tab && asked.p[i].waits)
            return true;
    return false;
}

/**
 * The tools of a new tab are ready: they hear of the request for its document, and it goes out.
 * @param tab (int)
 * @return (void)
 */
void dev_net_release(int tab) {
    Tab* t = dev_tab(tab);
    for (size_t i = 0; i < asked.n; i++) {
        Asked* a = &asked.p[i];
        if (a->tab != tab || !a->waits)
            continue;
        NetTap q = {.stage    = TAP_SEND,
                    .id       = a->id,
                    .mode     = MODE_NAVIGATE,
                    .url      = &a->to,
                    .method   = str_c(a->method),
                    .headers  = &a->head,
                    .referrer = str_c(a->referrer),
                    .body     = buf_str(&a->sends)};
        a->waits = false;
        if (t && t->page && (dev_wants(tab, DEV_NETWORK) || decided(tab))) {
            sends(a, t, t->page, &q);
            asks_tool(a, t->page, &q);
            stop_offline(a, &q);
        }
        Net* n = net_of(tab);
        if (n && !q.hold)
            net_tap_go(n, a->id, &q, NULL);
        first_free(a);
        return;
    }
}

/**
 * Network.enable.
 * @param c (DevCall*)
 * @return (void)
 */
static void enable(DevCall* c) { c->s->on |= DEV_NETWORK; }

/**
 * Network.disable.
 * @param c (DevCall*)
 * @return (void)
 */
static void disable(DevCall* c) {
    c->s->on &= ~(u32)DEV_NETWORK;
    if (!dev_wants(c->t->id, DEV_NETWORK))
        dev_net_drop(c->t->id);
}

/**
 * Find the request that a call names.
 * @param c (DevCall*) fails when there is none
 * @return (Asked*)
 */
static Asked* named(DevCall* c) {
    Str id = json_text(c->p, "requestId");
    for (size_t i = asked.n; i-- > 0;) {
        Buf b = {0};
        put_id(&asked.p[i], &b);
        bool is = b.n == id.n + 2 && !memcmp(b.p + 1, id.p, id.n);
        buf_free(&b);
        if (is && asked.p[i].tab == c->t->id)
            return &asked.p[i];
    }
    dev_fail(c, "No resource with given identifier found");
    return NULL;
}

/**
 * Tell whether bytes can be sent as text: valid UTF-8 without a zero.
 * @param s (Str)
 * @return (bool)
 */
static bool is_text_bytes(Str s) {
    for (const char *p = s.p, *end = s.p + s.n; p < end;) {
        const char* at = p;
        u32 cp         = utf8_next(&p, end);
        if (!cp || (cp == 0xFFFD && (p - at != 3 || memcmp(at, "\xEF\xBF\xBD", 3))) ||
            (cp >= 0xD800 && cp < 0xE000))
            return false;
    }
    return true;
}

/**
 * Network.getResponseBody.
 * @param c (DevCall*)
 * @return (void)
 */
static void response_body(DevCall* c) {
    const Asked* a = named(c);
    if (!a)
        return;
    if (a->cut) {
        dev_fail(c, "The body was too large to be kept");
        return;
    }
    Str s     = buf_str(&a->body);
    bool text = is_text_bytes(s);
    if (text)
        dev_put(&c->out, "{'body':%s,'base64Encoded':false}", s);
    else {
        buf_puts(&c->out, S("{\"base64Encoded\":true,\"body\":\""));
        base64_put(s, &c->out);
        buf_puts(&c->out, S("\"}"));
    }
}

/**
 * Append what a tool may read of a file of the page: what came, or what the page is by now.
 * @param c (DevCall*) fails when it is not there
 * @param b (Buf*)
 * @return (bool)
 */
static bool file_text(DevCall* c, Buf* b) {
    const Str url = json_text(c->p, "url");
    for (size_t i = asked.n; i-- > 0;)
        if (asked.p[i].tab == c->t->id && str_eq(str_c(asked.p[i].url), url) && !asked.p[i].cut &&
            asked.p[i].told) {
            buf_puts(b, buf_str(&asked.p[i].body));
            return true;
        }
    Page* p = dev_frame(c->t, json_text(c->p, "frameId"));
    Buf at  = {0};
    if (p && !page_is_far(p) && page_document(p))
        dev_url(p, &at);
    const bool is = at.n && str_eq(buf_str(&at), url);
    buf_free(&at);
    if (is)
        html_serialize(&page_document(p)->n, false, b);
    else
        dev_fail(c, "This file was loaded before the tools were opened");
    return is;
}

/**
 * Page.getResourceContent.
 * @param c (DevCall*)
 * @return (void)
 */
static void resource(DevCall* c) {
    Buf b = {0};
    if (file_text(c, &b)) {
        const bool text = is_text_bytes(buf_str(&b));
        Buf coded       = {0};
        if (!text)
            base64_put(buf_str(&b), &coded);
        dev_put(&c->out, "{'content':%s,'base64Encoded':%b}", buf_str(text ? &b : &coded), !text);
        buf_free(&coded);
    }
    buf_free(&b);
}

/**
 * Network.setExtraHTTPHeaders.
 * @param c (DevCall*)
 * @return (void)
 */
static void extra_headers(DevCall* c) {
    const Json* h = json_get(c->p, "headers");
    Buf b         = {0};
    for (const Json* e = h ? h->child : NULL; e; e = e->next)
        if (header_name_ok(e->key) && header_value_ok(http_trim(e->text)))
            buf_printf(&b, STR_FMT ":" STR_FMT "\n", STR_ARG(e->key), STR_ARG(e->text));
    set_z(&c->s->headers, buf_str(&b));
    buf_free(&b);
}

/**
 * Network.setBlockedURLs: * in them stands for any text; without one they fit where they are in an
 * address.
 * @param c (DevCall*)
 * @return (void)
 */
static void set_blocked(DevCall* c) {
    enum { BLOCKED_MAX = 1000 };

    const Json* l = json_get(c->p, "urls");
    dev_texts_clear(&c->s->blocked.p, &c->s->blocked.n);
    for (const Json* e = l ? l->child : NULL; e && c->s->blocked.n < BLOCKED_MAX; e = e->next)
        if (e->text.n)
            vec_push(&c->s->blocked, str_dupz(e->text));
}

/**
 * Give the page of a tab a slow line, or its own again.
 * @param c (const DevCall*) Network.emulateNetworkConditions; speeds are in bytes a second
 * @return (void)
 */
void dev_net_pace(const DevCall* c) {
    const NetPace p = {.from  = page_serial(c->t->page),
                       .delay = CLAMP(json_num(c->p, "latency", 0), 0, 60000),
                       .down  = MAX(json_num(c->p, "downloadThroughput", 0), 0) / 1000,
                       .up    = MAX(json_num(c->p, "uploadThroughput", 0), 0) / 1000};
    net_set_pace(browser_net(tab_browser(c->t)), &p);
    c->s->slow = p.delay > 0 || p.down > 0 || p.up > 0;
}

/**
 * Take the slow line away that a session gave its page.
 * @param s (DevSession*)
 * @return (void)
 */
void dev_net_quick(DevSession* s) {
    const Tab* t = s->slow ? dev_tab(s->tab) : NULL;
    s->slow      = false;
    if (t && t->page)
        net_set_pace(browser_net(tab_browser(t)), &(NetPace){.from = page_serial(t->page)});
}

/**
 * Hand on what has come over slow lines and is due.
 * @return (f64) when to call again
 */
f64 dev_net_turn(void) {
    f64 next     = INFINITY;
    DevTabs tabs = {0};
    dev_side->tabs(&tabs);
    for (size_t i = 0; i < tabs.n; i++)
        if (tabs.p[i]->page)
            next = MIN(next, net_pace_turn(browser_net(tab_browser(tabs.p[i]))));
    vec_free(&tabs);
    return next;
}

/**
 * Network.setCacheDisabled: servers are asked whether what is kept is still right.
 * @param c (DevCall*)
 * @return (void)
 */
static void cache_off(DevCall* c) { c->s->fresh = json_true(c->p, "cacheDisabled"); }

typedef struct Goal {
    Url url;
    bool apart;
} Goal;

typedef struct Cookies {
    Buf* out;
    VEC(Goal) urls;
    Str top;
    bool all, all_paths;
    int n;
} Cookies;

/**
 * Tell whether a cookie is sent to an address.
 * @param u (const Url*)
 * @param c (const CookieInfo*)
 * @param all_paths (bool) or to another path of its host
 * @return (bool)
 */
static bool goes_to(const Url* u, const CookieInfo* c, bool all_paths) {
    Str domain =
        c->domain.n && c->domain.p[0] == '.' ? str_sub(c->domain, 1, c->domain.n) : c->domain;
    bool under =
        str_ends(u->host, domain) &&
        (u->host.n == domain.n || (!c->host_only && u->host.p[u->host.n - domain.n - 1] == '.'));
    const bool below =
        str_starts(u->path, c->path) &&
        (u->path.n == c->path.n || str_ends(c->path, S("/")) || u->path.p[c->path.n] == '/');
    return under && (below || all_paths) &&
           (!c->secure || str_eq(u->scheme, S("https")) || host_is_local(u->host));
}

/**
 * Append a Cookie if it was asked for.
 * @param ud (void*) Cookies
 * @param k (const CookieInfo*)
 * @return (void)
 */
static void add_cookie(void* ud, const CookieInfo* k) {
    static const char* const sites[] = {NULL, "None", "Lax", "Strict"};
    static const char* const ways[]  = {"Unset", "NonSecure", "Secure"};
    Cookies* l                       = ud;
    bool wanted                      = l->all;
    for (size_t i = 0; i < l->urls.n; i++)
        wanted |=
            goes_to(&l->urls.p[i].url, k, l->all_paths) && (k->partition.n || !l->urls.p[i].apart);
    if (l->top.n && k->partition.n)
        wanted &= net_key_of_site(k->partition, l->top);
    if (!wanted)
        return;
    Buf domain = {0};
    if (!k->host_only && !str_starts(k->domain, S(".")))
        buf_putc(&domain, '.');
    buf_puts(&domain, k->domain);
    dev_put(l->out,
            "%r{'name':%s,'value':%s,'domain':%s,'path':%s,'expires':%f,'size':%d,"
            "'httpOnly':%b,'secure':%b,'session':%b,'priority':'Medium','sameParty':false,"
            "'sourceScheme':%z,'sourcePort':-1",
            l->n++ ? S(",") : S(""), k->name, k->value, buf_str(&domain), k->path,
            k->persistent ? floor(k->expires / 1000 + 0.01) : -1.0, (int)(k->name.n + k->value.n),
            k->http_only, k->secure, !k->persistent, ways[k->way % 3]);
    if (k->partition.n)
        dev_put(l->out, ",'partitionKey':{'topLevelSite':%s,'hasCrossSiteAncestor':false}",
                k->partition);
    if (k->same_site)
        dev_put(l->out, ",'sameSite':%z", sites[k->same_site & 3]);
    buf_free(&domain);
    buf_putc(l->out, '}');
}

/**
 * Network.getCookies, for some addresses or that of the page.
 * @param c (DevCall*)
 * @return (void)
 */
static void get_cookies(DevCall* c) {
    const Json* l = json_get(c->p, "urls");
    Net* n        = browser_net(tab_browser(c->t));
    Cookies want  = {.out = &c->out, .all_paths = json_true(c->p, "allPaths")};
    Url top       = {0};
    Buf origin    = {0};
    Url u;
    if (url_parse(str_c(c->t->url), NULL, &top)) {
        const Str site = psl_registrable_domain(top.host);
        want.top       = site.n ? site : top.host;
        url_origin(&top, &origin);
    }
    for (const Json* e = l ? l->child : NULL; e; e = e->next)
        if (url_parse(e->text, NULL, &u))
            vec_push(&want.urls, (Goal){u, cookies_frame_refused(n, &u, buf_str(&origin), false)});
    if (!l && url_parse(str_c(c->t->url), NULL, &u))
        vec_push(&want.urls, (Goal){.url = u});
    buf_puts(&c->out, S("{\"cookies\":["));
    cookies_each(n, add_cookie, &want);
    buf_puts(&c->out, S("]}"));
    for (size_t i = 0; i < want.urls.n; i++)
        url_free(&want.urls.p[i].url);
    vec_free(&want.urls);
    url_free(&top);
    buf_free(&origin);
}

/**
 * Storage.getCookies, Network.getAllCookies.
 * @param c (DevCall*)
 * @return (void)
 */
static void all_cookies(DevCall* c) {
    Cookies want = {.out = &c->out, .all = true};
    App* a       = dev_context_of(c);
    Browser* b   = c->t ? tab_browser(c->t) : a ? a->b : NULL;
    if (!b)
        return;
    buf_puts(&c->out, S("{\"cookies\":["));
    cookies_each(browser_net(b), add_cookie, &want);
    buf_puts(&c->out, S("]}"));
}

/**
 * Storage.clearCookies, Network.clearBrowserCookies.
 * @param c (DevCall*)
 * @return (void)
 */
static void clear_cookies(DevCall* c) {
    const App* a = dev_context_of(c);
    if (a)
        net_clear_data(browser_net(c->t ? tab_browser(c->t) : a->b), true, false);
}

/**
 * Network.clearBrowserCache.
 * @param c (DevCall*)
 * @return (void)
 */
static void clear_cache(DevCall* c) {
    const App* a = dev_context_of(c);
    if (a)
        net_clear_data(browser_net(c->t ? tab_browser(c->t) : a->b), false, true);
}

/**
 * Network.getRequestPostData.
 * @param c (DevCall*)
 * @return (void)
 */
static void post_data(DevCall* c) {
    const Asked* a = named(c);
    if (a && a->posted)
        dev_put(&c->out, "{'postData':%z}", a->posted);
    else if (a)
        dev_fail(c, "No post data available for the request");
}

/**
 * Append the attributes of a cookie to its line, but for its path.
 * @param k (const Json*)
 * @param gone (bool) it is to be deleted
 * @param scheme (Str) of the address it is for
 * @param line (Buf*)
 * @return (void)
 */
static void put_attributes(const Json* k, bool gone, Str scheme, Buf* line) {
    const Str domain = json_text(k, "domain");
    const f64 till   = json_num(k, "expires", -1);
    if (str_starts(domain, S(".")))
        buf_printf(line, "; Domain=" STR_FMT, STR_ARG(domain));
    if (json_true(k, "secure") ||
        (json_text(k, "url").n && !json_get(k, "secure") && !gone && str_eq(scheme, S("https"))))
        buf_puts(line, S("; Secure"));
    if (json_true(k, "httpOnly"))
        buf_puts(line, S("; HttpOnly"));
    if (json_text(k, "sameSite").n)
        buf_printf(line, "; SameSite=" STR_FMT, STR_ARG(json_text(k, "sameSite")));
    if (gone)
        buf_puts(line, S("; Max-Age=0"));
    else if (till >= 0)
        buf_printf(line, "; Max-Age=%.0f", MAX(floor(till) - wall_ms() / 1000, 0));
}

/**
 * Store a cookie as a server would.
 * @param c (DevCall*) fails when it is not a valid one
 * @param k (const Json*)
 * @param gone (bool) delete it instead
 * @return (void)
 */
static void store_cookie(DevCall* c, const Json* k, bool gone) {
    const App* a = dev_context_of(c);
    if (!a)
        return;
    Str name = json_text(k, "name"), value = json_text(k, "value"), url = json_text(k, "url"),
        domain = json_text(k, "domain"), path = json_text(k, "path");
    Buf at = {0}, line = {0};
    if (url.n)
        buf_puts(&at, url);
    else if (domain.n)
        buf_printf(&at, "https://" STR_FMT "/",
                   STR_ARG(domain.p[0] == '.' ? str_sub(domain, 1, domain.n) : domain));
    else if (c->t)
        buf_puts(&at, str_c(c->t->url));
    Url u;
    bool ok = url_parse(buf_str(&at), NULL, &u);
    if (ok && !str_starts(u.scheme, S("http")))
        dev_fail(c, "At least one of the url and domain needs to be specified");
    else if (ok && header_value_ok(value) && header_name_ok(name)) {
        buf_printf(&line, STR_FMT "=" STR_FMT "; Path=" STR_FMT, STR_ARG(name), STR_ARG(value),
                   STR_ARG(path.n ? path : S("/")));
        put_attributes(k, gone, u.scheme, &line);
        const Json* apart = json_get(k, "partitionKey");
        const Str top     = apart && apart->type == JSON_OBJECT ? json_text(apart, "topLevelSite")
                                                                : json_text(k, "partitionKey");
        if (top.n)
            buf_puts(&line, S("; Partitioned"));
        Net* n = browser_net(c->t ? tab_browser(c->t) : a->b);
        if (!cookies_tool_set(n, &u, top, buf_str(&line)) && c->s->client->ours)
            dev_fail(c, "The site could not have set this cookie");
    } else
        dev_fail(c, "Invalid cookie fields");
    if (ok)
        url_free(&u);
    buf_free(&at);
    buf_free(&line);
}

/**
 * Network.setCookie.
 * @param c (DevCall*)
 * @return (void)
 */
static void set_cookie(DevCall* c) {
    store_cookie(c, c->p, false);
    buf_puts(&c->out, S("{\"success\":true}"));
}

/**
 * Network.setCookies, Storage.setCookies.
 * @param c (DevCall*)
 * @return (void)
 */
static void set_cookies(DevCall* c) {
    const Json* l = json_get(c->p, "cookies");
    for (const Json* e = l ? l->child : NULL; e; e = e->next)
        store_cookie(c, e, false);
}

/**
 * Network.deleteCookies.
 * @param c (DevCall*)
 * @return (void)
 */
static void delete_cookies(DevCall* c) { store_cookie(c, c->p, true); }

/**
 * Fetch.enable: requests wait until the tool has said what is to become of them.
 * @param c (DevCall*)
 * @return (void)
 */
static void fetch_enable(DevCall* c) {
    const Json* l = json_get(c->p, "patterns");
    for (const Json* e = l ? l->child : NULL; e; e = e->next)
        if (str_eq(json_text(e, "requestStage"), S("Response"))) {
            dev_fail(c, "Requests can be paused before they are sent only");
            return;
        }
    dev_net_leave(c->s);
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        Str p = json_text(e, "urlPattern");
        vec_push(&c->s->intercept, str_dupz(p.n ? p : S("*")));
    }
    if (!l || !l->child)
        vec_push(&c->s->intercept, str_dupz(S("*")));
    c->s->auths = json_true(c->p, "handleAuthRequests");
}

/**
 * Fetch.disable.
 * @param c (DevCall*)
 * @return (void)
 */
static void fetch_disable(DevCall* c) { dev_net_leave(c->s); }

/**
 * Find the request that waits for the decision of a call.
 * @param c (const DevCall*)
 * @return (Asked*) or NULL
 */
static Asked* held_by(const DevCall* c) {
    const Str id = json_text(c->p, "requestId");
    for (size_t i = 0; i < asked.n; i++) {
        char name[32];
        snprintf(name, sizeof name, "i%.0f", (f64)asked.p[i].id);
        if (asked.p[i].held && asked.p[i].session == c->s->serial && str_eq(id, str_c(name)))
            return &asked.p[i];
    }
    return NULL;
}

/**
 * Send a request on as a tool has decided.
 * @param c (DevCall*) fails when it does not wait
 * @param q (NetTap*) its lists are taken
 * @param fill (const NetFill*) or NULL
 * @return (void)
 */
static void decide(DevCall* c, NetTap* q, const NetFill* fill) {
    Asked* a = held_by(c);
    if (a) {
        const u64 id = a->id;
        a->held = a->auth = false;
        if (net_tap_go(browser_net(tab_browser(c->t)), id, q, fill))
            return;
    }
    dev_fail(c, "Invalid InterceptionId.");
}

/**
 * Have a request sent with the headers that a tool lists, and without those it left out.
 * @param c (const DevCall*)
 * @param list (const Json*) or NULL
 * @param q (NetTap*)
 * @return (void)
 */
static void change_headers(const DevCall* c, const Json* list, NetTap* q) {
    const Asked* a = held_by(c);
    if (!list || !a)
        return;
    Headers known = {0};
    Url u;
    if (url_parse(str_c(a->url), NULL, &u)) {
        const NetTap as = {.mode = a->document ? MODE_NAVIGATE : MODE_CORS, .url = &u};
        known_headers(a, &as, &known);
        url_free(&u);
    }
    headers_add(&known, S("Referer"), S(""));
    for (size_t i = 0; i < known.n; i++) {
        bool kept = str_ieq(known.p[i].name, S("Accept"));
        for (const Json* e = list->child; e && !kept; e = e->next)
            kept = str_ieq(json_text(e, "name"), known.p[i].name);
        if (!kept)
            header_edit(&q->send, HEADER_REMOVE, known.p[i].name, S(""));
    }
    for (const Json* e = list->child; e; e = e->next)
        if (!str_ieq(json_text(e, "name"), S("Cookie")))
            header_edit(&q->send, HEADER_SET, json_text(e, "name"), json_text(e, "value"));
    headers_free(&known);
}

/**
 * Fetch.continueRequest, to another address or with other headers if the tool wants that.
 * @param c (DevCall*)
 * @return (void)
 */
static void go_on(DevCall* c) {
    NetTap q      = {.stage = TAP_SEND};
    const Json* h = json_get(c->p, "headers");
    Buf body      = {0};
    q.other       = json_text(c->p, "method");
    q.posts       = json_get(c->p, "postData") != NULL;
    if (q.posts && !base64_decode_forgiving(json_text(c->p, "postData"), &body)) {
        dev_fail(c, "The body is not base64");
        buf_free(&body);
        return;
    }
    q.body = buf_str(&body);
    buf_puts(&q.to, json_text(c->p, "url"));
    change_headers(c, h, &q);
    Asked* a = held_by(c);
    if (a)
        stop_offline(a, &q);
    decide(c, &q, NULL);
    buf_free(&body);
}

/**
 * Fetch.continueWithAuth.
 * @param c (DevCall*)
 * @return (void)
 */
static void with_auth(DevCall* c) {
    const Json* r = json_get(c->p, "authChallengeResponse");
    NetTap q      = {.stage = TAP_ANSWER};
    Buf b = {0}, coded = {0};
    if (str_eq(json_text(r, "response"), S("ProvideCredentials"))) {
        buf_printf(&b, STR_FMT ":" STR_FMT, STR_ARG(json_text(r, "username")),
                   STR_ARG(json_text(r, "password")));
        buf_puts(&coded, S("Basic "));
        base64_put(buf_str(&b), &coded);
        Asked* a = held_by(c);
        if (a && a->auth && a->proxy)
            net_proxy_login(browser_net(tab_browser(c->t)), str_c(a->proxy),
                            json_text(r, "username"), json_text(r, "password"));
        if (a && a->auth)
            set_z(&a->logs, a->proxy ? S("") : buf_str(&coded));
        q.again = true;
    }
    decide(c, &q, NULL);
    buf_free(&b);
    buf_free(&coded);
}

/**
 * Fetch.failRequest.
 * @param c (DevCall*)
 * @return (void)
 */
static void fail_request(DevCall* c) {
    static const struct {
        const char *reason, *error;
    } all[] = {{"Aborted", "net::ERR_ABORTED"},
               {"TimedOut", "net::ERR_TIMED_OUT"},
               {"AccessDenied", "net::ERR_ACCESS_DENIED"},
               {"ConnectionClosed", "net::ERR_CONNECTION_CLOSED"},
               {"ConnectionReset", "net::ERR_CONNECTION_RESET"},
               {"ConnectionRefused", "net::ERR_CONNECTION_REFUSED"},
               {"ConnectionAborted", "net::ERR_CONNECTION_ABORTED"},
               {"ConnectionFailed", "net::ERR_CONNECTION_FAILED"},
               {"NameNotResolved", "net::ERR_NAME_NOT_RESOLVED"},
               {"InternetDisconnected", "net::ERR_INTERNET_DISCONNECTED"},
               {"AddressUnreachable", "net::ERR_ADDRESS_UNREACHABLE"},
               {"BlockedByClient", "net::ERR_BLOCKED_BY_CLIENT"},
               {"BlockedByResponse", "net::ERR_BLOCKED_BY_RESPONSE"}};

    NetTap q = {.stage = TAP_SEND, .cancel = true};
    Asked* a = held_by(c);
    if (a)
        a->why = "net::ERR_FAILED";
    for (size_t i = 0; a && i < ARRAY_LEN(all); i++)
        if (str_eq(json_text(c->p, "errorReason"), str_c(all[i].reason)))
            a->why = all[i].error;
    decide(c, &q, NULL);
}

/**
 * Fetch.fulfillRequest: the tool answers in place of the server.
 * @param c (DevCall*)
 * @return (void)
 */
static void fulfill(DevCall* c) {
    Headers h     = {0};
    Buf body      = {0};
    NetTap q      = {.stage = TAP_SEND};
    int status    = (int)json_num(c->p, "responseCode", 200);
    const Json* l = json_get(c->p, "responseHeaders");
    for (const Json* e = l ? l->child : NULL; e; e = e->next)
        if (header_name_ok(json_text(e, "name")) && header_value_ok(json_text(e, "value")))
            headers_add(&h, json_text(e, "name"), json_text(e, "value"));
    if (status < 200 || status > 599)
        dev_fail(c, "Invalid http status code");
    else if (!header_value_ok(json_text(c->p, "responsePhrase")))
        dev_fail(c, "Invalid http status phrase");
    else if (!base64_decode_forgiving(json_text(c->p, "body"), &body))
        dev_fail(c, "The body is not base64");
    else
        decide(c, &q,
               &(NetFill){.status  = status,
                          .reason  = json_text(c->p, "responsePhrase"),
                          .headers = &h,
                          .body    = buf_str(&body)});
    headers_free(&h);
    buf_free(&body);
}

/**
 * Do nothing, for what is off anyway.
 * @param c (DevCall*)
 * @return (void)
 */
static void nothing(DevCall* c) { UNUSED(c); }

const DevMethod dev_net_methods[] = {{"Network.enable", enable},
                                     {"Network.disable", disable},
                                     {"Network.getResponseBody", response_body},
                                     {"Page.getResourceContent", resource},
                                     {"Network.setExtraHTTPHeaders", extra_headers},
                                     {"Network.setCacheDisabled", cache_off},
                                     {"Network.setBlockedURLs", set_blocked},
                                     {"Network.getCookies", get_cookies},
                                     {"Network.getAllCookies", all_cookies},
                                     {"Network.setCookie", set_cookie},
                                     {"Network.setCookies", set_cookies},
                                     {"Network.deleteCookies", delete_cookies},
                                     {"Network.setAttachDebugStack", nothing},
                                     {"Fetch.enable", fetch_enable},
                                     {"Fetch.disable", fetch_disable},
                                     {"Fetch.continueRequest", go_on},
                                     {"Fetch.continueWithAuth", with_auth},
                                     {"Fetch.failRequest", fail_request},
                                     {"Fetch.fulfillRequest", fulfill},
                                     {"Storage.clearCookies", clear_cookies},
                                     {"Network.clearBrowserCookies", clear_cookies},
                                     {"Network.clearBrowserCache", clear_cache},
                                     {"Network.getRequestPostData", post_data},
                                     {"Storage.getCookies", all_cookies},
                                     {"Storage.setCookies", set_cookies},
                                     {0}};
