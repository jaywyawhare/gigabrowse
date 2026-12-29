#include "http.h"
#include "internal.h"

/* clang-format off */
static const char* const marks[] = {
    "gclid", "gclsrc", "dclid", "gbraid", "wbraid", "gad_source", "gad_campaignid", "srsltid",
    "fbclid", "fb_action_ids", "fb_action_types", "igshid", "igsh", "msclkid", "twclid", "ttclid",
    "yclid", "ysclid", "ymclid", "_openstat", "epik", "li_fat_id", "ScCid", "rdt_cid",
    "irclickid", "wickedid", "rb_clickid", "unicorn_click_id", "bsft_clkid", "bsft_uid",
    "mc_eid", "mc_cid", "mkt_tok", "_hsenc", "_hsmi", "__hssc", "__hstc", "__hsfp",
    "hsCtaTracking", "vero_id", "vero_conv", "oly_anon_id", "oly_enc_id", "_kx", "bbeml",
    "ml_subscriber", "ml_subscriber_hash", "ss_email_id", "vgo_ee", "et_rid", "s_cid",
    "_bhlid", "__s", "sc_customer", "sc_eh", "sc_uid",
    "_gl", "_ga", "_branch_match_id", "_branch_referrer",
    "mtm_cid", "pk_cid", "guce_referrer", "guce_referrer_sig",
};

#define MARK_PREFIX "utm_"

static const struct Hop {
    const char *host, *path, *param;
    bool coded;
} hops[] = {
    {"google", "/url", "q", false},          {"google", "/url", "url", false},
    {"google", "/aclk", "adurl", false},     {"googleadservices.com", "/pagead/aclk", "adurl", false},
    {"doubleclick.net", "/pcs/click", "adurl", false},
    {"youtube.com", "/redirect", "q", false},
    {"facebook.com", "/l.php", "u", false},  {"messenger.com", "/l.php", "u", false},
    {"l.instagram.com", "/", "u", false},    {"l.threads.com", "/", "u", false},
    {"l.threads.net", "/", "u", false},      {"l.wl.co", "/l", "u", false},
    {"out.reddit.com", NULL, "url", false},  {"linkedin.com", "/redir/redirect", "url", false},
    {"linkedin.com", "/safety/go", "url", false},
    {"bing.com", "/ck/a", "u", true},        {"duckduckgo.com", "/l/", "uddg", false},
    {"t.umblr.com", "/redirect", "z", false}, {"slack-redir.net", "/link", "url", false},
    {"vk.com", "/away.php", "to", false},    {"getpocket.com", "/redirect", "url", false},
    {"steamcommunity.com", "/linkfilter/", "url", false},
    {"steamcommunity.com", "/linkfilter/", "u", false},
};

/* clang-format on */

enum { MAX_HOPS = 4 };

/**
 * Tell whether a query parameter only follows people about.
 * @param name (Str) as it is written in the address
 * @return (bool)
 */
static bool is_mark(Str name) {
    if (str_starts(name, S(MARK_PREFIX)))
        return true;
    for (size_t i = 0; i < ARRAY_LEN(marks); i++)
        if (str_eq(name, str_c(marks[i])))
            return true;
    return false;
}

/**
 * Tell whether a page may need to know which mail it was opened from, to end the subscription.
 * @param path (Str)
 * @return (bool)
 */
static bool needs_reader(Str path) {
    for (size_t i = 0; i < path.n; i++)
        if (str_ieq(str_sub(path, i, i + 11), S("unsubscribe")) ||
            str_ieq(str_sub(path, i, i + 12), S("emailwebview")))
            return true;
    return false;
}

/**
 * Copy a list of parameters without those that follow people about.
 * @param list (Str) as in a query
 * @param kept (Buf*)
 * @return (bool) true when there were any
 */
static bool drop_marks(Str list, Buf* kept) {
    bool dropped = false;
    for (Str rest = list; rest.n;) {
        ptrdiff_t amp = str_find_ch(rest, '&');
        Str one       = amp < 0 ? rest : str_sub(rest, 0, (size_t)amp);
        rest          = amp < 0 ? S("") : str_sub(rest, one.n + 1, rest.n);
        ptrdiff_t eq  = str_find_ch(one, '=');
        if (is_mark(eq < 0 ? one : str_sub(one, 0, (size_t)eq))) {
            dropped = true;
            continue;
        }
        if (kept->n)
            buf_putc(kept, '&');
        buf_puts(kept, one);
    }
    return dropped;
}

/**
 * Take the tracking parameters out of an http(s) address; all others keep their bytes and order.
 * @param u (Url*)
 * @return (bool) false when there were none and u is as it was
 */
bool url_strip(Url* u) {
    if (!(u->has_query || u->has_fragment) || !url_is_http(u) || needs_reader(u->path))
        return false;
    Buf query = {0}, anchor = {0};
    bool cut = drop_marks(u->query, &query), all = drop_marks(u->fragment, &anchor) && !anchor.n;
    if (cut)
        url_set(u, URL_SEARCH, buf_str(&query));
    if (all)
        url_set(u, URL_HASH, S(""));
    buf_free(&query);
    buf_free(&anchor);
    return cut || all;
}

/**
 * Tell whether a host is the one of a hop or below it.
 * @param host (Str)
 * @param name (Str)
 * @return (bool)
 */
static bool host_fits(Str host, Str name) {
    if (str_eq(name, S("google"))) {
        Str site = psl_registrable_domain(host);
        return str_starts(site, S("google.")) &&
               (site.n == host.n || (host.n == site.n + 4 && str_starts(host, S("www."))));
    }
    return str_ends(host, name) && (host.n == name.n || host.p[host.n - name.n - 1] == '.');
}

typedef struct Param {
    Str name;
    Buf value;
} Param;

/**
 * Keep the first value of the wanted parameter (url_form_parse callback).
 * @param ud (void*) Param
 * @param k (Str)
 * @param v (Str)
 * @return (void)
 */
static void take_param(void* ud, Str k, Str v) {
    Param* p = ud;
    if (!p->value.n && str_eq(k, p->name))
        buf_puts(&p->value, v);
}

/**
 * Read the address a counting link leads to.
 * @param u (const Url*)
 * @param h (const struct Hop*)
 * @param out (Url*) set only on success
 * @return (bool) false when u is no such link or names no web address
 */
static bool hop_target(const Url* u, const struct Hop* h, Url* out) {
    if ((h->path && !str_eq(u->path, str_c(h->path))) || !host_fits(u->host, str_c(h->host)))
        return false;
    Param p = {.name = str_c(h->param)};
    url_form_parse(u->query, take_param, &p);
    if (h->coded) {
        Buf plain = {0};
        for (size_t i = 0; i < p.value.n; i++)
            if (p.value.p[i] == '-' || p.value.p[i] == '_')
                p.value.p[i] = p.value.p[i] == '-' ? '+' : '/';
        bool ok = str_starts(buf_str(&p.value), S("a1")) &&
                  base64_decode_forgiving(str_sub(buf_str(&p.value), 2, p.value.n), &plain);
        buf_free(&p.value);
        p.value = plain;
        if (!ok)
            p.value.n = 0;
    }
    Url to;
    bool found = p.value.n && url_parse(buf_str(&p.value), NULL, &to);
    buf_free(&p.value);
    if (found && !(url_is_http(&to) && to.host.n)) {
        url_free(&to);
        found = false;
    }
    if (found)
        *out = to;
    return found;
}

/**
 * Replace a link that goes by way of a known counter by the address it leads to.
 * @param u (Url*)
 * @return (bool) false when u is no such link and as it was
 */
bool url_unwrap(Url* u) {
    bool did = false;
    for (int turn = 0; turn < MAX_HOPS && u->has_query && url_is_http(u); turn++) {
        Url to;
        size_t i = 0;
        while (i < ARRAY_LEN(hops) && !hop_target(u, &hops[i], &to))
            i++;
        if (i == ARRAY_LEN(hops))
            break;
        url_free(u);
        *u  = to;
        did = true;
    }
    return did;
}

/**
 * Tell whether an address is a short link: only the server behind it knows where it leads, and it
 * counts whoever asks.
 * @param u (const Url*)
 * @return (bool)
 */
bool url_is_short(const Url* u) {
    static const char* const hosts[] = {"t.co",    "bit.ly",  "j.mp",       "tinyurl.com",
                                        "ow.ly",   "buff.ly", "goo.gl",     "is.gd",
                                        "lnkd.in", "trib.al", "rebrand.ly", "dlvr.it"};
    if (!url_is_http(u) || u->path.n < 2)
        return false;
    for (size_t i = 0; i < ARRAY_LEN(hosts); i++)
        if (str_eq(u->host, str_c(hosts[i])))
            return true;
    return false;
}

/**
 * Tell whether two addresses are of one site, whatever their schemes and ports.
 * @param a (const Url*)
 * @param b (const Url*)
 * @return (bool)
 */
bool url_near(const Url* a, const Url* b) {
    Str site = psl_registrable_domain(a->host);
    return str_eq(a->host, b->host) || (site.n && str_eq(site, psl_registrable_domain(b->host)));
}

/**
 * Return the policy to use in the place of one that would tell another site the whole address.
 * @param policy (Str)
 * @param from (const Url*) the page that asks
 * @param to (const Url*)
 * @return (Str) policy itself where it says no more than the origin
 */
Str referrer_policy_cut(Str policy, const Url* from, const Url* to) {
    bool open = str_eq(policy, S("unsafe-url")) || str_eq(policy, S("no-referrer-when-downgrade"));
    return open && !url_near(from, to) ? S("strict-origin-when-cross-origin") : policy;
}
