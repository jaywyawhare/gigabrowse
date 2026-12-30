#include "quic.h"

#define DAY_MS 86400e3
#define OFF_MS 300e3
#define OFF_MOST_MS 1800e3
#define OFF_DNS_MS 3000.0

enum { MAX_FAILS = 8, PORT_HTTPS = 443, PORT_FREE = 1024 };

/**
 * Take the next thing off a list: a name, or a text in quotes, without them.
 * @param s (Str*)
 * @param stops (const char*) what may stand behind it
 * @return (Str)
 */
static Str next_token(Str* s, const char* stops) {
    *s = http_trim(*s);
    if (s->n && s->p[0] == '"') {
        ptrdiff_t end = str_find(str_sub(*s, 1, s->n), S("\""));
        size_t n      = end < 0 ? s->n - 1 : (size_t)end;
        Str v         = str_sub(*s, 1, 1 + n);
        *s            = http_trim(str_sub(*s, MIN(n + 2, s->n), s->n));
        return v;
    }
    size_t n = 0;
    while (n < s->n && !strchr(stops, s->p[n]))
        n++;
    Str v = http_trim(str_sub(*s, 0, n));
    *s    = str_sub(*s, n, s->n);
    return v;
}

/**
 * Read a number in decimal digits.
 * @param s (Str)
 * @param out (f64*)
 * @return (bool)
 */
static bool digits(Str s, f64* out) {
    *out = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (!ch_digit(s.p[i]))
            return false;
        *out = *out * 10 + (s.p[i] - '0');
    }
    return s.n > 0;
}

/**
 * Take a sign off the front of s if it is there.
 * @param s (Str*)
 * @param c (char)
 * @return (bool)
 */
static bool sign(Str* s, char c) {
    *s = http_trim(*s);
    if (!s->n || s->p[0] != c)
        return false;
    *s = str_sub(*s, 1, s->n);
    return true;
}

/**
 * Read an Alt-Svc header.
 * @param v (Str)
 * @param host (Str) of the server
 * @param port (int*)
 * @param age_ms (f64*) how long it holds; 0 takes back what was said before
 * @return (bool) false when it says nothing about HTTP/3
 */
bool alt_parse(Str v, Str host, int* port, f64* age_ms) {
    v = http_trim(v);
    if (str_eq(v, S("clear"))) {
        *age_ms = 0;
        return true;
    }
    while (v.n) {
        Str name = next_token(&v, "=,;"), where = {0};
        f64 number, age                         = DAY_MS;
        if (sign(&v, '='))
            where = next_token(&v, ",;");
        while (sign(&v, ';')) {
            Str key = next_token(&v, "=,;");
            Str val = sign(&v, '=') ? next_token(&v, ",;") : (Str){0};
            if (str_ieq(key, S("ma")) && digits(val, &number))
                age = MIN(number * 1000, DAY_MS);
        }
        size_t colon = where.n;
        while (colon && where.p[colon - 1] != ':')
            colon--;
        if (colon && str_eq(name, S("h3")) && digits(str_sub(where, colon, where.n), &number) &&
            number >= 1 && number <= 65535 &&
            (colon == 1 || str_ieq(str_sub(where, 0, colon - 1), host))) {
            *port   = (int)number;
            *age_ms = age;
            return true;
        }
        if (!sign(&v, ','))
            return false;
    }
    return false;
}

/**
 * Note what a server says about HTTP/3 in the head of an answer.
 * @param c (Conn*)
 * @param h (const Headers*)
 * @return (void)
 */
void alt_learn(Conn* c, const Headers* h) {
    Group* g = c->g;
    int port = 0;
    f64 age  = 0;
    if (!c->tls || g->ws)
        return;
    for (size_t i = 0; i < h->n; i++) {
        if (!str_ieq(h->p[i].name, S("alt-svc")) || !alt_parse(h->p[i].value, g->host, &port, &age))
            continue;
        if (age && ((port != g->port && port != PORT_HTTPS && port < PORT_FREE) ||
                    port_blocked(&(Url){.port = port})))
            return;
        g->h3_until = age ? now_ms() + age : 0;
        g->h3_port  = port;
        return;
    }
}

/**
 * Tell whether a server is to be asked over HTTP/3, as far as we know.
 * @param n (Net*)
 * @param g (Group*)
 * @return (bool)
 */
bool alt_wanted(Net* n, Group* g) {
    f64 now = now_ms();
    if (!g->tls || g->ws || g->proxy || now < g->h3_off_until)
        return false;
    if (now < g->h3_until)
        return true;
    if (g->port != PORT_HTTPS || !dns_h3(n, g))
        return false;
    g->h3_port = g->port;
    return true;
}

/**
 * Note that HTTP/3 works with a server, and in this network.
 * @param n (Net*)
 * @param g (Group*)
 * @return (void)
 */
void alt_worked(Net* n, Group* g) {
    n->h3_silent    = 0;
    g->h3_fails     = 0;
    g->h3_off_until = 0;
}

/**
 * Leave a server alone with HTTP/3 for a while, for longer each time: some networks let no such
 * packets through.
 * @param g (Group*)
 * @param tried (bool) false when it did not even come to a packet
 * @return (void)
 */
void alt_failed(Group* g, bool tried) {
    f64 off = OFF_DNS_MS;
    if (tried) {
        off         = MIN(OFF_MS * (1 << g->h3_fails), OFF_MOST_MS);
        g->h3_fails = MIN(g->h3_fails + 1, MAX_FAILS);
    }
    g->h3_off_until = now_ms() + off;
}

/**
 * Forget all of it.
 * @param g (Group*)
 * @return (void)
 */
void alt_forget(Group* g) {
    g->h3_until = g->h3_off_until = 0;
    g->h3_fails                   = 0;
    g->h3_limits                  = (QuicLimits){0};
    g->alt_off_until              = 0;
    g->ech_retried                = false;
}
