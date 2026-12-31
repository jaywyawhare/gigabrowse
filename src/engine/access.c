#include "internal.h"
#include "far.h"

#define READING_MS 3000.0

/**
 * Let what a site stores outlive the session, v being a document of it that the user has seen.
 * @param v (View*)
 * @param always (bool) false when the site is only looked at again: spare what is known then
 * @return (void)
 */
void view_keep_site(View* v, bool always) {
    if (v->b->leave || v->p->parent || v->is_error || v->internal ||
        !str_starts(v->url.scheme, S("http")))
        return;
    Net* net = v->b->net;
    if (!net_keep_site(net, &v->url) && !always)
        return;
    Str site = psl_registrable_domain(v->url.host);
    web_keep_site(v->b->rt, net_profile_dir(net), site.p ? site : v->url.host);
    far_keep_sites(v->b);
}

/**
 * Tell whether the user has been to the site of a document, which may have an origin of its own.
 * @param v (const View*)
 * @return (bool)
 */
static bool site_known(const View* v) {
    Buf b = {0};
    url_origin(&v->url, &b);
    bool known = net_site_kept(v->b->net, buf_str(&b));
    buf_free(&b);
    return known;
}

/**
 * Tell whether two addresses belong to one site, http and https being alike.
 * @param a (const Url*)
 * @param b (Str)
 * @return (bool)
 */
static bool one_party(const Url* a, Str b) {
    Url u;
    if (!url_parse(b, NULL, &u))
        return false;
    Str x = psl_registrable_domain(a->host), y = psl_registrable_domain(u.host);
    bool same = str_eq(a->host, u.host) || (x.n && str_eq(x, y));
    url_free(&u);
    return same;
}

/**
 * Count the refusals of a site in a row: sites answer with one of these also when they check who is
 * there.
 * @param p (Page*) a tab
 * @param old (const View*)
 * @param v (const View*)
 * @param status (int) that v came with
 * @return (void)
 */
static void count_refusal(Page* p, const View* old, const View* v, int status) {
    static const int refusals[] = {202, 403, 405, 429, 503};
    bool is                     = false;
    for (size_t i = 0; i < ARRAY_LEN(refusals); i++)
        is |= status == refusals[i];
    if (!is || !one_party(&old->url, v->url.href))
        p->refused = 0;
    p->refused += is;
}

/**
 * Return how many documents in a row the site of a tab has answered with a refusal or a check.
 * @param p (const Page*)
 * @return (int)
 */
int page_refused(const Page* p) { return p->refused; }

/**
 * A tab goes from one document to the next.
 * @param n (const Nav*)
 * @param old (View*)
 * @param v (View*)
 * @return (void)
 */
void nav_keep_sites(const Nav* n, View* old, View* v) {
    bool asked = !n->from_web && !n->by_script;
    if (!v->p->parent) {
        count_refusal(v->p, old, v, n->status);
        v->p->came = now_ms();
    }
    if (asked)
        view_keep_site(old, true);
    bool chosen = asked && n->mode != HIST_TRAVERSE && one_party(&v->url, n->url);
    if (chosen || site_known(v))
        view_keep_site(v, true);
}

/**
 * A page goes: the user has been to its site, unless script closes it or is about to leave it.
 * @param p (const Page*)
 * @return (void)
 */
void page_keep_site(const Page* p) {
    if (p->v && !p->closing && !(p->nav && (p->nav->from_web || p->nav->by_script)))
        view_keep_site(p->v, true);
}

/**
 * The user turns the wheel over a tab: whoever does so after some seconds reads there, and has not
 * just been passed on with the fingers still moving from the page before.
 * @param p (const Page*)
 * @return (void)
 */
void page_scrolled_by_user(const Page* p) {
    if (now_ms() - p->came > READING_MS)
        view_keep_site(p->v, false);
}

/**
 * Tell whether Permissions Policy and the sandbox of a frame let it ask for its cookies.
 * @param p (Page*)
 * @return (bool)
 */
bool page_may_ask_storage(Page* p) {
    return !sandboxed(p, SB_STORAGE) && page_feature_open(p, S("storage-access"));
}

/**
 * Ask the user whether a frame may use the cookies its site has elsewhere, once for each click and
 * not again after a no; an answer of the last weeks holds without asking.
 * @param p (Page*)
 * @return (bool)
 */
bool page_ask_storage_access(Page* p) {
    Page* top         = top_of(p);
    const PageHost* h = &root_of(p)->h;
    Net* net          = p->b->net;
    Url u;
    if (top->dead || p->v->in_unload || !page_may_ask_storage(p) ||
        !url_parse(page_origin(p), NULL, &u))
        return false;
    Site* at          = site_ref(top->v->site);
    StorageAccess was = net_storage_access(net, at->ser, &u);
    f64 active        = page_last_activation(p);
    bool yes          = was == ACCESS_GRANTED;
    if (was == ACCESS_ASK && !at->opaque && active > 0 && now_ms() - active < 5000 &&
        h->storage_access) {
        page_consume_activation(p);
        yes              = h->storage_access(h->ud, u.href, at->ser);
        p->b->task_start = now_ms();
        net_set_storage_access(net, at->ser, &u, yes);
    }
    site_unref(at);
    url_free(&u);
    return yes;
}
