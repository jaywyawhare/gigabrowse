#include "http.h"

enum { TYPE_HTTPS = 65, FLAG_ANSWER = 0x8000, CODE_MASK = 15 };

enum { KEY_MANDATORY, KEY_ALPN, KEY_NO_DEFAULT_ALPN, KEY_PORT, KEY_IPV4, KEY_ECH, KEY_IPV6 };

/**
 * Take a 16-bit number off the front of s; false when there is none.
 * @param s (Str*)
 * @param v (u32*)
 * @return (bool)
 */
static bool take16(Str* s, u32* v) {
    if (s->n < 2)
        return false;
    *v = (u32)(u8)s->p[0] << 8 | (u8)s->p[1];
    *s = str_sub(*s, 2, s->n);
    return true;
}

/**
 * Take n bytes off the front of s; false when there are fewer.
 * @param s (Str*)
 * @param n (size_t)
 * @param out (Str*)
 * @return (bool)
 */
static bool take(Str* s, size_t n, Str* out) {
    if (s->n < n)
        return false;
    *out = str_sub(*s, 0, n);
    *s   = str_sub(*s, n, s->n);
    return true;
}

/**
 * Take the target name of a record.
 * @param s (Str*)
 * @param name (char*) HTTPS_NAME_MAX + 1 bytes; empty for ".", which stands for the owner
 * @return (bool) false when it is malformed or no host name
 */
static bool take_target(Str* s, char* name) {
    size_t n = 0;
    Str label;
    for (;;) {
        if (!take(s, 1, &label))
            return false;
        size_t len = (u8)label.p[0];
        if (!len)
            break;
        if (len > 63 || n + len + 1 > HTTPS_NAME_MAX || !take(s, len, &label))
            return false;
        for (size_t i = 0; i < len; i++)
            if (!ch_alpha(label.p[i]) && !ch_digit(label.p[i]) && label.p[i] != '-' &&
                label.p[i] != '_')
                return false;
        if (n)
            name[n++] = '.';
        memcpy(name + n, label.p, len);
        n += len;
    }
    name[n] = 0;
    return true;
}

/**
 * Tell whether we know every key a record says one has to know.
 * @param keys (Str)
 * @return (bool)
 */
static bool knows_all(Str keys) {
    u32 key;
    while (take16(&keys, &key))
        if (key > KEY_IPV6)
            return false;
    return !keys.n;
}

/**
 * Tell whether a list of protocols has one that we speak.
 * @param list (Str) names with their length in front
 * @param h3 (bool*) set when HTTP/3 is among them
 * @return (bool) for one over TCP or HTTP/3
 */
static bool speaks_one(Str list, bool* h3) {
    Str len, name;
    bool any = false;
    while (take(&list, 1, &len) && take(&list, (u8)len.p[0], &name)) {
        *h3 |= str_eq(name, S("h3"));
        any |= *h3 || str_eq(name, S("h2")) || str_eq(name, S("http/1.1"));
    }
    return any;
}

/**
 * Read an HTTPS record (RFC 9460): an alias, or the keys, port, HTTP/3 and name of an endpoint.
 * @param rr (Str) its data; borrowed by out
 * @param port (int) of the origin
 * @param out (HttpsRecord*) priority 0 is an alias to target
 * @return (bool) false when it gives nothing, is of no use for us or malformed
 */
bool https_rr_read(Str rr, int port, HttpsRecord* out) {
    bool no_default = false, alpn = false;
    u32 key, len, number;
    i64 last  = -1;
    out->ech  = (Str){0};
    out->h3   = false;
    out->port = 0;
    if (!take16(&rr, &out->priority) || !take_target(&rr, out->target))
        return false;
    if (!out->priority)
        return out->target[0] != 0;
    while (rr.n) {
        Str v;
        if (!take16(&rr, &key) || !take16(&rr, &len) || !take(&rr, len, &v) || (i64)key <= last)
            return false;
        last = key;
        if (key == KEY_MANDATORY && !knows_all(v))
            return false;
        if (key == KEY_ALPN)
            alpn = speaks_one(v, &out->h3);
        if (key == KEY_NO_DEFAULT_ALPN)
            no_default = true;
        if (key == KEY_PORT) {
            if (v.n != 2 || !take16(&v, &number))
                return false;
            if (!number || ((int)number != port && port_blocked(&(Url){.port = (int)number})))
                return false;
            out->port = (int)number == port ? 0 : (int)number;
        }
        if (key == KEY_ECH)
            out->ech = v;
    }
    return (out->ech.n || out->h3) && (alpn || !no_default);
}

/**
 * Begin to choose among the HTTPS records of an origin: at _port._https.host for other ports than
 * 443.
 * @param p (HttpsPick*) zeroed or freed of its keys
 * @param host (Str)
 * @param port (int)
 * @return (void)
 */
void https_pick_begin(HttpsPick* p, Str host, int port) {
    *p = (HttpsPick){.port = port};
    if (port == 443)
        snprintf(p->name, sizeof p->name, STR_FMT, STR_ARG(host));
    else
        snprintf(p->name, sizeof p->name, "_%d._https." STR_FMT, port, STR_ARG(host));
}

/**
 * Take in a record of the name asked for: the best one with keys counts.
 * @param p (HttpsPick*)
 * @param rr (Str)
 * @return (void)
 */
void https_pick_add(HttpsPick* p, Str rr) {
    HttpsRecord r;
    if (!https_rr_read(rr, p->port, &r))
        return;
    if (!r.priority) {
        memcpy(p->alias, r.target, sizeof p->alias);
        return;
    }
    bool same = p->got && p->to == r.port && str_ieq(str_c(p->target), str_c(r.target));
    bool better =
        !p->got || (r.ech.n && !p->ech.n) || (!r.ech.n == !p->ech.n && r.priority < p->priority);
    if (!better) {
        p->h3 |= same && r.h3;
        return;
    }
    p->h3       = (same && p->h3) || r.h3;
    p->got      = true;
    p->to       = r.port;
    p->priority = r.priority;
    memcpy(p->target, r.target, sizeof p->target);
    p->ech.n = 0;
    buf_puts(&p->ech, r.ech);
}

/**
 * Go on to the name that an alias gives, whose records then count alone.
 * @param p (HttpsPick*)
 * @return (bool) true: ask for the records of p->name
 */
bool https_pick_follow(HttpsPick* p) {
    if (!p->alias[0])
        return false;
    p->got = p->h3 = false;
    p->to          = 0;
    p->ech.n       = 0;
    p->target[0]   = 0;
    if (p->hops >= HTTPS_HOPS)
        return false;
    p->hops++;
    memcpy(p->name, p->alias, sizeof p->alias);
    p->alias[0] = 0;
    return true;
}

/**
 * Tell whether the chosen endpoint has another name or port than the origin.
 * @param p (const HttpsPick*) after the last https_pick_follow
 * @param host (Str) of the origin
 * @param out (char*) HTTPS_NAME_MAX + 1 bytes: that name
 * @return (bool)
 */
bool https_pick_elsewhere(const HttpsPick* p, Str host, char* out) {
    const char* at = p->target[0] ? p->target : p->hops ? p->name : "";
    if (!p->got || p->alias[0] || (!p->to && (!at[0] || str_ieq(str_c(at), host))))
        return false;
    snprintf(out, HTTPS_NAME_MAX + 1, STR_FMT, STR_ARG(at[0] ? str_c(at) : host));
    return true;
}

/**
 * Take a name off a DNS message without reading it.
 * @param s (Str*)
 * @return (bool)
 */
static bool skip_name(Str* s) {
    Str b;
    while (take(s, 1, &b)) {
        u8 len = (u8)b.p[0];
        if (!len)
            return true;
        if (len >= 0xc0)
            return take(s, 1, &b);
        if (len > 63 || !take(s, len, &b))
            return false;
    }
    return false;
}

/**
 * Hand over the data of each record of one type in the answer of a name server.
 * @param msg (Str)
 * @param want (u32) the type
 * @param code (u32*) 0, or why there is nothing: 3 when there is no such name
 * @param ttl (u32*) lowered to the shortest time that a record holds, in seconds
 * @param got (HttpsRrFn)
 * @param ud (void*)
 * @return (bool) false when it is no answer or malformed; what came before was handed over
 */
bool dns_message(Str msg, u32 want, u32* code, u32* ttl, HttpsRrFn got, void* ud) {
    Str head, rest = msg;
    u32 id, flags, questions, answers, type, class, high, low, n;
    if (!take16(&rest, &id) || !take16(&rest, &flags) || !take16(&rest, &questions) ||
        !take16(&rest, &answers) || !take(&rest, 4, &head) || !(flags & FLAG_ANSWER))
        return false;
    *code = flags & CODE_MASK;
    while (questions--)
        if (!skip_name(&rest) || !take(&rest, 4, &head))
            return false;
    while (answers--) {
        Str data;
        if (!skip_name(&rest) || !take16(&rest, &type) || !take16(&rest, &class) ||
            !take16(&rest, &high) || !take16(&rest, &low) || !take16(&rest, &n) ||
            !take(&rest, n, &data))
            return false;
        if (class != 1)
            continue;
        *ttl = MIN(*ttl, high << 16 | low);
        if (type == want)
            got(ud, data);
    }
    return true;
}

/**
 * Hand over the data of each HTTPS record in the answer of a name server.
 * @param msg (Str)
 * @param got (HttpsRrFn)
 * @param ud (void*)
 * @return (void)
 */
void https_rr_message(Str msg, HttpsRrFn got, void* ud) {
    u32 code, ttl = UINT32_MAX;
    dns_message(msg, TYPE_HTTPS, &code, &ttl, got, ud);
}
