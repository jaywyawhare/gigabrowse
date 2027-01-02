#include "far.h"

/**
 * Create a GET navigation of a page to url; nav_start sends it, nav_drop ends it.
 * @param p (Page*)
 * @param url (Str)
 * @return (Nav*)
 */
Nav* nav_new(Page* p, Str url) {
    Nav* n            = xcalloc(1, sizeof *n);
    n->p              = p;
    n->url            = own(url);
    n->method         = own(S("GET"));
    n->tentative      = true;
    n->made           = now_ms();
    n->creator_beyond = NEAR_ALL;
    return n;
}

/**
 * Free a navigation that nothing refers to any more.
 * @param n (Nav*)
 * @return (void)
 */
void nav_free(Nav* n) {
    Str* all[] = {&n->url,    &n->method,     &n->body,  &n->ctype,     &n->referrer, &n->html,
                  &n->base,   &n->err,        &n->type,  &n->final_url, &n->refresh,  &n->link,
                  &n->policy, &n->doc_policy, &n->realm, &n->features};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        drop_own(all[i]);
    drop_own(&n->key);
    drop_own(&n->id);
    if (n->api_state)
        js_clone_free(n->api_state);
    if (n->dec)
        enc_decoder_free(n->dec);
    site_unref(n->site);
    csp_unref(n->creator_csp);
    csp_unref(n->csp);
    buf_free(&n->raw);
    buf_free(&n->head);
    free(n);
}

/**
 * Cancel a navigation; it is freed when the outermost engine call returns.
 * @param n (Nav*)
 * @return (void)
 */
void nav_drop(Nav* n) {
    if (n->dead)
        return;
    n->dead = true;
    if (n->r) {
        net_cancel(n->r);
        n->r = NULL;
    }
    const DocumentHooks* h = &n->p->b->hooks;
    if (h->over && n->t0 > 0 && !n->v && !n->p->dead)
        h->over(h->ud, n->p, n->saved);
    vec_push(&n->p->b->dead_navs, n);
}

/**
 * Tell whether a URL names a page of the browser itself, which web content may not open.
 * @param u (Str)
 * @return (bool)
 */
bool url_internal(Str u) {
    if (str_starts(u, S("view-source:")))
        return true;
    if (!str_starts(u, S("about:")))
        return false;
    Str rest   = str_sub(u, 6, u.n);
    size_t end = 0;
    while (end < rest.n && rest.p[end] != '?' && rest.p[end] != '#')
        end++;
    rest.n = end;
    return !str_eq(rest, S("blank")) && !str_eq(rest, S("srcdoc"));
}

/**
 * Tell whether a URL is about:blank, with or without query and fragment.
 * @param u (Str)
 * @return (bool)
 */
static bool about_blank(Str u) { return str_starts(u, S("about:blank")) && !url_internal(u); }

/**
 * Read the X-Frame-Options headers.
 * @param h (const Headers*)
 * @param deny (bool*)
 * @param same (bool*) only pages of the same site may show the page
 * @return (void)
 */
static void frame_options(const Headers* h, bool* deny, bool* same) {
    Buf b = {0};
    headers_get_all(h, S("x-frame-options"), &b);
    *deny = *same = false;
    for (Str rest = buf_str(&b); rest.n;) {
        ptrdiff_t c = str_find_ch(rest, ',');
        Str one     = str_trim(c < 0 ? rest : str_sub(rest, 0, (size_t)c));
        rest        = c < 0 ? S("") : str_sub(rest, (size_t)c + 1, rest.n);
        *deny |= str_ieq(one, S("DENY"));
        *same |= str_ieq(one, S("SAMEORIGIN"));
    }
    buf_free(&b);
}

/**
 * Tell whether a response refuses to be shown in the frame it was loaded for: by frame-ancestors,
 * or X-Frame-Options where that is absent.
 * @param n (Nav*)
 * @param r (const NetResponse*)
 * @return (bool)
 */
static bool refuses_frame(Nav* n, const NetResponse* r) {
    Page* parent = n->p->parent;
    bool said = false, deny = !csp_ancestors(n->csp, parent, &said), none, same;
    frame_options(&r->raw_headers, &none, &same);
    if (!said) {
        Site* s = site_of_url(&r->raw_url);
        deny |= none;
        for (Page* q = same ? parent : NULL; q; q = q->parent)
            deny |= !site_same(q->v->site, s);
        site_unref(s);
    }
    if (r->raw_redirected && live(parent->v)) {
        Str rest = r->raw_via, hop;
        bool may = true;
        while (may && csp_next_hop(&rest, &hop))
            may = csp_url(parent->v, S("iframe"), hop, NULL, false, n->url);
        deny |= !may || !csp_url(parent->v, S("iframe"), r->raw_url.href, NULL, false, n->url);
    }
    return deny;
}

/**
 * Tell whether the page around a frame may not have a document (Cross-Origin-Embedder-Policy): it
 * has to ask for the same itself, and one of another origin has to allow others to have it.
 * @param n (const Nav*)
 * @param r (const NetResponse*)
 * @return (bool)
 */
static bool refuses_embed(const Nav* n, const NetResponse* r) {
    const Page* up = n->p->parent;
    if (n->bare || !page_embeds(up) || !str_starts(r->raw_url.scheme, S("http")))
        return false;
    return !n->embed || net_embed_refused(&r->raw_headers, up->v->site->ser, r->raw_url.href);
}

/**
 * Keep the URL of the response; without a fragment it gets the one that was asked for.
 * @param n (Nav*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void set_final_url(Nav* n, const NetResponse* r) {
    Buf b       = {0};
    ptrdiff_t h = str_find_ch(n->url, '#');
    login_hide(r->raw_url.href, &b);
    if (!r->raw_url.has_fragment && h >= 0)
        buf_puts(&b, str_sub(n->url, (size_t)h, n->url.n));
    set_own(&n->final_url, buf_str(&b));
    buf_free(&b);
}

/**
 * Keep the content security policies of a response.
 * @param n (Nav*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void set_policies(Nav* n, const NetResponse* r) {
    csp_unref(n->csp);
    n->csp = csp_of(r);
}

/**
 * Give an answer that no document can show to the host while it is coming in, so that nothing is
 * asked for twice: a form is not sent again and a link that works once still works.
 * @param n (Nav*)
 * @return (bool) false when the host does not take it, or it did not come securely all the way
 */
static bool give_answer(Nav* n) {
    Page* p           = n->p;
    const PageHost* h = &root_of(p)->h;
    NetRequest* r     = n->r;
    if (!h->download_answer || !r || n->mixed || (n->site && sandboxed(p, SB_DOWNLOADS)))
        return false;
    n->r                = NULL;
    const FormPost sent = {n->method, n->ctype, n->body};
    if (h->download_answer(h->ud, r, buf_str(&n->raw), n->final_url, n->site ? n->site->ser : S(""),
                           p->parent ? page_origin(top_of(p)) : S(""),
                           str_eq(n->method, S("GET")) ? NULL : &sent))
        return true;
    n->r = r;
    return false;
}

/**
 * Tell whether the server asks to keep no copy of a response.
 * @param h (const Headers*)
 * @return (bool)
 */
static bool forbids_store(const Headers* h) {
    Buf b    = {0};
    Str want = S("no-store");
    headers_get_all(h, S("cache-control"), &b);
    bool found = false;
    for (size_t i = 0; i + want.n <= b.n && !found; i++)
        found = str_ieq(str_n(b.p + i, want.n), want);
    buf_free(&b);
    return found;
}

/**
 * End a navigation sent to a non-web address: an app opens it after the user's yes, else it fails.
 * @param n (Nav*)
 * @param r (const NetResponse*) the redirect
 * @return (void)
 */
static void redirect_outside(Nav* n, const NetResponse* r) {
    Page* p = n->p;
    Url to  = {0};
    bool ok = url_parse(headers_get(&r->raw_headers, S("location")), &r->raw_url, &to);
    net_cancel(n->r);
    n->r   = NULL;
    p->nav = NULL;
    page_loading(p, false, 1);
    const bool new_address = n->mode == HIST_PUSH || n->mode == HIST_REPLACE;
    Page* asker            = p->parent || n->from_web || n->by_script || !new_address ? p : NULL;
    if (ok && nav_outside(p, asker, r->raw_url.href, to.href, n->made) == OUT_GIVEN)
        nav_drop(n);
    else {
        p->nav = n;
        set_own(&n->err, S("http: redirect to a non-HTTP address"));
        n->done = n->ready = true;
    }
    url_free(&to);
}

/**
 * Follow a redirect that came from a service worker, which leaves that to us: the new address may
 * belong to another one.
 * @param n (Nav*)
 * @param r (const NetResponse*)
 * @return (bool) false: it does not lead to the web, or on and on
 */
static bool moved(Nav* n, const NetResponse* r) {
    Url to;
    if (n->moves >= 20 || !url_parse(headers_get(&r->raw_headers, S("location")), &r->raw_url, &to))
        return false;
    bool web = str_eq(to.scheme, S("http")) || str_eq(to.scheme, S("https"));
    if (web) {
        const int s = r->raw_status;
        if (s == 303 || ((s == 301 || s == 302) && str_eq(n->method, S("POST")))) {
            set_own(&n->method, S("GET"));
            drop_own(&n->body);
            drop_own(&n->ctype);
        }
        n->moves++;
        nav_again(n, to.href);
    }
    url_free(&to);
    return web;
}

/**
 * Take in the head of a response: downloads, policies, and refusals to be framed.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    Nav* n           = ud;
    Page* p          = n->p;
    const Headers* h = &r->raw_headers;
    engine_enter(p->b);
    if (r->type == RESP_OPAQUE_REDIRECT) {
        if (!moved(n, r))
            redirect_outside(n, r);
        engine_leave(p->b);
        return;
    }
    if (!p->parent)
        prof_mark(MARK_RESPONSE);
    n->status = r->raw_status;
    n->head.n = 0;
    if (p->b->processes && !p->parent)
        net_response_put(r, true, &n->head);
    n->t_headers  = now_ms();
    n->nosniff    = str_ieq(str_trim(headers_get(h, S("x-content-type-options"))), S("nosniff"));
    n->isolates   = headers_isolate(h);
    n->site_keyed = str_eq(str_trim(headers_get(h, S("origin-agent-cluster"))), S("?0"));
    n->embed      = headers_embed(h);
    n->crossed    = r->raw_crossed;
    n->mixed      = r->raw_mixed;
    n->no_store   = forbids_store(h);
    n->protocol   = r->protocol;
    n->beyond     = near_beyond(MAX(r->raw_near, net_host_near(p->b->net, r->raw_url.host)));
    resp_type(h, &n->type);
    set_own(&n->refresh, headers_get(h, S("refresh")));
    Buf b = {0};
    headers_get_all(h, S("link"), &b);
    set_own(&n->link, buf_str(&b));
    b.n = 0;
    headers_get_all(h, S("referrer-policy"), &b);
    set_own(&n->doc_policy, buf_str(&b));
    b.n = 0;
    headers_get_all(h, S("permissions-policy"), &b);
    set_own(&n->features, buf_str(&b));
    buf_free(&b);
    set_final_url(n, r);
    login_note(n, h);
    clear_site_data(p->v, r, !p->parent);
    Str length = headers_get(h, S("content-length"));
    for (size_t i = 0; i < length.n && i < 15 && ch_digit(length.p[i]); i++)
        n->total = n->total * 10 + (length.p[i] - '0');
    set_policies(n, r);
    if (csp_public(n->csp))
        n->beyond = NEAR_ALL;
    Str disp    = str_trim(headers_get(h, S("content-disposition")));
    bool attach = disp.n >= 10 && str_ieq(str_sub(disp, 0, 10), S("attachment"));
    if (n->status == 204 || n->status == 205 || attach) {
        n->saved = attach;
        if (attach && !give_answer(n))
            host_download(p, n->final_url, S(""), n->site);
        if (p->nav == n)
            p->nav = NULL;
        nav_drop(n);
        if (!p->dead)
            page_loading(p, false, 1);
    } else if (p->parent && refuses_frame(n, r)) {
        net_cancel(n->r);
        n->r = NULL;
        set_own(&n->err, S("blocked: the page refuses to be shown in a frame"));
        n->done = n->ready = true;
    } else if (p->parent && refuses_embed(n, r)) {
        net_cancel(n->r);
        n->r = NULL;
        set_own(&n->err, S("blocked: Cross-Origin-Embedder-Policy"));
        n->done = n->ready = true;
    }
    engine_leave(p->b);
}

static bool answer_taken(Nav* n);

/**
 * Collect body bytes; the navigation can commit when there is enough to sniff.
 * @param ud (void*)
 * @param c (Str)
 * @return (void)
 */
static void on_data(void* ud, Str c) {
    Nav* n = ud;
    buf_puts(&n->raw, c);
    n->got += (f64)c.n;
    if (n->raw.n >= 1024) {
        n->ready = true;
        if (answer_taken(n))
            return;
    }
    page_loading(n->p, true, n->total > 0 ? 0.2f + 0.5f * (f32)MIN(1, n->got / n->total) : 0.4f);
}

/**
 * Note the end of the response, err being NULL for success.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    Nav* n = ud;
    if (answer_taken(n))
        return;
    n->r    = NULL;
    n->done = n->ready = true;
    if (err)
        set_own(&n->err, str_c(err));
    else if (n->status >= 400 && n->got <= 0 && !n->p->parent) {
        char why[24];
        snprintf(why, sizeof why, "status: %d", n->status);
        set_own(&n->err, str_c(why));
    }
}

/**
 * Leave a navigation of a tab to the browser, when this is a process that only has documents.
 * @param n (Nav*)
 * @return (bool) false: it is for this process
 */
static bool is_left(Nav* n) {
    const Browser* b = n->p->b;
    if (away_left(n))
        return true;
    return b->leave && !is_inner(n->p) && !n->given && b->leave(n);
}

/**
 * Give the empty first document of a tab the origin of the page that sends the tab somewhere, which
 * a tab without an opener does not have: a question about it is then asked for that origin.
 * @param n (const Nav*)
 * @return (View*)
 */
static View* asking_view(const Nav* n) {
    View* v = n->p->v;
    if (v->initial && v->site->opaque && n->creator_beyond && n->site && !n->site->opaque) {
        site_unref(v->site);
        v->site = site_ref(n->site);
    }
    return v;
}

/**
 * Fill in where a frame or a tab may not go when it is sent there by a page: the user is asked
 * about a frame for the page around it, about a tab for the page that sends it. Going back and
 * loading anew return to where the tab has been.
 * @param n (const Nav*)
 * @param f (NetFetch*)
 * @return (void)
 */
static void limit_navigation(const Nav* n, NetFetch* f) {
    const Page* up = n->p->parent;
    if (up && n->site && !n->p->root)
        near_limits(up->v, up->v->beyond | n->creator_beyond, f);
    else if (!up && n->from_web && n->mode != HIST_TRAVERSE && n->mode != HIST_RELOAD)
        near_limits(asking_view(n), n->creator_beyond, f);
}

/**
 * Ask the service worker that answers for the address of a navigation, if there is one and the
 * document may have it.
 * @param n (Nav*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*) or NULL
 */
static NetRequest* ask_worker(Nav* n, const NetFetch* f, const NetCallbacks* cb) {
    Page* p = n->p;
    if (n->given || n->bare || n->cache == CACHE_RELOAD || page_acts(p)->no_service ||
        (p->sandbox && !(p->sandbox & SB_SAME_ORIGIN)))
        return NULL;
    if (p->parent && !el_is(&p->frame_el->n, T_iframe) && !el_is(&p->frame_el->n, T_frame))
        return NULL;
    const int how = n->mode == HIST_RELOAD ? 1 : n->mode == HIST_TRAVERSE ? 2 : 0;
    return p->b->processes && !p->parent ? far_sw_go(p, f, how, str_c(n->client), cb)
                                         : web_sw_go(p, f, how, str_c(n->client), cb);
}

/**
 * Make a navigation the pending one of its page and send its request, if it needs one.
 * @param n (Nav*)
 * @return (void)
 */
void nav_start(Nav* n) {
    Page* p = n->p;
    if (is_left(n)) {
        nav_drop(n);
        return;
    }
    if (p->nav)
        nav_drop(p->nav);
    p->nav  = n;
    n->bare = frame_bare(p);
    if (p->refers.n) {
        set_own(&n->referrer, p->refers);
        set_own(&n->policy, S("unsafe-url"));
        drop_own(&p->refers);
    }
    if (!p->parent)
        prof_reset();
    n->t0 = now_ms();
    if (p->b->get_only && !str_eq(n->method, S("GET"))) {
        n->ready = n->done = true;
        n->err             = own(S("blocked: only GET requests are allowed"));
        return;
    }
    page_loading(p, true, 0.1f);
    if (p->b->hooks.phase)
        p->b->hooks.phase(p->b->hooks.ud, p, DOC_GOING, page_document_id(p), n->url);
    if (n->has_html || str_starts(n->url, S("about:")) || url_internal(n->url)) {
        n->ready = n->done = true;
        return;
    }
    Headers h = {0};
    if (n->ctype.n)
        headers_add(&h, S("Content-Type"), n->ctype);
    NetFetch f = {.method          = n->method,
                  .url             = n->url,
                  .headers         = &h,
                  .body            = n->body,
                  .referrer        = n->referrer,
                  .referrer_policy = n->policy,
                  .mode            = MODE_NAVIGATE,
                  .cred            = CRED_INCLUDE,
                  .redirect        = REDIR_WEB,
                  .cache           = n->cache,
                  .dest            = p->parent ? S("iframe") : S("document"),
                  .priority        = 10,
                  .discreet        = page_discreet(p, n->url),
                  .by_user         = n->by_user,
                  .origin          = n->site ? n->site->ser : (Str){0},
                  .top_origin      = p->parent ? partition_of(p, n->bare) : (Str){0},
                  .from            = p->serial};
    f.barred   = (p->sandbox && !(p->sandbox & SB_STORAGE)) ||
                 !page_next_feature_open(p, S("storage-access"), n->url);
    limit_navigation(n, &f);
    NetCallbacks cb = {.ud = n, .headers = on_headers, .data = on_data, .done = on_done};
    web_client_id(n->client);
    n->r = ask_worker(n, &f, &cb);
    if (!n->r)
        n->r = net_fetch(p->b->net, &f, &cb);
    headers_free(&h);
}

/**
 * Forget what has come of the pending navigation of a page and send its request to an address.
 * @param n (Nav*) not committed
 * @param url (Str)
 * @return (void)
 */
void nav_again(Nav* n, Str url) {
    if (n->r)
        net_cancel(n->r);
    n->r = NULL;
    set_own(&n->url, url);
    drop_own(&n->final_url);
    drop_own(&n->err);
    drop_own(&n->type);
    csp_unref(n->csp);
    n->csp   = NULL;
    n->raw.n = 0;
    n->total = n->got = 0;
    n->status         = 0;
    n->ready = n->done = n->login = false;
    n->p->nav                     = NULL;
    nav_start(n);
}

/**
 * Tell whether m is in a NULL-terminated list of names.
 * @param m (Str)
 * @param l (const char* const*)
 * @return (bool)
 */
static bool is_one_of(Str m, const char* const* l) {
    for (; *l; l++)
        if (str_eq(m, str_c(*l)))
            return true;
    return false;
}

/**
 * What to make of a MIME type. -1: hand it to the downloads.
 * @param m (Str)
 * @return (int)
 */
static int kind_of(Str m) {
    static const char *const html[]       = {"text/html", NULL},
                             *const xml[] = {"application/xhtml+xml", "text/xml", "application/xml",
                                             "image/svg+xml", NULL},
                             *const img[] = {"image/png",    "image/jpeg",
                                             "image/gif",    "image/webp",
                                             "image/avif",   "image/bmp",
                                             "image/x-icon", "image/vnd.microsoft.icon",
                                             "image/apng",   NULL},
                             *const text[] = {"application/json",         "application/javascript",
                                              "application/x-javascript", "application/ecmascript",
                                              "text/javascript",          NULL};
    if (is_one_of(m, html) || !m.n)
        return DOC_HTML;
    if (is_one_of(m, xml) || (str_ends(m, S("+xml")) && !str_starts(m, S("image/"))))
        return DOC_XML;
    if (is_one_of(m, img))
        return DOC_IMAGE;
    if (str_starts(m, S("text/")) || is_one_of(m, text) || str_ends(m, S("+json")))
        return DOC_TEXT;
    if (str_eq(m, S("application/pdf")))
        return DOC_PDF;
    return -1;
}

/**
 * Tell whether an answer says it is of a type that no document can show.
 * @param h (const Headers*)
 * @return (bool)
 */
bool nav_unshowable(const Headers* h) {
    Str type       = {0};
    const bool raw = str_ieq(str_trim(headers_get(h, S("x-content-type-options"))), S("nosniff"));
    resp_type(h, &type);
    const bool is = type.n && kind_of(net_mime_sniff(type, S(""), raw, NULL)) < 0;
    drop_own(&type);
    return is;
}

/**
 * Tell whether a document is what a short link showed in a tab, which is not told who came.
 * @param v (const View*)
 * @return (bool)
 */
static bool counts_visit(const View* v) { return !v->p->parent && url_is_short(&v->url); }

/**
 * document.referrer: what the request was allowed to say (Referrer Policy, "determine request's
 * referrer").
 * @param v (View*)
 * @param n (const Nav*)
 * @return (void)
 */
void nav_say_referrer(View* v, const Nav* n) {
    Url r;
    if (!n->referrer.n || !url_parse(n->referrer, NULL, &r))
        return;
    Str p = n->policy;
    ptrdiff_t comma;
    while ((comma = str_find_ch(p, ',')) >= 0)
        p = str_sub(p, (size_t)comma + 1, p.n);
    p                   = str_trim(p);
    const bool discreet = page_discreet(v->p, v->url.href);
    if (discreet)
        p = counts_visit(v) ? S("no-referrer") : referrer_policy_cut(p, &r, &v->url);
    bool same = url_same_origin(&r, &v->url),
         down = str_eq(r.scheme, S("https")) && str_eq(v->url.scheme, S("http"));
    int say;
    if (str_eq(p, S("no-referrer")))
        say = 0;
    else if (str_eq(p, S("unsafe-url")))
        say = 2;
    else if (str_eq(p, S("origin")))
        say = 1;
    else if (str_eq(p, S("same-origin")))
        say = same ? 2 : 0;
    else if (str_eq(p, S("strict-origin")))
        say = down ? 0 : 1;
    else if (str_eq(p, S("no-referrer-when-downgrade")))
        say = down ? 0 : 2;
    else if (str_eq(p, S("origin-when-cross-origin")))
        say = same ? 2 : 1;
    else
        say = same || v->url.opaque_path ? 2 : down ? 0 : 1;
    Buf b = {0};
    if (say == 1) {
        url_origin(&r, &b);
        buf_putc(&b, '/');
    } else if (say == 2) {
        url_set(&r, URL_HASH, S(""));
        url_set(&r, URL_USERNAME, S(""));
        url_set(&r, URL_PASSWORD, S(""));
        buf_puts(&b, r.href);
    }
    set_own(&v->referrer, b.n ? buf_str(&b) : S(""));
    buf_free(&b);
    url_free(&r);
}

typedef struct {
    Str mime;
    Buf html;
    int kind;
    bool failed;
    bool internal;
    bool local;
    bool built;
    bool plain_error;
    bool blank;
    bool srcdoc;
    bool made;
    bool foreign;
} Incoming;

/**
 * Decide what document a navigation gives; the caller frees c->html.
 * @param n (Nav*)
 * @param url (Str)
 * @param c (Incoming*)
 * @return (void)
 */
static void choose_content(Nav* n, Str url, Incoming* c) {
    Page* p   = n->p;
    *c        = (Incoming){.mime = S("text/html"), .kind = DOC_HTML, .local = n->has_html};
    c->failed = n->err.p && !n->raw.n;
    if (c->failed) {
        c->local = true;
        c->built = p->parent ? root_of(p)->h.build_page && str_starts(n->err, S("danger: "))
                             : p->h.build_page != NULL;
        if (!c->built && !p->parent && p->h.error_page)
            p->h.error_page(p->h.ud, url, n->err, &c->html);
        else
            c->plain_error = !c->built;
        return;
    }
    if (n->has_html)
        return;
    if (url_internal(url)) {
        c->internal = c->local = true;
        c->built               = p->h.build_page != NULL;
        if (!c->built && (!p->h.internal_page || !p->h.internal_page(p->h.ud, url, &c->html)))
            c->html.n = 0;
        return;
    }
    if (str_starts(url, S("about:"))) {
        c->local = true;
        return;
    }
    c->mime = net_mime_sniff(n->type, buf_str(&n->raw), n->nosniff, NULL);
    if (str_eq(n->type, S("text/x-directory")) && str_starts(url, S("file:"))) {
        c->kind = DOC_DIR;
        c->mime = S("text/html");
    } else
        c->kind = kind_of(c->mime);
}

/**
 * Drop a navigation whose content no document can show and hand its URL to the host.
 * @param n (Nav*)
 * @param url (Str)
 * @return (void)
 */
static void download_instead(Nav* n, Str url) {
    Page* p  = n->p;
    p->nav   = NULL;
    n->saved = true;
    nav_drop(n);
    host_download(p, url, S(""), n->site);
    if (!p->dead)
        page_loading(p, false, 1);
}

/**
 * Hand an answer that no document can show to the host, once enough of it is there to tell.
 * @param n (Nav*) in one of its callbacks
 * @return (bool) true: the navigation is over and may be freed
 */
static bool answer_taken(Nav* n) {
    Page* p = n->p;
    if (n->dead || n->committed || n->login || !n->r || p->nav != n || !n->status)
        return false;
    Incoming c = {.kind = DOC_HTML};
    choose_content(n, n->final_url.p ? n->final_url : n->url, &c);
    buf_free(&c.html);
    if (c.kind >= 0)
        return false;
    engine_enter(p->b);
    const bool took = give_answer(n);
    if (took) {
        p->nav   = NULL;
        n->saved = true;
        nav_drop(n);
        if (!p->dead)
            page_loading(p, false, 1);
    }
    engine_leave(p->b);
    return took;
}

/**
 * Refuse a data: address in a tab: such a page is good for nothing but posing as something else.
 * @param n (Nav*)
 * @return (void)
 */
static void refuse_data(Nav* n) {
    Page* p = n->p;
    page_console(p, 3, S("Not allowed to navigate the top frame to a data: address"), S(""), 0);
    if (p->nav == n)
        p->nav = NULL;
    nav_drop(n);
    page_loading(p, false, 1);
}

/**
 * Fire pageswap at the old document.
 * @param n (Nav*)
 * @return (void)
 */
static void tell_swap(Nav* n) {
    static const u8 types[] = {[HIST_PUSH]     = NAVIGATE_PUSH,
                               [HIST_REPLACE]  = NAVIGATE_REPLACE,
                               [HIST_TRAVERSE] = NAVIGATE_TRAVERSE,
                               [HIST_RELOAD]   = NAVIGATE_RELOAD};
    Page* p                 = n->p;
    const bool back = n->mode == HIST_TRAVERSE, stays = back || n->mode == HIST_RELOAD;
    if (back && (n->entry < 0 || (size_t)n->entry >= p->hist.n))
        return;
    Url u = {0};
    if (!url_parse(n->final_url.p ? n->final_url : n->url, NULL, &u))
        return;
    Site* site   = site_of_url(&u);
    const Swap s = {.type        = types[n->mode],
                    .by_page     = back || n->from_web,
                    .same_origin = !n->crossed && site_same(site, p->v->site),
                    .entry       = n->entry,
                    .url         = u.href};
    swap_out(p, &s, stays ? NULL : &n->key, stays ? NULL : &n->id);
    site_unref(site);
    url_free(&u);
}

/**
 * Say goodbye to the old document; its scripts may do anything, even close the tab.
 * @param n (Nav*)
 * @return (bool) false when the navigation is off
 */
bool nav_leave(Nav* n) {
    Page* p = n->p;
    if (!n->given)
        history_save_scroll(p);
    bool back = n->mode == HIST_PUSH || n->mode == HIST_TRAVERSE;
    if (n->mode != HIST_RELOAD)
        formstate_save(p);
    if (n->mode != HIST_TRAVERSE || n->entry != p->cur) {
        tell_swap(n);
        if (p->dead || n->dead || p->nav != n) {
            if (!p->dead)
                swap_stays(p);
            return false;
        }
        bfcache_leave(p, back);
    }
    const bool on = !p->dead && !n->dead && p->nav == n;
    if (!on && !p->dead) {
        bfcache_stay(p);
        swap_stays(p);
    }
    return on;
}

/**
 * Get the site of the new document; the caller has a reference.
 * @param n (const Nav*)
 * @param c (const Incoming*)
 * @param u (const Url*)
 * @return (Site*)
 */
static Site* site_for(const Nav* n, const Incoming* c, const Url* u) {
    if (c->failed || c->internal || c->kind == DOC_PDF || sandboxed(n->p, SB_SAME_ORIGIN))
        return site_opaque();
    if (!c->blank && !c->srcdoc && !n->goes_on)
        return site_of_url(u);
    return n->site ? site_ref(n->site) : site_opaque();
}

/**
 * Tell whether another origin than that of the new document had a part in the move.
 * @param n (const Nav*)
 * @param site (const Site*)
 * @return (bool)
 */
static bool is_foreign(const Nav* n, const Site* site) {
    const Page* p = n->p;
    if (n->crossed)
        return true;
    if (n->mode == HIST_TRAVERSE)
        return n->entry >= 0 && (size_t)n->entry < p->hist.n && p->hist.p[n->entry].foreign;
    return n->mode != HIST_RELOAD && (!n->site || !site_same(n->site, site));
}

/**
 * Forget the name that scripts gave a tab when it goes to another site, unless it has an opener.
 * @param p (Page*) with the document it leaves
 * @param to (const Url*)
 * @return (void)
 */
void page_leave_name(Page* p, const Url* to) {
    const Url* from = p->v->initial ? waking_from(p) : &p->v->url;
    if (!p->parent && !p->opener && from && !url_same_site(from, to))
        drop_own(&p->name);
}

/**
 * Put a new view for the navigation in the place of the old one, which is dropped.
 * @param n (Nav*)
 * @param c (Incoming*) gets blank, srcdoc, made and foreign
 * @param url (Str)
 * @return (View*)
 */
static View* replace_view(Nav* n, Incoming* c, Str url) {
    Page* p           = n->p;
    Str flags         = {0};
    const u32 old_csp = p->csp_sandbox;
    if (!p->parent && !n->from_web && !n->site && !n->given &&
        (n->mode == HIST_PUSH || n->mode == HIST_REPLACE))
        p->sandbox = 0;
    p->csp_sandbox = 0;
    Url u          = {0};
    if (!url_parse(url, NULL, &u))
        url_parse(S("about:blank"), NULL, &u);
    c->blank  = !c->failed && !c->internal && !n->has_html && str_starts(u.href, S("about:"));
    c->srcdoc = n->has_html && str_starts(u.href, S("about:srcdoc"));
    c->made   = c->blank || c->srcdoc || n->goes_on || str_eq(u.scheme, S("data")) ||
                str_eq(u.scheme, S("blob"));
    if (!c->failed && csp_sandbox(c->made ? n->creator_csp : n->csp, &flags))
        p->csp_sandbox = sandbox_parse(flags);
    Site* site = site_for(n, c, &u);
    View *old = p->v, *v = view_new(p, u.href, site, (DocKind)c->kind, n->base);
    c->foreign = is_foreign(n, site);
    if (old->activation != 0 && !c->foreign && site_same(old->site, site))
        v->activation = ACTIVATION_USED;
    site_unref(site);
    if (!n->held || !p->b->apart)
        page_leave_name(p, &u);
    url_free(&u);
    if (old->may_rest)
        bfcache_put(p, old_csp);
    else
        view_drop(old);
    p->v = v;
    swap_in(p);
    mask_draw(p);
    return v;
}

/**
 * Tell what is nearer than where a document came from.
 * @param n (const Nav*)
 * @param c (const Incoming*)
 * @param made (bool) it was made on this computer, by who navigated here
 * @return (u8) NEAR_ bits
 */
static u8 beyond_of(const Nav* n, const Incoming* c, bool made) {
    if (c->blank && !n->from_web && !n->site)
        return 0;
    return made ? n->creator_beyond : n->beyond;
}

/**
 * Tell what a server has answered for the document of a page.
 * @param p (const Page*) not far
 * @return (int) the status of HTTP; 0: none, as for a file
 */
int page_answered(const Page* p) { return p && !p->dead && !p->far ? p->v->nav_res.status : 0; }

/**
 * Give a new view what the navigation knows: timing, policies, referrer and content type.
 * @param v (View*)
 * @param n (Nav*)
 * @param c (const Incoming*)
 * @return (void)
 */
static void describe_view(View* v, Nav* n, const Incoming* c) {
    v->internal     = c->internal;
    v->is_error     = c->failed;
    v->no_store     = n->no_store;
    v->nav_res      = (WebResource){.start        = n->t0 ? n->t0 : now_ms(),
                                    .headers      = n->t_headers ? n->t_headers : now_ms(),
                                    .initiator    = "navigation",
                                    .protocol     = str_c(n->protocol),
                                    .status       = n->status,
                                    .content_type = c->kind == DOC_HTML ? S("text/html") : S(""),
                                    .encoded      = (u64)n->got,
                                    .decoded      = (u64)n->got};
    v->hard         = n->mode == HIST_RELOAD && n->cache == CACHE_RELOAD;
    v->nav_type     = n->mode == HIST_TRAVERSE ? 2 : n->mode == HIST_RELOAD ? 1 : 0;
    const bool made = v->made = c->made && !c->failed;
    if (!c->failed && !c->internal)
        v->csp = page_acts(v->p)->no_csp ? NULL : csp_ref(made ? n->creator_csp : n->csp);
    if (str_starts(v->url.scheme, S("http")) || made)
        v->beyond = beyond_of(n, c, made);
    if (!made || n->goes_on)
        set_own(&v->features, n->features);
    v->site_keyed = made ? n->creator_keyed : n->site_keyed && !c->failed;
    v->nav        = n;
    n->v          = v;
    n->committed  = true;
    nav_say_referrer(v, n);
    set_own(&v->policy, n->doc_policy);
    v->isolates = made ? n->creator_isolates : n->isolates;
    v->embed    = made ? n->creator_embed : n->embed;
    v->bare     = n->bare;
    set_own(&v->doc->content_type, c->mime);
    if (c->srcdoc)
        v->doc->mode_locked = true;
    if (c->kind == DOC_XML && str_eq(c->mime, S("application/xhtml+xml")))
        v->doc->is_xhtml = true;
}

/**
 * Mark the input of a view as whole and as UTF-8.
 * @param v (View*)
 * @param n (Nav*)
 * @return (void)
 */
static void end_input(View* v, Nav* n) {
    n->done = true;
    v->eof  = true;
    v->enc  = "UTF-8";
    set_own(&v->doc->encoding, S("UTF-8"));
}

/**
 * Give a view the text that is at hand; an image comes again, from the cache, through its <img>.
 * @param v (View*)
 * @param n (Nav*)
 * @param c (const Incoming*)
 * @return (void)
 */
static void set_input(View* v, Nav* n, const Incoming* c) {
    if (c->local) {
        if (c->failed || c->internal)
            buf_puts(&v->in, buf_str(&c->html));
        else if (n->has_html)
            buf_puts(&v->in, n->html);
        n->tentative = false;
        end_input(v, n);
    }
    if (c->kind == DOC_IMAGE) {
        if (n->r) {
            net_cancel(n->r);
            n->r = NULL;
        }
        end_input(v, n);
    }
}

/**
 * Tell whether scripts can run in a new document. Where a tool has switched off those of the page,
 * its own still do.
 * @param v (const View*)
 * @param kind (DocKind)
 * @return (bool)
 */
static bool has_window(const View* v, DocKind kind) {
    return v->scripting || (kind != DOC_PDF && page_acts(v->p)->no_scripts);
}

/**
 * Make the HTML parser and the realm of a view, or build the document when no parser is needed.
 * @param v (View*)
 * @param n (Nav*)
 * @param c (const Incoming*)
 * @param url (Str)
 * @param old (View*) the view before; its window goes on in v if it was an initial document
 * @return (void)
 */
static void start_document(View* v, Nav* n, const Incoming* c, Str url, View* old) {
    Page* p = n->p;
    if (c->kind == DOC_HTML && !c->built && !c->plain_error) {
        HtmlParserHooks h;
        parser_hooks(v, &h);
        v->hp = html_parser_new(v->doc, &h, v->scripting);
    }
    if (has_window(v, c->kind)) {
        if (old->initial && !c->blank && site_same(old->site, v->site) && old->bare == v->bare &&
            old->web && web_window_fits(old->web))
            view_take_window(v, old);
        view_web(v);
        if (v->web && !c->failed && !c->internal)
            web_sw_landed(v->web, str_c(n->client), p->parent ? p->parent->v->web : NULL,
                          n->cache == CACHE_RELOAD);
    }
    PageHost* h = &root_of(p)->h;
    if (c->built)
        h->build_page(h->ud, p, v->doc, url, c->failed ? n->err : S(""));
    else if (c->plain_error)
        view_doc_error(v);
    else if (c->kind == DOC_IMAGE)
        view_doc_image(v);
    else {
        if (c->kind == DOC_PDF)
            view_doc_pdf(v);
        return;
    }
    v->stage = ST_DEFER;
    view_set_ready(v, "interactive");
}

/**
 * Tell a window that its document has been left, unless it rests.
 * @param old (View*)
 * @return (void)
 */
static void leave_window(View* old) {
    if (old->web && !old->resting)
        web_window_left(old->web);
}

/**
 * Give the document to a process of its own.
 * @param p (Page*)
 * @param n (Nav*)
 * @param old (View*)
 * @return (void)
 */
static void commit_far(Page* p, Nav* n, View* old) {
    View* v  = p->v;
    v->nav   = NULL;
    v->eof   = true;
    v->stage = ST_LOADED;
    v->ready = "complete";
    leave_window(old);
    page_url_changed(p);
    if (!p->dead)
        far_commit(p, n);
    nav_drop(n);
}

/**
 * Have a document that has just come refresh itself, tell its address and read what is there.
 * @param v (View*)
 * @param n (Nav*)
 * @param local (bool) its text did not come from the network
 * @return (void)
 */
static void begin_view(View* v, Nav* n, bool local) {
    Page* p = v->p;
    if (live(v))
        view_refresh(v, n->refresh);
    page_url_changed(p);
    if (!local && live(v))
        nav_feed(n);
    page_mark_dirty(p);
}

/**
 * Replace the document of the page by what the navigation brought, or drop the navigation.
 * @param n (Nav*) raw and the headers are complete enough to tell the kind of document
 * @return (void)
 */
static void commit(Nav* n) {
    Page* p = n->p;
    if ((!n->given && login_ask(n)) || away_commit(n))
        return;
    Str url = n->final_url.p ? n->final_url : n->url;
    Incoming c;
    choose_content(n, url, &c);
    if (c.kind < 0) {
        download_instead(n, url);
        return;
    }
    const bool data = n->from_web && !p->parent && !c.failed && str_starts(url, S("data:"));
    if (data)
        refuse_data(n);
    if (data || p->dead || !nav_leave(n)) {
        buf_free(&c.html);
        return;
    }
    p->nav = NULL;
    away_end(p);
    if (!is_inner(p))
        prof_mark(MARK_COMMIT);

    View *old = p->v, *v = replace_view(n, &c, url);
    const bool far = !c.failed && !c.local && far_wants(p, &v->url, c.kind);
    if (far)
        v->scripting = false;
    if (!far || (p->far && p->far->spent))
        far_drop(p);
    describe_view(v, n, &c);
    nav_keep_sites(n, old, v);
    history_commit(p, n, v);
    if (n->mode != HIST_RELOAD)
        page_entry(p)->foreign = c.foreign;
    if (far) {
        commit_far(p, n, old);
        buf_free(&c.html);
        return;
    }
    set_input(v, n, &c);
    buf_free(&c.html);
    if (!c.failed && c.kind == DOC_HTML)
        preload_header(v, n->link);
    start_document(v, n, &c, url, old);
    if (v->web)
        leave_window(old);
    v->force       = true;
    v->title_dirty = true;
    begin_view(v, n, c.local);
}

/**
 * Return the fallback encoding: that of a same-origin parent, else windows-1252.
 * @param v (const View*)
 * @return (const char*)
 */
static const char* frame_encoding(const View* v) {
    const View* o = v->p->parent ? v->p->parent->v : NULL;
    return o && o->enc && site_same(o->site, v->site) && !str_starts(str_c(o->enc), S("UTF-16"))
               ? o->enc
               : "windows-1252";
}

/**
 * Take the bytes of a document that has no parser; false: it has one.
 * @param n (Nav*)
 * @return (bool)
 */
static bool feed_whole(Nav* n) {
    View* v = n->v;
    if (v->kind == DOC_PDF && n->done && !v->eof) {
        pdf_view_load(v, &n->raw, n->err.p != NULL);
        v->eof   = true;
        v->stage = ST_DEFER;
        view_set_ready(v, "interactive");
    }
    return v->kind == DOC_PDF || v->kind == DOC_IMAGE;
}

/**
 * Decodes new bytes into the parser's input.
 * @param n (Nav*)
 * @return (void)
 */
void nav_feed(Nav* n) {
    View* v = n->v;
    if (!live(v) || feed_whole(n))
        return;
    if (!n->enc) {
        Str head = str_sub(buf_str(&n->raw), 0, 1024);
        bool bom = str_starts(head, S("\xEF\xBB\xBF")) || str_starts(head, S("\xFE\xFF")) ||
                   str_starts(head, S("\xFF\xFE"));
        const bool plain =
            v->kind == DOC_DIR || (v->kind == DOC_TEXT && !bom && !enc_of_type(n->type));
        n->enc       = v->kind == DOC_XML ? enc_sniff_xml(head, n->type)
                       : plain            ? "UTF-8"
                                          : enc_sniff_html_or(head, n->type, frame_encoding(v));
        v->tentative = n->tentative = v->kind == DOC_HTML && !bom && !enc_of_type(n->type);
    }
    if (!n->dec) {
        n->dec = enc_decoder_new(n->enc, false, false);
        v->enc = n->enc;
        set_own(&v->doc->encoding, str_c(n->enc));
    }
    Str fresh = str_sub(buf_str(&n->raw), n->fed, n->raw.n);
    bool last = n->done && !v->eof;
    if (!fresh.n && !last)
        return;
    if (v->at > (1u << 16) && v->at * 2 > v->in.n) {
        memmove(v->in.p, v->in.p + v->at, v->in.n - v->at);
        v->in.n -= v->at;
        v->scan = v->scan > v->at ? v->scan - v->at : 0;
        v->at   = 0;
    }
    if (v->kind == DOC_DIR)
        buf_puts(&v->in, fresh);
    else
        enc_decode(n->dec, fresh, last, &v->in);
    n->fed = n->raw.n;
    if (n->tentative && n->raw.n > (8u << 20))
        n->tentative = v->tentative = false;
    if (!n->tentative)
        n->raw.n = n->fed = 0;
    if (last)
        v->eof = true;
}

/**
 * Parse the same response again as a new document, with an encoding now known.
 * @param v (View*)
 * @param enc (const char*)
 * @return (void)
 */
void nav_restart(View* v, const char* enc) {
    Nav* n  = v->nav;
    Page* p = v->p;
    if (!n || !n->tentative)
        return;
    v->nav  = NULL;
    View* w = view_new(p, v->url.href, v->site, v->kind, (Str){0});
    set_own(&w->referrer, v->referrer);
    set_own(&w->policy, v->policy);
    set_own(&w->doc->content_type, v->doc->content_type);
    w->csp      = csp_ref(v->made ? n->creator_csp : n->csp);
    w->made     = v->made;
    w->no_store = v->no_store;
    w->hard     = v->hard;
    w->nav_type = v->nav_type;
    w->nav_res  = v->nav_res;
    set_own(&w->features, v->features);
    w->beyond     = v->beyond;
    w->isolates   = v->isolates;
    w->embed      = v->embed;
    w->bare       = v->bare;
    w->site_keyed = v->site_keyed;
    w->activation = v->activation;
    w->arrived    = v->arrived;
    w->came       = v->came;
    v->arrived    = NULL;
    v->came.url = v->came.key = v->came.id = (Str){0};
    view_drop(v);
    p->v               = w;
    page_entry(p)->doc = w->id;
    w->nav             = n;
    n->v               = w;
    n->enc             = enc;
    n->tentative       = false;
    n->fed             = 0;
    if (n->dec)
        enc_decoder_free(n->dec);
    n->dec = NULL;
    HtmlParserHooks h;
    parser_hooks(w, &h);
    w->hp = html_parser_new(w->doc, &h, w->scripting);
    if (has_window(w, DOC_HTML))
        view_web(w);
    nav_feed(n);
}

/**
 * Return when a navigation can commit: 1 KB is best to tell type and encoding, but what a slow
 * server has sent of an HTML document shows after a moment.
 * @param n (const Nav*) or NULL
 * @return (f64) in now_ms() time, 0 for now, INFINITY when more has to come
 */
f64 nav_due(const Nav* n) {
    if (!n || n->ready)
        return n ? 0 : INFINITY;
    bool html = n->raw.n && str_ieq(str_sub(n->type, 0, 9), S("text/html"));
    return html ? n->t_headers + 200 : INFINITY;
}

/**
 * Commit the navigation of a page if it is ready and feed its parser; true if committed or dead.
 * @param p (Page*)
 * @return (bool)
 */
static bool nav_turn(Page* p) {
    bool did = false;
    if (nav_due(p->nav) <= now_ms()) {
        engine_task(p->b);
        commit(p->nav);
        did = true;
    }
    if (p->dead)
        return true;
    Nav* n = p->v->nav;
    if (n && n->committed && !n->dead) {
        nav_feed(n);
        if (n->done && (p->v->eof || p->v->kind == DOC_IMAGE)) {
            if (!n->tentative || p->v->stage != ST_PARSING) {
                p->v->nav = NULL;
                nav_drop(n);
            }
        }
    }
    return did;
}

/**
 * Advance the navigations of a tab and its frames; true when one was committed.
 * @param top (Page*)
 * @return (bool)
 */
bool navs_run(Page* top) {
    ViewList vs = {0};
    views_of(top, &vs);
    bool did = false;
    for (size_t i = 0; i < vs.n; i++)
        if (!vs.p[i]->dead && !vs.p[i]->p->dead)
            did |= nav_turn(vs.p[i]->p);
    vec_free(&vs);
    return did;
}

/**
 * Tell whether the user has just done something in a page that no other window was opened for.
 * @param from (Page*)
 * @return (bool)
 */
static bool user_acted(Page* from) {
    const f64 at = page_last_activation(from);
    return at > 0 && now_ms() - at < 5000;
}

/**
 * Tell whether a document in a tab that a page makes itself, as at about:blank, is isolated like
 * that page.
 * @param from (Page*)
 * @return (bool)
 */
static bool isolates_too(Page* from) {
    return page_isolated(from) && site_same(from->v->site, top_of(from)->v->site);
}

/**
 * Say whose origin and policies a document gets that no server sends.
 * @param n (Nav*)
 * @param site (Site*) or NULL
 * @param csp (Csp*) or NULL
 * @return (void)
 */
void nav_like(Nav* n, Site* site, Csp* csp) {
    site_unref(n->site);
    csp_unref(n->creator_csp);
    n->site        = site ? site_ref(site) : NULL;
    n->creator_csp = csp_ref(csp);
}

/**
 * Record who asked for a navigation: origin, policies, referrer and base URL.
 * @param n (Nav*)
 * @param from (Page*)
 * @return (void)
 */
static void set_initiator(Nav* n, Page* from) {
    if (!from)
        return;
    nav_like(n, from->v->site, from->v->csp);
    n->creator_keyed    = from->v->site_keyed;
    n->internal_ok      = from->v->internal;
    n->from_web         = !from->v->internal;
    n->by_user          = user_acted(from) || n->p->clicked;
    n->creator_beyond   = from->v->beyond;
    n->creator_embed    = (u8)page_embeds(from);
    n->creator_isolates = isolates_too(from);
    set_own(&n->policy, from->v->policy);
    if (str_starts(from->v->url.scheme, S("http")))
        set_own(&n->referrer, from->v->url.href);
    if (about_blank(n->url))
        set_own(&n->base, from->v->doc->base_url);
}

/**
 * Tell whether b has a fragment and is the URL a apart from that.
 * @param a (Str)
 * @param b (Str)
 * @return (bool)
 */
static bool same_but_fragment(Str a, Str b) {
    ptrdiff_t x = str_find_ch(a, '#'), y = str_find_ch(b, '#');
    return y >= 0 && str_eq(str_sub(a, 0, x < 0 ? a.n : (size_t)x), str_sub(b, 0, (size_t)y));
}

/**
 * Run a javascript: URL in p if `from` may; a string result becomes the document.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @return (void)
 */
static void run_javascript(Page* p, Page* from, Str url) {
    if (from && (from->dead || !from->v->scripting || !page_same_origin(p, from)))
        return;
    Web* w = p->v->scripting ? page_web(p) : NULL;
    if (!w)
        return;
    Buf src = {0}, code = {0};
    if (from && !web_trusted_url(page_web(from), str_sub(url, 11, url.n), &code)) {
        buf_free(&code);
        return;
    }
    url_percent_decode(from ? buf_str(&code) : str_sub(url, 11, url.n), &src);
    buf_free(&code);
    if (p->dead || !p->v->scripting || page_web(p) != w) {
        buf_free(&src);
        return;
    }
    if (!page_csp_inline(from ? from : p, CSP_INLINE_NAVIGATION, NULL, buf_str(&src))) {
        buf_free(&src);
        return;
    }
    JSContext* cx = web_context(w);
    View* v       = p->v;
    JSValue r     = js_eval(cx, buf_str(&src), v->url.href, 1, JS_EVAL_SCRIPT);
    buf_free(&src);
    if (js_is_exception(r)) {
        if (js_has_exception(cx))
            web_dispatch_error(w, js_take_exception(cx));
    } else if (js_is_string(r) && live(v)) {
        Arena a = {0};
        Nav* n  = nav_html(p, js_to_str(cx, r, &a), v->doc->base_url);
        set_own(&n->url, v->url.href);
        n->mode = HIST_REPLACE;
        nav_like(n, v->site, v->csp);
        n->goes_on          = true;
        n->creator_beyond   = v->beyond;
        n->creator_embed    = v->embed;
        n->creator_keyed    = v->site_keyed;
        n->creator_isolates = v->isolates;
        set_own(&n->doc_policy, v->policy);
        set_own(&n->features, v->features);
        nav_start(n);
        arena_free(&a);
    }
    if (live(v) && v->web == w)
        web_microtasks(w);
}

/**
 * Task: run the javascript: URL in its string.
 * @param v (View*)
 * @param t (Task*)
 * @return (void)
 */
static void js_task(View* v, Task* t) { run_javascript(v->p, v->p, t->s); }

/**
 * Create a navigation to a document given as HTML; an empty base_url means about:blank.
 * @param p (Page*)
 * @param html (Str)
 * @param base_url (Str)
 * @return (Nav*)
 */
Nav* nav_html(Page* p, Str html, Str base_url) {
    Nav* n      = nav_new(p, base_url.n ? base_url : S("about:blank"));
    n->has_html = true;
    n->html     = own(html.p ? html : S(""));
    return n;
}

/**
 * The host acts for the user, so it is not held to what a document may do: links that must not
 * reach it are stopped here.
 * @param v (const View*)
 * @param url (Str)
 * @return (bool)
 */
bool link_opens(const View* v, Str url) {
    if (v->internal)
        return true;
    if (url_internal(url))
        return false;
    return !str_starts(url, S("file:")) || str_eq(v->url.scheme, S("file"));
}

/**
 * Tell whether url stays on the site p shows: same scheme and registrable domain.
 * @param p (const Page*)
 * @param url (Str)
 * @return (bool)
 */
static bool near_site(const Page* p, Str url) {
    Url u = {0};
    if (!url_parse(url, NULL, &u))
        return false;
    Str a = psl_registrable_domain(u.host), b = psl_registrable_domain(p->v->url.host);
    bool same = str_eq(u.scheme, p->v->url.scheme) &&
                (str_eq(u.host, p->v->url.host) || (a.n && str_eq(a, b)));
    url_free(&u);
    return same;
}

/**
 * HTML, "allowed by sandboxing to navigate", and for frames what browsers do beyond it: only the
 * documents around a frame may send it elsewhere.
 * @param from (Page*)
 * @param p (Page*)
 * @param url (Str)
 * @return (bool)
 */
static bool may_navigate(Page* from, Page* p, Str url) {
    if (from == p)
        return true;
    for (Page* q = p->parent; q; q = q->parent)
        if (q == from)
            return true;
    if (!p->parent) {
        if (top_of(from) == p) {
            f64 at = page_last_activation(from);
            if (page_in_sandbox(from))
                return !sandboxed(from, SB_TOP) ||
                       (!sandboxed(from, SB_TOP_USER) && at > 0 && now_ms() - at < 5000);
            return at != 0 || page_same_origin(from, p) || near_site(p, url);
        }
        if (p->v->initial && !p->opener)
            return true;
        if (page_in_sandbox(from) && p->opener != from)
            return false;
        return p->opener == from || from->opener == p || top_of(from)->opener == p ||
               (p->opener && top_of(p->opener) == top_of(from)) || page_same_origin(from, p);
    }
    if (page_in_sandbox(from))
        return false;
    for (Page* q = p; q; q = q->parent)
        if (page_same_origin(from, q))
            return true;
    return top_of(from) != top_of(p) && may_navigate(from, top_of(p), url);
}

/**
 * Tell whether script of `from` may navigate p to url; true when either is gone.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @return (bool)
 */
bool page_may_navigate(Page* p, Page* from, Str url) {
    return !p || p->dead || !from || from->dead || may_navigate(from, p, url);
}

/**
 * Make a navigation that shows an error, in the place of the one under way.
 * @param n (Nav*)
 * @param err (Str)
 * @return (void)
 */
static void nav_fail(Nav* n, Str err) {
    Page* p = n->p;
    n->done = n->ready = true;
    n->err             = own(err);
    if (p->nav)
        nav_drop(p->nav);
    p->nav = n;
}

/**
 * Show in the place of a document that it was stopped because its layout did not come to an end.
 * @param p (Page*)
 * @return (void)
 */
void nav_stuck(Page* p) {
    Nav* n  = nav_new(p, p->v->url.href);
    n->mode = HIST_RELOAD;
    nav_fail(n, S("stuck: the layout of the page was stopped"));
}

/**
 * Show in the place of a document that its process has ended.
 * @param p (Page*)
 * @return (void)
 */
void nav_crashed(Page* p) {
    engine_enter(p->b);
    Nav* n  = nav_new(p, p->v->url.href);
    n->mode = HIST_RELOAD;
    page_loading(p, true, 0.1f);
    nav_fail(n, S("crash: the process of the page has ended"));
    engine_leave(p->b);
}

/**
 * Go where the document of a page wants, which lives in another process.
 * @param p (Page*)
 * @param url (Str) checked
 * @param method (Str)
 * @param type (Str)
 * @param body (Str)
 * @param from (FarOrigin)
 * @return (void)
 */
void nav_far(Page* p, Str url, Str method, Str type, Str body, FarOrigin from) {
    Url u;
    Page* by = from.by ? from.by : p;
    if (nav_is_users(p, by) || !url_parse(url, NULL, &u))
        return;
    engine_enter(p->b);
    const bool same = from.replace || p->v->initial || str_eq(p->v->url.href, u.href);
    nav_tidy(p, true, &u);
    if (!nav_outside(p, by, page_origin(by), u.href, 0)) {
        Nav* n  = nav_new(p, u.href);
        n->mode = same ? HIST_REPLACE : HIST_PUSH;
        n->held = from.held;
        set_initiator(n, by);
        n->by_user = from.by_user;
        if (method.n)
            set_own(&n->method, method);
        set_own(&n->ctype, type);
        set_own(&n->body, body);
        set_own(&n->referrer, from.referrer);
        set_own(&n->policy, from.policy);
        nav_start(n);
    }
    url_free(&u);
    engine_leave(p->b);
}

/**
 * Load a document whose answer comes from the browser without being asked for.
 * @param p (Page*)
 * @param url (Str)
 * @param referrer (Str) as document.referrer will have it
 * @param mode (HistMode)
 * @param anew (bool) nothing comes from the caches
 * @return (void)
 */
void nav_given(Page* p, Str url, Str referrer, HistMode mode, bool anew) {
    engine_enter(p->b);
    Nav* n   = nav_new(p, url);
    n->given = true;
    n->mode  = mode == HIST_PUSH ? HIST_REPLACE : mode;
    n->entry = p->cur;
    if (anew)
        n->cache = CACHE_RELOAD;
    set_own(&n->referrer, referrer);
    set_own(&n->policy, S("unsafe-url"));
    nav_start(n);
    engine_leave(p->b);
}

/**
 * Tell whether a script or link of a page may send another page to a URL; log a refusal.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @return (bool)
 */
static bool may_go(Page* p, Page* from, Str url) {
    if (url_internal(url) && !from->v->internal) {
        LOGW("engine", "blocked a link to %.*s", STR_ARG(url));
        return false;
    }
    if (!may_navigate(from, p, url)) {
        LOGW("engine", "a frame may not navigate that window");
        return false;
    }
    return true;
}

/**
 * Tell whether a tab is on its way to where the user sent it, and has not been touched since: a
 * page that goes somewhere every millisecond must not keep him.
 * @param p (const Page*)
 * @param from (Page*) whose script would end that, NULL for the host
 * @return (bool)
 */
bool nav_is_users(const Page* p, Page* from) {
    return from && p->nav && !p->nav->from_web && !p->nav->by_script && root_of(from) == p &&
           page_last_activation(from) < p->nav->made;
}

/**
 * Move within the document when only the fragment differs; end the navigation under way.
 * @param p (Page*)
 * @param from (Page*) or NULL
 * @param url (Str)
 * @param m (HistMode)
 * @return (bool) false when a document has to be loaded
 */
static bool go_to_fragment(Page* p, Page* from, Str url, HistMode m) {
    if (!same_but_fragment(p->v->url.href, url) || p->v->is_error || p->v->initial)
        return false;
    if (p->nav && !nav_is_users(p, from)) {
        nav_drop(p->nav);
        p->nav = NULL;
        if (p->v->stage == ST_LOADED)
            page_loading(p, false, 1);
    }
    if (p->far) {
        far_call(p, (FmCall){.what = FAR_FRAGMENT, .a = m == HIST_REPLACE, .text = url}, NULL, NULL,
                 0);
        return true;
    }
    const bool again = str_eq(p->v->url.href, url) && !p->pushes;
    Navigate ask     = {.type       = m == HIST_REPLACE || again ? NAVIGATE_REPLACE : NAVIGATE_PUSH,
                        .url        = url,
                        .same_doc   = true,
                        .can_cancel = true};
    if (navigation_ask(p, from, &ask))
        history_same_doc(p, url, ask.type == NAVIGATE_REPLACE, &ask.api);
    navigate_free(&ask);
    return true;
}

/**
 * Tell whether a frame that shows its srcdoc attribute is sent to it again.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @return (bool)
 */
static bool is_srcdoc_again(Page* p, Page* from, Str url) {
    return from && str_eq(url, S("about:srcdoc")) && str_eq(p->v->url.href, url) && p->parent &&
           p->frame_el && el_attr(p->frame_el, A_srcdoc) && page_same_origin(from, p->parent);
}

/**
 * Change http to https where the policy of the asking page wants it.
 * @param p (Page*)
 * @param from (Page*) or NULL
 * @param u (Url*)
 * @return (void)
 */
static void upgrade_url(Page* p, Page* from, Url* u) {
    Buf up = {0};
    if (from && (p->parent || str_eq(u->host, from->v->url.host)) &&
        csp_upgrade(from->v->csp, u->href, &up)) {
        url_free(u);
        url_parse(buf_str(&up), NULL, u);
    }
    buf_free(&up);
}

/**
 * Tell whether a link of an internal page only runs an action on that page: about:x?t=...
 * @param from (Str) URL of the page
 * @param to (Str)
 * @return (bool) then it is not worth a history entry
 */
static bool own_action(Str from, Str to) {
    ptrdiff_t q = url_internal(from) ? str_find(to, S("?t=")) : -1, f = str_find_ch(from, '?');
    return q > 0 && str_eq(str_sub(to, 0, (size_t)q), str_sub(from, 0, f < 0 ? from.n : (size_t)f));
}

/**
 * Say why a frame may not load a URL.
 * @param p (Page*) the frame
 * @param from (Page*) whose script or markup asked, or NULL
 * @param url (Str)
 * @return (Str) empty when it may
 */
static Str frame_barred(Page* p, Page* from, Str url) {
    const PageHost* h = &root_of(p)->h;
    if (from && live(p->parent->v) && !about_blank(url) &&
        !csp_url(p->parent->v, S("iframe"), url, NULL, false, S("")))
        return S("blocked: content security policy");
    if (from && from->v->web && !web_blob_url_mine(from->v->web, url))
        return S("blocked: made on the page of another site");
    if (h->block && h->block(h->ud, url, S("iframe")))
        return S("blocked: by the browser");
    return S("");
}

/**
 * Load a parsed URL in a page, unless the document in it stays.
 * @param p (Page*)
 * @param from (Page*) or NULL
 * @param u (Url*) may be changed
 * @param m (HistMode)
 * @return (void)
 */
static void go_to_url(Page* p, Page* from, Url* u, HistMode m) {
    if (p->away && away_goes(p, u->href, m))
        return;
    if (m == HIST_PUSH || m == HIST_REPLACE) {
        if (go_to_fragment(p, from, u->href, m))
            return;
        if (p->v->initial || (str_eq(p->v->url.href, u->href) && !p->pushes) ||
            own_action(p->v->url.href, u->href))
            m = HIST_REPLACE;
    }
    if (nav_is_users(p, from))
        return;
    if (is_srcdoc_again(p, from, u->href)) {
        frame_attr(p->parent->v, p->frame_el);
        return;
    }
    Navigate ask = {.type       = m == HIST_REPLACE ? NAVIGATE_REPLACE : NAVIGATE_PUSH,
                    .url        = u->href,
                    .can_cancel = true};
    if ((m == HIST_PUSH || m == HIST_REPLACE) && !navigation_ask(p, from, &ask)) {
        navigate_free(&ask);
        return;
    }
    if (!p->v->initial && !page_may_leave(p)) {
        navigate_free(&ask);
        if (!p->dead && p->v->stage == ST_LOADED && !p->nav)
            page_loading(p, false, 1);
        return;
    }
    if (p->dead) {
        navigate_free(&ask);
        return;
    }
    upgrade_url(p, from, u);
    Nav* n       = nav_new(p, u->href);
    n->mode      = m;
    n->api_state = ask.api;
    set_initiator(n, from);
    Str bar = p->parent ? frame_barred(p, from, u->href) : S("");
    if (bar.n)
        nav_fail(n, bar);
    else if (str_starts(n->url, S("about:srcdoc")))
        nav_fail(n, S("url: about:srcdoc is not an address"));
    else
        nav_start(n);
}

/**
 * Give up what a lazy frame was to load later: it goes elsewhere now.
 * @param p (Page*)
 * @return (void)
 */
static void forget_lazy(Page* p) {
    ElX* x = p->parent && p->frame_el ? elx(p->parent->v, p->frame_el, false) : NULL;
    if (x)
        x->frame_lazy = false;
}

/**
 * Send a page to a URL: run it if it is a script, move to a fragment or load a document.
 * @param p (Page*)
 * @param from (Page*) whose script or markup asked, NULL for the host
 * @param url (Str)
 * @param m (HistMode)
 * @return (void)
 */
void nav_go(Page* p, Page* from, Str url, HistMode m) {
    if (!p || p->dead || (from && p->v->in_unload))
        return;
    if (!from) {
        root_of(p)->declined = root_of(p)->go = 0;
        root_of(p)->go_set                    = false;
    }
    Url u = {0};
    if (!url_parse(url, NULL, &u)) {
        if (!from) {
            Nav* n  = nav_new(p, url);
            n->mode = m;
            nav_fail(n, S("url: not a valid address"));
        }
        return;
    }
    if (m == HIST_PUSH || m == HIST_REPLACE)
        nav_tidy(p, from != NULL, &u);
    if (from == p && p->v->is_error && str_eq(u.scheme, S("file")) &&
        str_eq(p->v->url.href, u.href)) {
        history_retry(p);
        url_free(&u);
        return;
    }
    if ((!from || may_go(p, from, u.href)) &&
        !nav_outside(p, from, from ? page_origin(from) : S(""), u.href, 0)) {
        if (!str_eq(u.scheme, S("javascript"))) {
            forget_lazy(p);
            go_to_url(p, from, &u, m);
        } else if (from == p)
            view_post(p->v, js_task, NULL, u.href, 0);
        else
            run_javascript(p, from, u.href);
    }
    url_free(&u);
}

/**
 * Send a page to where the user wants it, by a link of `from` if that is not NULL.
 * @param p (Page*)
 * @param from (Page*) or NULL
 * @param url (Str)
 * @return (void)
 */
static void led_to(Page* p, Page* from, Str url) {
    View* v    = from ? from->v : NULL;
    Str policy = v ? v->policy : S("");
    if (v)
        v->policy = S("no-referrer");
    nav_go(p, from, url, HIST_PUSH);
    if (v)
        v->policy = policy;
}

/**
 * Navigate for the user, from the address bar for example.
 * @param p (Page*)
 * @param url (Str)
 * @return (void)
 */
void page_navigate(Page* p, Str url) {
    if (!p || p->dead)
        return;
    Browser* b = p->b;
    engine_enter(b);
    if (!p->v->initial || p->nav || !p->opener || !str_eq(url, S("about:blank")))
        led_to(p, p->v->initial && str_starts(url, S("http")) ? b->leads : NULL, url);
    if (!p->dead && !p->nav && !p->loading) {
        p->loading = true;
        page_loading(p, false, 1);
    }
    engine_leave(b);
}

/**
 * Have the pages made from now on go where a link of `from` leads, until this is called with NULL:
 * the user chose the link, not the address, so its page is who asks for it.
 * @param b (Browser*)
 * @param from (Page*)
 * @return (void)
 */
void page_lead(Browser* b, Page* from) {
    b->leads = from && !from->dead && !from->v->internal ? from : NULL;
}

/**
 * Navigate p for script of `from`, replacing the entry while p is still loading.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_navigate_from(Page* p, Page* from, Str url, bool replace) {
    if (!p || p->dead || !from || from->dead)
        return;
    engine_enter(p->b);
    f64 at = page_last_activation(from);
    if (view_incomplete(p->v) && !p->pushes && !(at > 0 && now_ms() - at < 5000))
        replace = true;
    nav_go(p, from, url, replace ? HIST_REPLACE : HIST_PUSH);
    engine_leave(p->b);
}

/**
 * Navigate a page for its own script.
 * @param p (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_navigate_web(Page* p, Str url, bool replace) { page_navigate_from(p, p, url, replace); }

/**
 * The third argument of window.open(): "name=value" separated by commas and spaces, in the loose
 * way HTML spells out.
 * @param c (char)
 * @return (bool)
 */
static bool feature_sep(char c) { return ch_ws((u8)c) || c == '=' || c == ','; }

/**
 * Read the next name and value of a features argument; the name can be empty.
 * @param f (Str)
 * @param at (size_t*)
 * @param value (Str*) p is NULL when there is none
 * @return (Str) the name
 */
static Str next_feature(Str f, size_t* at, Str* value) {
    size_t i = *at;
    while (i < f.n && feature_sep(f.p[i]))
        i++;
    size_t a = i;
    while (i < f.n && !feature_sep(f.p[i]))
        i++;
    Str name = str_sub(f, a, i);
    *value   = (Str){0};
    while (i < f.n && f.p[i] != '=' && f.p[i] != ',' && feature_sep(f.p[i]))
        i++;
    if (i < f.n && feature_sep(f.p[i])) {
        while (i < f.n && f.p[i] != ',' && feature_sep(f.p[i]))
            i++;
        a = i;
        while (i < f.n && !feature_sep(f.p[i]))
            i++;
        *value = str_sub(f, a, i);
    }
    *at = i;
    return name;
}

/**
 * Tell whether the value of a feature turns it on: none, yes, true or a number other than 0.
 * @param v (Str)
 * @return (bool)
 */
static bool feature_on(Str v) {
    if (!v.n || str_ieq(v, S("yes")) || str_ieq(v, S("true")))
        return true;
    for (size_t i = v.p[0] == '-' || v.p[0] == '+'; i < v.n && ch_digit(v.p[i]); i++)
        if (v.p[i] != '0')
            return true;
    return false;
}

/**
 * Parse the features argument of window.open(), popup or not included.
 * @param f (Str)
 * @return (WindowFeatures)
 */
WindowFeatures page_window_features(Str f) {
    enum {
        NOOPENER,
        NOREFERRER,
        POPUP,
        LOCATION,
        TOOLBAR,
        MENUBAR,
        RESIZABLE,
        SCROLLBARS,
        STATUS,
        NFEATURES
    };

    static const char* const names[NFEATURES] = {"noopener",  "noreferrer", "popup",
                                                 "location",  "toolbar",    "menubar",
                                                 "resizable", "scrollbars", "status"};
    int set[NFEATURES];
    bool any = false;
    for (size_t i = 0; i < NFEATURES; i++)
        set[i] = -1;
    for (size_t i = 0; i < f.n;) {
        Str value, name = next_feature(f, &i, &value);
        if (!name.n)
            continue;
        size_t k = 0;
        while (k < NFEATURES && !str_ieq(name, str_c(names[k])))
            k++;
        if (k < NFEATURES)
            set[k] = feature_on(value);
        any |= k > NOREFERRER;
    }
    WindowFeatures r = {.noreferrer = set[NOREFERRER] > 0,
                        .noopener   = set[NOOPENER] > 0 || set[NOREFERRER] > 0};
    if (any && set[POPUP] >= 0)
        r.popup = set[POPUP];
    else if (any)
        r.popup = (set[LOCATION] < 1 && set[TOOLBAR] < 1) || set[MENUBAR] < 1 ||
                  set[RESIZABLE] == 0 || set[SCROLLBARS] < 1 || set[STATUS] < 1;
    return r;
}

/**
 * Tell whether window.open() asked for a popup window.
 * @param p (Page*)
 * @return (bool)
 */
bool page_is_popup(Page* p) { return p->popup; }

/**
 * Run window.open(); return the page, NULL for none; *created tells whether it is new.
 * @param p (Page*)
 * @param url (Str)
 * @param target (Str)
 * @param features (Str)
 * @param created (bool*)
 * @return (Page*)
 */
Page* page_open_window(Page* p, Str url, Str target, Str features, bool* created) {
    bool fresh = false;
    if (created)
        *created = false;
    if (!p || p->dead)
        return NULL;
    WindowFeatures f = page_window_features(features);
    View* v          = p->v;
    Str policy       = v->policy;
    if (f.noreferrer)
        v->policy = S("no-referrer");
    Page* q = page_open(p, url, target, f.noopener, &fresh);
    if (p->v == v)
        v->policy = policy;
    if (q && fresh)
        q->popup = f.popup;
    if (created)
        *created = fresh;
    return q;
}

/**
 * Show HTML text as the document of a page, with base_url as its address.
 * @param p (Page*)
 * @param html (Str)
 * @param base_url (Str)
 * @return (void)
 */
void page_load_html(Page* p, Str html, Str base_url) {
    if (!p || p->dead)
        return;
    Browser* b = p->b;
    engine_enter(b);
    Nav* n = nav_html(p, html, base_url);
    if (p->v->initial)
        n->mode = HIST_REPLACE;
    nav_start(n);
    if (b->depth == 1)
        navs_run(root_of(p));
    engine_leave(b);
}

/**
 * Stop loading a page and its frames.
 * @param p (Page*)
 * @return (void)
 */
void page_stop(Page* p) {
    if (!p || p->dead || (p->b->depth && p->v->in_unload))
        return;
    Browser* b       = p->b;
    const bool leave = b->depth && nav_is_users(p, p);
    engine_enter(b);
    for (size_t i = 0; i < p->frames.n; i++)
        page_stop(p->frames.p[i]);
    if (p->nav && !leave) {
        nav_drop(p->nav);
        p->nav = NULL;
    }
    if (p->far && !leave) {
        p->far->busy = false;
        far_call(p, (FmCall){.what = FAR_STOP}, NULL, NULL, 0);
    }
    view_stop(p->v);
    if (live(p->v) && p->v->web)
        web_navigation_stop(p->v->web);
    if (!leave)
        page_loading(p, false, 1);
    engine_leave(b);
}

static Page* open_page(Page* from, Str url, Str target, bool noopener, bool* created);

/**
 * Submit a form into the window named target, without rel keywords.
 * @param p (Page*)
 * @param method (Str)
 * @param url (Str)
 * @param ctype (Str)
 * @param body (Str)
 * @param target (Str)
 * @return (void)
 */
void page_submit(Page* p, Str method, Str url, Str ctype, Str body, Str target) {
    page_submit_rel(p, method, url, ctype, body, target, false, false);
}

/**
 * Submit a form, honouring its rel keywords; it replaces the entry while the page is loading.
 * @param p (Page*)
 * @param method (Str)
 * @param url (Str)
 * @param ctype (Str)
 * @param body (Str)
 * @param target (Str)
 * @param noopener (bool)
 * @param noreferrer (bool)
 * @return (void)
 */
void page_submit_rel(Page* p, Str method, Str url, Str ctype, Str body, Str target, bool noopener,
                     bool noreferrer) {
    if (p && !p->dead)
        page_submit_how(p, method, url, ctype, body, target,
                        (noopener ? SUBMIT_NOOPENER : 0) | (noreferrer ? SUBMIT_NOREFERRER : 0) |
                            (view_incomplete(p->v) ? SUBMIT_REPLACE : 0));
}

/**
 * Tell whether the load of a page is not over.
 * @param p (Page*)
 * @return (bool)
 */
bool page_incomplete(Page* p) { return p && !p->dead && view_incomplete(p->v); }

/**
 * Send a form with POST.
 * @param q (Page*) that goes
 * @param p (Page*) with the form
 * @param url (Str)
 * @param ctype (Str)
 * @param body (Str)
 * @param how (u32) SUBMIT_ flags
 * @return (void)
 */
static void post_form(Page* q, Page* p, Str url, Str ctype, Str body, u32 how) {
    Url u = {0};
    if (!url_parse(url, NULL, &u))
        return;
    if (nav_is_users(q, p) || !may_go(q, p, u.href) ||
        nav_outside(q, p, page_origin(p), u.href, 0)) {
        url_free(&u);
        return;
    }
    const HistMode m = q->v->initial || (q == p && how & SUBMIT_REPLACE) ? HIST_REPLACE : HIST_PUSH;
    Navigate ask     = {.type       = m == HIST_REPLACE ? NAVIGATE_REPLACE : NAVIGATE_PUSH,
                        .url        = u.href,
                        .can_cancel = true};
    if (navigation_ask(q, p, &ask)) {
        upgrade_url(q, p, &u);
        Nav* n = nav_new(q, u.href);
        set_own(&n->method, S("POST"));
        n->body  = own(body.p ? body : S(""));
        n->ctype = own(ctype);
        n->mode  = m;
        set_initiator(n, p);
        if (how & SUBMIT_NOREFERRER)
            set_own(&n->referrer, S(""));
        const Str bar = q->parent ? frame_barred(q, p, u.href) : S("");
        if (bar.n)
            nav_fail(n, bar);
        else
            nav_start(n);
    }
    navigate_free(&ask);
    url_free(&u);
}

/**
 * Submit a form as a navigation of the target window; how holds SUBMIT_ flags.
 * @param p (Page*)
 * @param method (Str)
 * @param url (Str)
 * @param ctype (Str)
 * @param body (Str)
 * @param target (Str)
 * @param how (u32)
 * @return (void)
 */
void page_submit_how(Page* p, Str method, Str url, Str ctype, Str body, Str target, u32 how) {
    const bool noopener = how & SUBMIT_NOOPENER, noreferrer = how & SUBMIT_NOREFERRER;
    if (!p || p->dead || sandboxed(p, SB_FORMS))
        return;
    if (!csp_form(p->v, url))
        return;
    engine_enter(p->b);
    if (!login_may_send(p->v, url)) {
        engine_leave(p->b);
        return;
    }
    login_submit(p->v);
    Page* q = open_page(p, S(""), target, noopener || noreferrer, NULL);
    if (q && str_ieq(method, S("POST")) && !str_starts(url, S("javascript:")))
        post_form(q, p, url, ctype, body, how);
    else if (q) {
        View* v    = p->v;
        Str policy = v->policy;
        if (noreferrer)
            v->policy = S("no-referrer");
        nav_go(q, p, url, q == p && how & SUBMIT_REPLACE ? HIST_REPLACE : HIST_PUSH);
        if (noreferrer)
            v->policy = policy;
    }
    if (q)
        q->clicked = false;
    engine_leave(p->b);
}

/**
 * Return the page called name at or below p, or NULL.
 * @param p (Page*)
 * @param name (Str)
 * @return (Page*)
 */
static Page* named(Page* p, Str name) {
    if (p->name.n && str_eq(p->name, name))
        return p;
    for (size_t i = 0; i < p->frames.n; i++) {
        Page* q = named(p->frames.p[i], name);
        if (q)
            return q;
    }
    return NULL;
}

/**
 * Open url in the page named by target; NULL when there is none or it is noopener.
 * @param from (Page*)
 * @param url (Str)
 * @param target (Str)
 * @param noopener (bool)
 * @param created (bool*)
 * @return (Page*)
 */
Page* page_open(Page* from, Str url, Str target, bool noopener, bool* created) {
    noopener |= from && !from->dead && from->v->bare;
    Page* q = open_page(from, url, target, noopener, created);
    if (q)
        q->clicked = false;
    return noopener && q != from ? NULL : q;
}

/**
 * Find the page that a target names; NULL when a new one is to be made.
 * @param from (Page*)
 * @param url (Str)
 * @param target (Str)
 * @return (Page*)
 */
Page* target_page(Page* from, Str url, Str target) {
    if (!target.n || str_ieq(target, S("_self")))
        return from;
    if (str_ieq(target, S("_parent")))
        return from->parent ? from->parent : from;
    if (str_ieq(target, S("_top")))
        return top_of(from);
    if (str_ieq(target, S("_blank")))
        return NULL;
    Page* q = named(top_of(from), target);
    if (q && may_navigate(from, q, url))
        return q;
    Browser* b = from->b;
    for (size_t i = 0; i < b->pages.n; i++) {
        Page* t = b->pages.p[i];
        if (!t->parent && (t->opener == from || from->opener == t) && str_eq(t->name, target))
            return t;
    }
    return NULL;
}

/**
 * Tie a new page to its opener; until it goes elsewhere it is of the same site.
 * @param q (Page*)
 * @param from (Page*)
 * @return (void)
 */
static void set_opener(Page* q, Page* from) {
    q->opener = from;
    q->group  = from->group;
    if (q->nav) {
        nav_drop(q->nav);
        q->nav = NULL;
        page_loading(q, false, 1);
    }
    if (q->v->initial && !q->v->web) {
        site_unref(q->v->site);
        q->v->site = site_ref(from->v->site);
        set_own(&q->v->doc->base_url, from->v->doc->base_url);
        csp_unref(q->v->csp);
        q->v->csp    = csp_ref(from->v->csp);
        q->v->beyond = from->v->beyond;

        q->v->embed    = (u8)page_embeds(from);
        q->v->isolates = isolates_too(from);
        mask_draw(q);
    }
}

/**
 * Have the host open a page for a target; it takes on the sandbox of from.
 * @param from (Page*)
 * @param url (Str) where it goes
 * @param target (Str)
 * @param noopener (bool)
 * @param created (bool*) or NULL
 * @return (Page*) NULL when the host refuses
 */
static Page* create_page(Page* from, Str url, Str target, bool noopener, bool* created) {
    Page* top = root_of(from);
    bool acts = user_acted(from);
    if (from->v->in_unload)
        return NULL;
    if (!acts && page_permission(from, PERM_POPUPS) != PERM_ALLOW) {
        if (top->h.popup_refused)
            top->h.popup_refused(top->h.ud, url);
        return NULL;
    }
    if (top->h.block && url.n && top->h.block(top->h.ud, url, S("popup")))
        return NULL;
    Page* q = top->h.open ? top->h.open(top->h.ud, S(""), target, true) : NULL;
    if (!q || q == from || q->dead)
        return q;
    if (created)
        *created = true;
    page_consume_activation(from);
    q->clicked = acts;
    if (page_in_sandbox(from) && sandboxed(from, SB_ESCAPE)) {
        bool both = from->sandbox && from->csp_sandbox;
        q->sandbox =
            SB_ON | (both ? from->sandbox & from->csp_sandbox : from->sandbox | from->csp_sandbox);
    }
    if (!noopener)
        set_opener(q, from);
    if (!str_ieq(target, S("_blank")))
        set_own(&q->name, target);
    return q;
}

/**
 * Find or create the page named by target and send it to url; NULL when not allowed.
 * @param from (Page*)
 * @param url (Str)
 * @param target (Str)
 * @param noopener (bool)
 * @param created (bool*)
 * @return (Page*)
 */
static Page* open_page(Page* from, Str url, Str target, bool noopener, bool* created) {
    if (created)
        *created = false;
    if (!from || from->dead)
        return NULL;
    Browser* b = from->b;
    noopener |= from->v->bare;
    engine_enter(b);
    if (url.n && nav_outside(from, from, page_origin(from), url, 0)) {
        engine_leave(b);
        return NULL;
    }
    Page* q = target_page(from, url, target);
    if (q && q != from && !may_navigate(from, q, url)) {
        engine_leave(b);
        return NULL;
    }
    if (!q && !sandboxed(from, SB_POPUPS))
        q = create_page(from, url, target, noopener, created);
    if (q && !q->dead && url.n)
        nav_go(q, from, url, HIST_PUSH);
    engine_leave(b);
    return q;
}
