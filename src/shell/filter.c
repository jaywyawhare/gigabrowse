#include "filter_int.h"
#include "net.h"
#include <limits.h>

enum { URL_MAX = 8192, HITS_MAX = 64 };

#define REGEX_MS 20.

#define C_WORD 1
#define C_NAME 2
static const u8 g_class[256] = {['0' ... '9'] = C_WORD | C_NAME,
                                ['a' ... 'z'] = C_WORD | C_NAME,
                                ['A' ... 'Z'] = C_WORD | C_NAME,
                                ['%']         = C_WORD | C_NAME,
                                ['_']         = C_NAME,
                                ['-']         = C_NAME,
                                ['.']         = C_NAME};

/**
 * Tell whether c is of a character class.
 * @param c (char)
 * @param cls (u8)
 * @return (bool)
 */
static inline bool is(char c, u8 cls) { return g_class[(u8)c] & cls; }

#define HASH0 2166136261u
#define HASH_HOST 40503u

/**
 * Add one character to a hash.
 * @param h (u32)
 * @param c (char)
 * @return (u32)
 */
static inline u32 mix(u32 h, char c) { return (h ^ (u8)c) * 16777619u; }

/**
 * Finish a hash so that all its bits depend on all characters; never one of the small values that
 * have a meaning of their own.
 * @param h (u32)
 * @return (u32)
 */
static inline u32 finish(u32 h) {
    h ^= h >> 15;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    return h < HOST_FIRST ? h + HOST_FIRST : h;
}

/**
 * Hash a host name from its end, ignoring case, so that the hashes of all its parents come along.
 * @param host (Str)
 * @return (u32)
 */
u32 filter_host_hash(Str host) {
    u32 h = HASH_HOST;
    for (size_t i = host.n; i-- > 0;)
        h = mix(h, (char)ch_lower(host.p[i]));
    return finish(h);
}

/**
 * Collect the hashes of a host and its parents, the shortest name first.
 * @param host (Str)
 * @param h (u32) state to begin with
 * @param out (u32*) room for LABELS
 * @return (int) how many
 */
static int host_hashes(Str host, u32 h, u32* out) {
    int n = 0;
    for (size_t i = host.n; i-- > 0 && n < LABELS;) {
        if (host.p[i] == '.')
            out[n++] = finish(h);
        h = mix(h, (char)ch_lower(host.p[i]));
        if (!i && n < LABELS)
            out[n++] = finish(h);
    }
    return n;
}

/**
 * Return the host of a URL that is serialized already.
 * @param url (Str)
 * @return (Str) borrowed; empty when there is none
 */
static Str host_in(Str url) {
    ptrdiff_t at = str_find(str_sub(url, 0, 24), S("://"));
    if (at < 0)
        return (Str){0};
    size_t a = (size_t)at + 3, b = a;
    while (b < url.n && url.p[b] != '/' && url.p[b] != '?' && url.p[b] != '#') {
        if (url.p[b] == '@')
            a = b + 1;
        b++;
    }
    size_t e = a;
    while (e < b && (url.p[e] != ':' || url.p[a] == '['))
        e++;
    return str_sub(url, a, e);
}

/**
 * Regexp interrupt: stop when the time is over.
 * @param end (void*) const f64*
 * @return (bool)
 */
static bool too_long(void* end) { return now_ms() > *(const f64*)end; }

/**
 * Tell whether a regular expression occurs in a text.
 * @param r (FilterRegex*)
 * @param text (Str)
 * @return (bool)
 */
bool filter_regex_matches(FilterRegex* r, Str text) {
    f64 end = now_ms() + REGEX_MS;
    i32 few[32], *caps = few;
    const size_t need = (size_t)re_ngroups(r->re) * 2;
    if (r->slow)
        return false;
    if (need > ARRAY_LEN(few))
        caps = xreallocarray(NULL, need, sizeof *caps);
    const int hit = re_exec(r->re, text.p, 1, text.n, 0, caps, too_long, &end);
    r->slow       = hit < 0;
    if (caps != few)
        free(caps);
    return hit > 0;
}

/**
 * Tell whether a character of a regular expression stands for itself and is not part of a word.
 * @param s (Str)
 * @param at (size_t*) goes on behind it when it is
 * @return (bool)
 */
static bool regex_border(Str s, size_t* at) {
    size_t i = *at;
    if (i < s.n && s.p[i] == '\\')
        i++;
    else if (i < s.n && strchr("^$.|?*+()[]{}", s.p[i]))
        return false;
    if (i >= s.n || (u8)s.p[i] >= 0x80 || is(s.p[i], C_WORD) || ch_alpha(s.p[i]))
        return false;
    if (i + 1 < s.n && strchr("?*{", s.p[i + 1]))
        return false;
    *at = i + 1;
    return true;
}

/**
 * Find a word that stands alone in every address that a regular expression matches.
 * @param p (Str)
 * @return (Str) the longest; empty when there is none that is easy to see
 */
Str filter_regex_word(Str p) {
    Str best = {0};
    int deep = 0;
    bool set = false, edge = false;
    for (size_t i = 0; i < p.n;) {
        const char c = p.p[i];
        size_t next  = i;
        if (!set && !deep && regex_border(p, &next)) {
            edge = true;
            i    = next;
            continue;
        }
        if (!set && !deep && (is(c, C_WORD) || ch_alpha(c))) {
            while (next < p.n && (is(p.p[next], C_WORD) || ch_alpha(p.p[next])))
                next++;
            size_t after = next;
            if (edge && next - i > best.n && regex_border(p, &after))
                best = str_sub(p, i, next);
            i    = next;
            edge = false;
            continue;
        }
        if (c == '|' && !deep && !set)
            return (Str){0};
        edge = c == '^' && !i;
        i += c == '\\' ? 2 : 1;
        if (c == '[')
            set = true;
        else if (c == ']')
            set = false;
        else if (!set)
            deep += (c == '(') - (c == ')');
    }
    return best;
}

/**
 * Return the text of a network rule.
 * @param f (const Filters*)
 * @param r (const NetRule*)
 * @return (Str)
 */
static Str pattern_of(const Filters* f, const NetRule* r) {
    return str_n(f->pool.p + r->pat, r->len);
}

/**
 * Find the next word of a pattern that is a whole word in every address it matches.
 * @param p (Str)
 * @param flags (u8)
 * @param i (size_t*) where to go on
 * @param out (Str*)
 * @return (bool)
 */
static bool next_word(Str p, u8 flags, size_t* i, Str* out) {
    while (*i < p.n) {
        size_t a = *i, b = a;
        while (b < p.n && is(p.p[b], C_WORD))
            b++;
        *i         = b + 1;
        bool left  = a ? p.p[a - 1] != '*' : flags & (R_HOST | R_START);
        bool right = b < p.n ? p.p[b] != '*' : flags & R_END;
        if (b > a && left && right) {
            *out = str_sub(p, a, b);
            return true;
        }
    }
    return false;
}

/**
 * Hash a word of an address.
 * @param s (Str)
 * @return (u32)
 */
static u32 word_hash(Str s) {
    u32 h = HASH0;
    for (size_t i = 0; i < s.n; i++)
        h = mix(h, (char)ch_lower(s.p[i]));
    return finish(h);
}

/**
 * Return the host that a rule names in full, empty when it does not.
 * @param p (Str)
 * @param flags (u8)
 * @return (Str)
 */
static Str rule_host(Str p, u8 flags) {
    size_t n = 0;
    while (n < p.n && (is(p.p[n], C_NAME) && p.p[n] != '%'))
        n++;
    bool ends = n < p.n ? p.p[n] == '^' || p.p[n] == '/' || p.p[n] == ':' : flags & R_END;
    return (flags & R_HOST) && ends && n ? str_sub(p, 0, n) : (Str){0};
}

#define WORD_SLOTS 65536u

#define FOR_PAGE 0x9e3779b9u

/**
 * Return the key of a rule that names no host and no word: that of the page it is for when there
 * is only one, else HOST_COMMON, which every request has to look at.
 * @param f (const Filters*)
 * @param r (const NetRule*)
 * @return (u32)
 */
static u32 page_key(const Filters* f, const NetRule* r) {
    const u32* list = f->doms.p + r->dom;
    return list[0] == 1 && !(list[1] & 1) ? finish(list[1] ^ FOR_PAGE) : HOST_COMMON;
}

/**
 * Give each rule the key of its bucket: its host, else its rarest word, else its page.
 * @param f (const Filters*)
 * @param v (NetRule*)
 * @param n (size_t)
 * @param seen (const u32*) how often words occur, by hash
 * @return (void)
 */
static void keys_set(const Filters* f, NetRule* v, size_t n, const u32* seen) {
    for (NetRule* r = v; r < v + n; r++) {
        Str p = pattern_of(f, r), h, w;
        if (r->flags & R_REGEX) {
            w      = filter_regex_word(p);
            r->key = w.n ? word_hash(w) : page_key(f, r);
            continue;
        }
        h = rule_host(p, r->flags);
        if (h.n) {
            r->key = filter_host_hash(h);
            continue;
        }
        u32 best = UINT32_MAX;
        r->key   = page_key(f, r);
        for (size_t i = 0; next_word(p, r->flags, &i, &w);) {
            u32 k = word_hash(w), c = seen[k % WORD_SLOTS];
            if (c < best) {
                best   = c;
                r->key = k;
            }
        }
    }
}

/**
 * Count the words of the rules, and of addresses in general.
 * @param f (const Filters*)
 * @return (u32*) for keys_set
 */
static u32* words_count(const Filters* f) {
    static const Str common[] = {S("https"), S("http"), S("com"), S("www"), S("js"),   S("net"),
                                 S("org"),   S("html"), S("php"), S("jpg"), S("png"),  S("gif"),
                                 S("css"),   S("ws"),   S("wss"), S("co"),  S("webp"), S("cdn")};
    u32* seen                 = xcalloc(WORD_SLOTS, sizeof *seen);
    Str w;
    for (size_t k = 0; k < f->rules.n; k++) {
        const NetRule* r = &f->rules.p[k];
        Str p            = pattern_of(f, r);
        if (!(r->flags & R_REGEX) && !rule_host(p, r->flags).n)
            for (size_t i = 0; next_word(p, r->flags, &i, &w);)
                seen[word_hash(w) % WORD_SLOTS]++;
    }
    for (size_t i = 0; i < ARRAY_LEN(common); i++)
        seen[word_hash(common[i]) % WORD_SLOTS] += 1u << 30;
    return seen;
}

/**
 * Return the value of the option that makes a rule more than a refusal.
 * @param f (const Filters*)
 * @param m (const NetMore*)
 * @return (Str)
 */
static Str value_of(const Filters* f, const NetMore* m) { return str_c(f->pool.p + m->value); }

/**
 * Tell whether two lists of domains are the same.
 * @param f (const Filters*)
 * @param a (u32) index
 * @param b (u32)
 * @return (bool)
 */
static bool same_list(const Filters* f, u32 a, u32 b) {
    const u32 *x = f->doms.p + a, *y = f->doms.p + b;
    return *x == *y && !memcmp(x, y, (*x + 1) * sizeof *x);
}

/**
 * Tell whether two rules say the same about the same requests.
 * @param f (const Filters*)
 * @param a (const NetRule*)
 * @param b (const NetRule*)
 * @return (bool)
 */
static bool same_rule(const Filters* f, const NetRule* a, const NetRule* b) {
    const NetMore *m = &f->more.p[a->more], *o = &f->more.p[b->more];
    return a->key == b->key && a->flags == b->flags && a->types == b->types && a->kind == b->kind &&
           str_eq(pattern_of(f, a), pattern_of(f, b)) && same_list(f, a->dom, b->dom) &&
           same_list(f, m->to, o->to) && same_list(f, m->deny, o->deny) &&
           str_eq(value_of(f, m), value_of(f, o));
}

/**
 * Put the rules into buckets by key.
 * @param f (Filters*)
 * @return (void)
 */
static void rules_index(Filters* f) {
    u32* seen = words_count(f);
    keys_set(f, f->rules.p, f->rules.n, seen);
    keys_set(f, f->bad.p, f->bad.n, seen);
    free(seen);
    u32 n = 16;
    while (n < f->rules.n)
        n *= 2;
    f->mask         = n - 1;
    f->heads        = xcalloc(n + 2, sizeof *f->heads);
    NetRule* sorted = xreallocarray(NULL, f->rules.n + 1, sizeof *sorted);
    for (size_t i = 0; i < f->rules.n; i++)
        f->heads[(f->rules.p[i].key & f->mask) + 2]++;
    for (u32 b = 2; b < n + 2; b++)
        f->heads[b] += f->heads[b - 1];
    for (size_t i = 0; i < f->rules.n; i++)
        sorted[f->heads[(f->rules.p[i].key & f->mask) + 1]++] = f->rules.p[i];
    free(f->rules.p);
    f->rules.p   = sorted;
    f->rules.cap = f->rules.n + 1;
    for (size_t i = 0; i < f->bad.n; i++) {
        const NetRule* b = &f->bad.p[i];
        for (u32 k = f->heads[b->key & f->mask]; k < f->heads[(b->key & f->mask) + 1]; k++)
            if (same_rule(f, b, &f->rules.p[k]))
                f->rules.p[k].types = 0;
    }
    vec_free(&f->bad);
}

/**
 * Finish a set of rules: from here on it can be asked.
 * @param f (Filters*)
 * @return (void)
 */
void filters_build(Filters* f) {
    rules_index(f);
    filter_hide_build(f);
#define FIT(v) ((v)->p = xreallocarray((v)->p, (v)->cap = (v)->n + 1, sizeof *(v)->p))
    FIT(&f->pool);
    FIT(&f->doms);
    FIT(&f->hide);
#undef FIT
}

/**
 * Return the memory that a set of rules takes.
 * @param f (const Filters*)
 * @return (size_t)
 */
size_t filters_bytes(const Filters* f) {
    return sizeof *f + f->pool.cap + f->doms.cap * sizeof(u32) + f->rules.cap * sizeof(NetRule) +
           f->more.cap * sizeof(NetMore) + f->regs.cap * sizeof(FilterRegex) +
           f->hide.cap * sizeof(HideRule) + ((size_t)f->mask + 3) * sizeof(u32);
}

typedef struct Hit {
    const NetRule* r;
    Str value;
} Hit;

typedef struct Hits {
    Hit v[HITS_MAX];
    int n;
} Hits;

typedef struct Question {
    const Filters* f;
    const FilterPage* p;
    Str url, raw;
    size_t host, host_end;
    u32 names[LABELS];
    int nnames;
    u16 type;
    u8 kinds;
    Hits* hits;
    bool third, block, allow, important;
} Question;

/**
 * Match a pattern with * and ^ against an address from a position on.
 * @param p (Str) pattern
 * @param t (Str) address
 * @param at (size_t)
 * @param floating (bool) it may also start further on
 * @param end (bool) it has to reach the end
 * @return (bool)
 */
static bool glob(Str p, Str t, size_t at, bool floating, bool end) {
    size_t i = 0, star = floating ? 0 : SIZE_MAX, mark = at;
    for (;;) {
        if (i == p.n) {
            if (!end || at == t.n)
                return true;
        } else if (p.p[i] == '*') {
            star = ++i;
            mark = at;
            continue;
        } else if (at == t.n) {
            for (; i < p.n; i++)
                if (p.p[i] != '*' && p.p[i] != '^')
                    return false;
            return true;
        } else if (p.p[i] == '^' ? !is(t.p[at], C_NAME) : p.p[i] == t.p[at]) {
            i++;
            at++;
            continue;
        }
        if (star == SIZE_MAX)
            return false;
        i  = star;
        at = ++mark;
        if (at > t.n)
            return false;
    }
}

/**
 * Tell whether the pattern of a rule starts matching at a position.
 * @param p (Str)
 * @param flags (u8)
 * @param t (Str)
 * @param at (size_t)
 * @return (bool)
 */
static bool matches_at(Str p, u8 flags, Str t, size_t at) {
    if (!(flags & R_PLAIN))
        return glob(p, t, at, false, flags & R_END);
    return t.n - at >= p.n && !memcmp(t.p + at, p.p, p.n) && (!(flags & R_END) || t.n - at == p.n);
}

/**
 * Tell whether the pattern of a rule matches the address asked about.
 * @param q (const Question*)
 * @param r (const NetRule*)
 * @return (bool)
 */
static bool pattern_matches(const Question* q, const NetRule* r) {
    Str p = pattern_of(q->f, r), t = r->flags & R_CASE ? q->raw : q->url;
    if (r->flags & R_REGEX)
        return filter_regex_matches(&q->f->regs.p[q->f->more.p[r->more].re], q->raw);
    if (r->flags & R_HOST) {
        for (size_t i = q->host; i < q->host_end; i++)
            if ((i == q->host || t.p[i - 1] == '.') && matches_at(p, r->flags, t, i))
                return true;
        return false;
    }
    if (r->flags & R_START)
        return matches_at(p, r->flags, t, 0);
    if (!(r->flags & R_PLAIN))
        return glob(p, t, 0, true, r->flags & R_END);
    if (r->flags & R_END)
        return str_ends(t, p);
    return !p.n || memmem(t.p, t.n, p.p, p.n);
}

/**
 * Tell whether a domain list lets a rule apply: the most specific name in it decides.
 * @param list (const u32*)
 * @param names (const u32*) hashes of a host and its parents
 * @param nnames (int)
 * @param step (int) 1: the most specific comes first, -1: last
 * @return (bool)
 */
static bool list_fits(const u32* list, const u32* names, int nnames, int step) {
    const u32 n = *list++;
    bool only   = false;
    for (u32 i = 0; i < n; i++)
        only |= !(list[i] & 1);
    for (int k = step > 0 ? 0 : nnames - 1; k >= 0 && k < nnames; k += step) {
        const u32 h = names[k] & ~1u;
        for (u32 i = 0; i < n; i++)
            if ((list[i] & ~1u) == h)
                return !(list[i] & 1);
    }
    return !only;
}

/**
 * Tell whether a rule is about this page and the host that is asked.
 * @param q (const Question*)
 * @param r (const NetRule*)
 * @return (bool)
 */
static bool hosts_fit(const Question* q, const NetRule* r) {
    const u32* doms  = q->f->doms.p;
    const NetMore* m = &q->f->more.p[r->more];
    return (!r->dom || list_fits(doms + r->dom, q->p->hosts, q->p->nhosts, 1)) &&
           (!m->to || list_fits(doms + m->to, q->names, q->nnames, -1)) &&
           (!m->deny || !list_fits(doms + m->deny, q->names, q->nnames, -1));
}

/**
 * Let the rules of one bucket answer.
 * @param q (Question*)
 * @param key (u32)
 * @return (void)
 */
static void bucket_ask(Question* q, u32 key) {
    const Filters* f = q->f;
    const u32* head  = &f->heads[key & f->mask];
    const u16 party  = q->third ? R_FIRST : R_THIRD;
    for (const NetRule *r = f->rules.p + head[0], *end = f->rules.p + head[1]; r < end; r++) {
        if (r->key != key || !(r->types & q->type) || r->flags & party ||
            !(q->kinds >> r->kind & 1))
            continue;
        bool known = r->flags & R_EXCEPT ? q->allow : q->block && !(r->flags & R_IMPORTANT);
        if ((known && !q->hits) || !hosts_fit(q, r) || !pattern_matches(q, r))
            continue;
        if (q->hits) {
            if (q->hits->n < HITS_MAX)
                q->hits->v[q->hits->n++] = (Hit){r, value_of(f, &f->more.p[r->more])};
        } else if (r->flags & R_EXCEPT)
            q->allow = true;
        else {
            q->block = true;
            q->important |= (r->flags & R_IMPORTANT) != 0;
        }
    }
}

/**
 * Return the hash of the site a host belongs to.
 * @param host (Str)
 * @return (u64)
 */
static u64 site_hash(Str host) {
    Str site = psl_registrable_domain(host);
    return str_hash(site.n ? site : host);
}

/**
 * Let all rules that may know an address answer.
 * @param q (Question*) with f, p, type, kinds and hits
 * @param url (Str)
 * @return (void)
 */
static void question_put(Question* q, Str url) {
    char low[URL_MAX];
    url = str_sub(url, 0, URL_MAX);
    for (size_t i = 0; i < url.n; i++)
        low[i] = (char)ch_lower(url.p[i]);
    q->raw   = url;
    q->url   = str_n(low, url.n);
    Str host = host_in(q->url);
    if (!host.n)
        return;
    q->host     = (size_t)(host.p - low);
    q->host_end = q->host + host.n;
    q->third    = site_hash(host) != q->p->site;
    q->nnames   = host_hashes(host, HASH_HOST, q->names);
    bucket_ask(q, HOST_COMMON);
    for (int k = 0; k < q->p->nhosts && !q->important; k++)
        bucket_ask(q, finish((q->p->hosts[k] & ~1u) ^ FOR_PAGE));
    for (int n = q->nnames; n-- > 0 && !q->important;)
        bucket_ask(q, q->names[n]);
    for (size_t i = 0; i < url.n && !q->important; i++) {
        u32 w    = HASH0;
        size_t a = i;
        for (; i < url.n && is(q->url.p[i], C_WORD); i++)
            w = mix(w, q->url.p[i]);
        if (i > a)
            bucket_ask(q, finish(w));
    }
}

/**
 * Ask all rules about an address as one type.
 * @param f (const Filters*)
 * @param p (const FilterPage*)
 * @param url (Str)
 * @param type (u16)
 * @return (FilterAnswer)
 */
static FilterAnswer ask(const Filters* f, const FilterPage* p, Str url, u16 type) {
    Question q = {.f = f, .p = p, .type = type, .kinds = 1 << K_BLOCK | 1 << K_REDIRECT};
    question_put(&q, url);
    return q.important ? FILTER_BLOCK
           : q.allow   ? FILTER_ALLOW
           : q.block   ? FILTER_BLOCK
                       : FILTER_NONE;
}

/**
 * Work out what the rules need to know about a page.
 * @param f (const Filters*)
 * @param url (Str)
 * @param out (FilterPage*)
 * @return (void)
 */
void filters_page(const Filters* f, Str url, FilterPage* out) {
    *out     = (FilterPage){0};
    Str host = host_in(url), site = psl_registrable_domain(host);
    if (!host.n)
        return;
    out->site = site_hash(host);
    u32 h[LABELS];
    for (int n = host_hashes(host, HASH_HOST, h); n-- > 0;)
        out->hosts[out->nhosts++] = h[n];
    ptrdiff_t dot = str_find_ch(site, '.');
    if (dot > 0) {
        Str base = str_sub(host, 0, host.n - site.n + (size_t)dot);
        for (int n = host_hashes(base, mix(mix(HASH_HOST, '*'), '.'), h); n-- > 0;)
            out->hosts[out->nhosts++] = h[n];
    }
    out->allow_all       = ask(f, out, url, T_PAGE) == FILTER_ALLOW;
    out->hide_nothing    = out->allow_all || ask(f, out, url, T_HIDE) == FILTER_ALLOW;
    out->hide_no_generic = out->hide_nothing || ask(f, out, url, T_GENERIC_HIDE) == FILTER_ALLOW;
}

/**
 * Return the type of a request as rules name it.
 * @param url (Str)
 * @param dest (Str)
 * @return (u16)
 */
static u16 type_of(Str url, Str dest) {
    static const struct {
        Str dest;
        u16 type;
    } types[] = {{S("script"), T_SCRIPT},       {S("image"), T_IMAGE},   {S("style"), T_STYLE},
                 {S("iframe"), T_FRAME},        {S("frame"), T_FRAME},   {S("font"), T_FONT},
                 {S("video"), T_MEDIA},         {S("audio"), T_MEDIA},   {S("track"), T_MEDIA},
                 {S("beacon"), T_PING},         {S("report"), T_PING},   {S("worker"), T_SCRIPT},
                 {S("sharedworker"), T_SCRIPT}, {S("object"), T_OBJECT}, {S("embed"), T_OBJECT},
                 {S("webtransport"), T_SOCKET}};

    if (str_eq(dest, S("document")))
        return T_PAGE;
    if (str_eq(dest, S("popup")))
        return T_POPUP;
    if (!dest.n)
        return str_starts(url, S("ws")) ? T_SOCKET : T_FETCH;
    for (size_t i = 0; i < ARRAY_LEN(types); i++)
        if (str_eq(dest, types[i].dest))
            return types[i].type;
    return T_OTHER;
}

/**
 * Ask whether a request of a page is to be refused.
 * @param f (const Filters*)
 * @param p (const FilterPage*) made with the same rules
 * @param url (Str)
 * @param dest (Str)
 * @return (FilterAnswer) FILTER_ALLOW: a rule makes an exception
 */
FilterAnswer filters_ask(const Filters* f, const FilterPage* p, Str url, Str dest) {
    if (!f->rules.n)
        return FILTER_NONE;
    return p->allow_all ? FILTER_ALLOW : ask(f, p, url, type_of(url, dest));
}

/**
 * Collect the rules of some kinds that apply to a request.
 * @param f (const Filters*)
 * @param p (const FilterPage*)
 * @param url (Str)
 * @param dest (Str)
 * @param kinds (u8) bits of RuleKind
 * @param out (Hits*)
 * @return (bool) false when there is none
 */
static bool hits_find(const Filters* f, const FilterPage* p, Str url, Str dest, u8 kinds,
                      Hits* out) {
    out->n = 0;
    if (!f->acts || p->allow_all)
        return false;
    Question q = {
        .f = f, .p = p, .type = type_of(url, dest), .kinds = kinds, .hits = out, .names = {0}};
    question_put(&q, url);
    return out->n > 0;
}

/**
 * Tell whether an exception takes back what a rule does: one without a value takes back all of its
 * kind.
 * @param h (const Hits*)
 * @param i (int) the rule
 * @return (bool)
 */
static bool taken_back(const Hits* h, int i) {
    const NetRule* r = h->v[i].r;
    for (int k = 0; k < h->n && !(r->flags & R_IMPORTANT); k++) {
        const NetRule* x = h->v[k].r;
        const bool about =
            x->kind == r->kind || (x->kind == K_REDIRECT_RULE && r->kind == K_REDIRECT);
        if (x->flags & R_EXCEPT && about &&
            (!h->v[k].value.n || str_eq(h->v[k].value, h->v[i].value)))
            return true;
    }
    return false;
}

/**
 * Return the name of what stands in for a request that the rules refuse.
 * @param f (const Filters*)
 * @param p (const FilterPage*)
 * @param url (Str)
 * @param dest (Str)
 * @return (Str) borrowed from the rules; empty when nothing does
 */
Str filters_redirect(const Filters* f, const FilterPage* p, Str url, Str dest) {
    Hits h;
    Str best  = {0};
    long rank = LONG_MIN;
    hits_find(f, p, url, dest, 1 << K_REDIRECT | 1 << K_REDIRECT_RULE, &h);
    for (int i = 0; i < h.n; i++) {
        if (h.v[i].r->flags & R_EXCEPT || taken_back(&h, i))
            continue;
        Str name        = h.v[i].value;
        ptrdiff_t colon = str_find_ch(name, ':');
        long mine       = colon < 0 ? 0 : strtol(name.p + colon + 1, NULL, 10);
        if (mine > rank) {
            rank = mine;
            best = colon < 0 ? name : str_sub(name, 0, (size_t)colon);
        }
    }
    return best;
}

/**
 * Report what the rules add to the head of a document.
 * @param f (const Filters*)
 * @param p (const FilterPage*)
 * @param url (Str)
 * @param dest (Str) document or iframe
 * @param each (void (*)(void* ud, bool csp, Str value)) not csp: a permissions policy
 * @param ud (void*)
 * @return (void)
 */
void filters_policies(const Filters* f, const FilterPage* p, Str url, Str dest,
                      void (*each)(void* ud, bool csp, Str value), void* ud) {
    Hits h;
    hits_find(f, p, url, dest, 1 << K_CSP | 1 << K_PERMISSIONS, &h);
    for (int i = 0; i < h.n; i++)
        if (!(h.v[i].r->flags & R_EXCEPT) && h.v[i].value.n && !taken_back(&h, i))
            each(ud, h.v[i].r->kind == K_CSP, h.v[i].value);
}

/**
 * Report what the rules change in the body of an answer, each once.
 * @param f (const Filters*)
 * @param p (const FilterPage*)
 * @param url (Str)
 * @param dest (Str)
 * @param each (void (*)(void* ud, bool cut, Str value)) not cut: a replacement
 * @param ud (void*)
 * @return (void)
 */
void filters_edits(const Filters* f, const FilterPage* p, Str url, Str dest,
                   void (*each)(void* ud, bool cut, Str value), void* ud) {
    Hits h;
    hits_find(f, p, url, dest, 1 << K_CUT | 1 << K_REPLACE, &h);
    for (int i = 0; i < h.n; i++) {
        bool goes = h.v[i].r->flags & R_EXCEPT || !h.v[i].value.n || taken_back(&h, i);
        for (int k = 0; k < i; k++)
            goes |= h.v[k].r->kind == h.v[i].r->kind && str_eq(h.v[k].value, h.v[i].value);
        if (!goes)
            each(ud, h.v[i].r->kind == K_CUT, h.v[i].value);
    }
}

/**
 * Tell whether a rule wants a parameter of an address gone.
 * @param h (const Hits*) rules that apply
 * @param param (Str) "name=value"
 * @param f (const Filters*)
 * @return (bool)
 */
static bool param_goes(const Hits* h, Str param, const Filters* f) {
    ptrdiff_t eq = str_find_ch(param, '=');
    Str name     = eq < 0 ? param : str_sub(param, 0, (size_t)eq);
    for (int i = 0; i < h->n; i++) {
        const NetMore* m = &f->more.p[h->v[i].r->more];
        Str want         = h->v[i].value;
        if (h->v[i].r->flags & R_EXCEPT || taken_back(h, i))
            continue;
        const bool other = want.n && want.p[0] == '~';
        want             = str_sub(want, other, want.n);
        const bool is_it = !want.n       ? true
                           : m->value_re ? filter_regex_matches(&f->regs.p[m->value_re], param)
                                         : str_eq(want, name);
        if (is_it != other)
            return true;
    }
    return false;
}

/**
 * Write an address without the parameters that the rules want gone.
 * @param f (const Filters*)
 * @param p (const FilterPage*)
 * @param url (Str)
 * @param dest (Str)
 * @param out (Buf*) empty
 * @return (bool) false when it stays as it is
 */
bool filters_params(const Filters* f, const FilterPage* p, Str url, Str dest, Buf* out) {
    ptrdiff_t ask_at = str_find_ch(url, '?'), hash = str_find_ch(url, '#');
    Hits h;
    if (ask_at < 0 || (hash >= 0 && hash < ask_at) || !hits_find(f, p, url, dest, 1 << K_PARAM, &h))
        return false;
    const size_t end = hash < 0 ? url.n : (size_t)hash;
    Str query        = str_sub(url, (size_t)ask_at + 1, end), one;
    bool any         = false;
    buf_puts(out, str_sub(url, 0, (size_t)ask_at));
    char sep = '?';
    while (filter_next_part(&query, '&', &one)) {
        if (one.n && param_goes(&h, one, f)) {
            any = true;
            continue;
        }
        buf_putc(out, sep);
        buf_puts(out, one);
        sep = '&';
    }
    buf_puts(out, str_sub(url, end, url.n));
    return any;
}
