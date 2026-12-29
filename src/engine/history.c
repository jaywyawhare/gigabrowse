#include "far.h"

/**
 * Free what a history entry owns and zero it.
 * @param e (Entry*)
 * @return (void)
 */
void entry_free(Entry* e) {
    Str* all[] = {&e->url,         &e->method, &e->body, &e->ctype, &e->html,   &e->title,
                  &e->restoration, &e->forms,  &e->key,  &e->id,    &e->policy, &e->features};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        drop_own(all[i]);
    if (e->state)
        js_clone_free(e->state);
    if (e->api_state)
        js_clone_free(e->api_state);
    site_unref(e->site);
    csp_unref(e->csp);
    *e = (Entry){0};
}

/**
 * Return the current history entry of a page; valid until the list changes.
 * @param p (Page*)
 * @return (Entry*)
 */
Entry* page_entry(Page* p) { return &p->hist.p[p->cur]; }

/**
 * Call fn with step for a page and all frames below it.
 * @param p (Page*)
 * @param fn (void (*)(Page*, u32))
 * @param step (u32)
 * @return (void)
 */
static void each(Page* p, void (*fn)(Page*, u32), u32 step) {
    fn(p, step);
    for (size_t i = 0; i < p->frames.n; i++)
        each(p->frames.p[i], fn, step);
}

/**
 * Remove the entries of a page after a step; the first one always stays.
 * @param p (Page*)
 * @param step (u32)
 * @return (void)
 */
static void cut(Page* p, u32 step) {
    while (p->hist.n > 1 && vec_last(&p->hist).step > step)
        entry_free(&vec_pop(&p->hist));
    p->cur = MIN(p->cur, (int)p->hist.n - 1);
}

/**
 * Add an entry at a new step, dropping everything after the current one in the whole tab.
 * @param p (Page*)
 * @return (Entry*)
 */
static Entry* push(Page* p) {
    const u8 near = p->hist.n ? page_entry(p)->near : 0;
    Page* top     = root_of(p);
    each(top, cut, top->step);
    if (p->hist.n >= MAX_HISTORY) {
        entry_free(&p->hist.p[0]);
        vec_remove(&p->hist, 0);
    }
    vec_push(&p->hist, (Entry){.step = ++top->step, .near = near});
    p->cur = (int)p->hist.n - 1;
    return page_entry(p);
}

/**
 * Store the scroll position in the current entry if it belongs to the document shown.
 * @param p (Page*)
 * @return (void)
 */
void history_save_scroll(Page* p) {
    Entry* e          = page_entry(p);
    const Str policy  = p->v->policy;
    const bool unsaid = str_eq(policy, S("no-referrer")) || str_eq(policy, S("origin"));
    if (e->doc == p->v->id && !p->far) {
        e->sx = p->v->sx;
        e->sy = p->v->sy;
    }
    for (size_t i = 0; i < p->hist.n; i++)
        if (p->hist.p[i].doc == p->v->id)
            p->hist.p[i].unsaid = unsaid;
}

/**
 * Store in the entry of a document whose rules it is under, if no server tells that: whoever comes
 * back to it, or loads it again, has to find the same ones.
 * @param e (Entry*)
 * @param v (View*)
 * @return (void)
 */
static void keep_maker(Entry* e, View* v) {
    if (v->is_error)
        return;
    const bool made = v->made || v->initial || str_eq(v->url.scheme, S("about"));
    Site* site      = made ? site_ref(v->site) : NULL;
    Csp* csp        = made ? csp_ref(v->csp) : NULL;
    site_unref(e->site);
    csp_unref(e->csp);
    e->made     = made;
    e->site     = site;
    e->csp      = csp;
    e->embed    = v->embed;
    e->keyed    = v->site_keyed;
    e->isolates = v->isolates;
    set_own(&e->policy, made ? v->policy : (Str){0});
    set_own(&e->features, made ? v->features : (Str){0});
}

/**
 * Give a navigation to an entry the rules that its document was under.
 * @param n (Nav*)
 * @param e (const Entry*)
 * @return (void)
 */
static void like_before(Nav* n, const Entry* e) {
    if (!e->made)
        return;
    nav_like(n, e->site, e->csp);
    n->creator_embed    = e->embed;
    n->creator_keyed    = e->keyed;
    n->creator_isolates = e->isolates;
    n->goes_on          = e->has_html && !str_starts(e->url, S("about:srcdoc"));
    set_own(&n->doc_policy, e->policy);
    set_own(&n->features, e->features);
}

/**
 * Give an entry new states, and with them another id.
 * @param e (Entry*)
 * @param state (JSCloned*) owned by the entry from now on
 * @param api (JSCloned**) likewise; NULL: there is none
 * @return (void)
 */
static void entry_states(Entry* e, JSCloned* state, JSCloned** api) {
    if (e->state)
        js_clone_free(e->state);
    if (e->api_state)
        js_clone_free(e->api_state);
    e->state     = state;
    e->api_state = api ? *api : NULL;
    if (api)
        *api = NULL;
    drop_own(&e->id);
}

/**
 * A new document took the place of the old one.
 * @param p (Page*)
 * @param n (Nav*)
 * @param v (View*)
 * @return (void)
 */
void history_commit(Page* p, Nav* n, View* v) {
    Entry* e;
    bool ours = true;
    navigation_came(p, v, n->mode);
    if (n->mode == HIST_PUSH)
        e = push(p);
    else {
        if (n->mode == HIST_TRAVERSE && n->entry >= 0 && (size_t)n->entry < p->hist.n)
            p->cur = n->entry;
        e    = page_entry(p);
        ours = navigation_of_origin(v, e);
        if (n->mode == HIST_REPLACE) {
            const u32 step = e->step;
            const Str key  = e->key;
            e->key         = (Str){0};
            entry_free(e);
            e->step = step;
            e->key  = key;
        }
    }
    if (!ours) {
        drop_own(&e->key);
        entry_states(e, NULL, NULL);
    }
    e->doc = v->id;
    if (!str_eq(e->url, v->url.href) || n->cache == CACHE_RELOAD)
        drop_own(&e->forms);
    set_own(&e->url, v->url.href);
    keep_maker(e, v);
    if (n->mode == HIST_PUSH || n->mode == HIST_REPLACE) {
        set_own(&e->method, n->method);
        set_own(&e->body, n->body);
        set_own(&e->ctype, n->ctype);
        e->has_html = n->has_html;
        e->near     = NEAR_ALL & ~n->creator_beyond;
        set_own(&e->html, n->html);
        e->api_state = n->api_state;
        n->api_state = NULL;
        if (!e->key.n) {
            e->key = n->key;
            n->key = (Str){0};
        }
        e->id = n->id;
        n->id = (Str){0};
    }
}

/**
 * Fire popstate.
 * @param v (View*)
 * @return (void)
 */
static void fire_popstate(View* v) {
    if (!v->web || !live(v))
        return;
    JSValue o = js_object(web_context(v->web));
    js_set(web_context(v->web), o, S("state"), page_history_state(v->p));
    web_dispatch_custom(v->web, NULL, S("PopStateEvent"), S("popstate"), (EventInit){0}, o);
}

/**
 * Fire the hashchange event that a fragment navigation has queued.
 * @param v (View*)
 * @param t (Task*) its text: the address before, a line feed, and the one after it
 * @return (void)
 */
static void hash_task(View* v, Task* t) {
    const ptrdiff_t at = str_find_ch(t->s, '\n');
    if (!v->web || !live(v) || at < 0)
        return;
    JSContext* cx = web_context(v->web);
    JSValue o     = js_object(cx);
    js_set(cx, o, S("oldURL"), js_string(cx, str_sub(t->s, 0, (size_t)at)));
    js_set(cx, o, S("newURL"), js_string(cx, str_sub(t->s, (size_t)at + 1, t->s.n)));
    web_dispatch_custom(v->web, NULL, S("HashChangeEvent"), S("hashchange"), (EventInit){0}, o);
}

/**
 * Queue the hashchange event of a document whose address has just changed.
 * @param v (View*)
 * @param old (Str) the address before
 * @return (void)
 */
static void hash_changed(View* v, Str old) {
    Buf b = {0};
    buf_puts(&b, old);
    buf_putc(&b, '\n');
    buf_puts(&b, v->url.href);
    view_post(v, hash_task, NULL, buf_str(&b), 0);
    buf_free(&b);
}

/**
 * Change the URL of a document without loading anything; an invalid one is ignored.
 * @param v (View*)
 * @param url (Str)
 * @return (void)
 */
static void set_url(View* v, Str url) {
    Url u;
    if (!url_parse(url, NULL, &u))
        return;
    url_free(&v->url);
    v->url = u;
    set_own(&v->doc->url, u.href);
    view_update_base(v);
}

/**
 * Fragment navigation.
 * @param p (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @param api (JSCloned**) what getState() returns there, taken over; may be NULL
 * @return (void)
 */
void history_same_doc(Page* p, Str url, bool replace, JSCloned** api) {
    View* v = p->v;
    Str old = own(v->url.href), to = own(url);
    history_save_scroll(p);
    if (!replace) {
        Entry was = *page_entry(p), *e = push(p);
        e->doc         = v->id;
        e->restoration = own(was.restoration);
    }
    Entry* e = page_entry(p);
    entry_states(e, NULL, api);
    set_own(&e->url, to);
    keep_maker(e, v);
    set_url(v, to);
    page_url_changed(p);
    view_phase(v, DOC_MOVED);
    if (live(v) && v->web)
        web_navigated(v->web, replace ? NAVIGATE_REPLACE : NAVIGATE_PUSH);
    if (live(v)) {
        view_fragment(v, true);
        bool changed = !str_eq(old, v->url.href);
        fire_popstate(v);
        if (changed && live(v))
            hash_changed(v, old);
    }
    drop_own(&old);
    drop_own(&to);
}

/**
 * Tell whether a document may change its URL to another one without loading.
 * @param v (const View*)
 * @param u (const Url*)
 * @return (bool)
 */
bool history_can_rewrite(const View* v, const Url* u) {
    const Url* old = &v->url;
    if (!str_eq(u->scheme, old->scheme) || !str_eq(u->host, old->host) || u->port != old->port ||
        !str_eq(u->username, old->username) || !str_eq(u->password, old->password))
        return false;
    if (str_eq(u->scheme, S("file")))
        return str_eq(u->path, old->path);
    if (url_is_special(u))
        return true;
    return str_eq(u->path, old->path) &&
           (str_starts(u->scheme, S("about")) || str_eq(u->query, old->query) ||
            !str_eq(u->scheme, S("data")));
}

/**
 * Put a state and URL in the current history entry, or in a new one after it, and tell everybody.
 * @param v (View*)
 * @param state (JSCloned*) owned by the entry from now on
 * @param url (Str)
 * @param replace (bool)
 * @param api (JSCloned**) what getState() returns there, taken over; may be NULL
 * @return (void)
 */
void history_store(View* v, JSCloned* state, Str url, bool replace, JSCloned** api) {
    Page* p            = v->p;
    const bool changed = !replace || !str_eq(url, v->url.href);
    if (!replace) {
        history_save_scroll(p);
        Str r                = own(page_entry(p)->restoration);
        push(p)->restoration = r;
    }
    Entry* e = page_entry(p);
    entry_states(e, state, api);
    e->doc = v->id;
    set_own(&e->url, url);
    keep_maker(e, v);
    if (changed) {
        set_url(v, e->url);
        page_url_changed(p);
        view_phase(v, DOC_MOVED);
    }
    if (live(v) && v->web)
        web_navigated(v->web, replace ? NAVIGATE_REPLACE : NAVIGATE_PUSH);
}

/**
 * Run the URL and history update steps; refuses other origins with a SecurityError.
 * @param p (Page*)
 * @param state (JSValue)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_push_state(Page* p, JSValue state, Str url, bool replace) {
    if (!p || p->dead)
        return;
    View* v = p->v;
    Web* w  = view_web(v);
    if (!w)
        return;
    JSContext* cx = web_context(w);
    JSCloned* c   = NULL;
    if (!js_is_nullish(state) && !(c = web_state_write(w, state)))
        return;
    Url u;
    bool valid = url_parse(url.p ? url : v->url.href, NULL, &u);
    if (!valid)
        web_throw_dom(cx, "SecurityError",
                      "A history state object with an invalid URL cannot be created.");
    else if (!history_can_rewrite(v, &u)) {
        web_throw_dom(cx, "SecurityError",
                      "A history state object with URL '%.*s' cannot be created in a document with "
                      "origin '%.*s' and URL '%.*s'.",
                      STR_ARG(u.href), STR_ARG(v->site->ser), STR_ARG(v->url.href));
        url_free(&u);
        valid = false;
    }
    if (!valid) {
        if (c)
            js_clone_free(c);
        return;
    }
    replace |= v->initial;
    Navigate n = {.type       = replace ? NAVIGATE_REPLACE : NAVIGATE_PUSH,
                  .url        = u.href,
                  .same_doc   = true,
                  .can_cancel = true,
                  .classic    = c,
                  .is_state   = true};
    if (navigation_ask(p, p, &n)) {
        history_store(v, n.classic, u.href, replace, &n.api);
        n.classic = NULL;
    }
    navigate_free(&n);
    url_free(&u);
}

/**
 * Return history.state as a fresh clone, or null.
 * @param p (Page*)
 * @return (JSValue)
 */
JSValue page_history_state(Page* p) {
    Entry* e = page_entry(p);
    Web* w   = page_web(p);
    if (!w || !e->state)
        return JS_NULL;
    JSValue v = web_state_read(w, e->state);
    if (js_is_exception(v)) {
        js_take_exception(web_context(w));
        return JS_NULL;
    }
    return v;
}

/**
 * Return history.scrollRestoration of the current entry, "auto" or "manual".
 * @param p (Page*)
 * @return (Str)
 */
Str page_scroll_restoration(Page* p) {
    Str r = page_entry(p)->restoration;
    return r.n ? r : S("auto");
}

/**
 * Set history.scrollRestoration of the current entry; other values are ignored.
 * @param p (Page*)
 * @param mode (Str)
 * @return (void)
 */
void page_set_scroll_restoration(Page* p, Str mode) {
    if (str_eq(mode, S("auto")) || str_eq(mode, S("manual")))
        set_own(&page_entry(p)->restoration, mode);
}

typedef VEC(u32) Steps;

/**
 * Merge the steps of a page and its frames, also of those that rest, into a sorted list without
 * duplicates.
 * @param p (Page*)
 * @param ud (void*) the Steps
 * @return (void)
 */
static void steps_add(Page* p, void* ud) {
    Steps* s = ud;
    for (size_t i = 0; i < p->hist.n; i++) {
        size_t k = 0;
        while (k < s->n && s->p[k] < p->hist.p[i].step)
            k++;
        if (k == s->n || s->p[k] != p->hist.p[i].step)
            vec_insert(s, k, p->hist.p[i].step);
    }
    for (size_t i = 0; i < p->frames.n; i++)
        steps_add(p->frames.p[i], s);
    bfcache_frames(p, steps_add, s);
}

/**
 * Collect the steps of a tab and return the index of the current one.
 * @param top (Page*)
 * @param s (Steps*)
 * @return (size_t)
 */
static size_t steps_at(Page* top, Steps* s) {
    steps_add(top, s);
    size_t i = 0;
    while (i + 1 < s->n && s->p[i + 1] <= top->step)
        i++;
    return i;
}

/**
 * Return history.length: the number of steps of the whole tab.
 * @param p (Page*)
 * @return (int)
 */
int page_history_length(Page* p) {
    Steps s = {0};
    steps_add(root_of(p), &s);
    int n = (int)s.n;
    vec_free(&s);
    return n;
}

/**
 * Tell whether the tab has a history step delta away from the current one.
 * @param p (Page*)
 * @param delta (int)
 * @return (bool)
 */
bool page_can_go(Page* p, int delta) {
    if (!p || p->dead)
        return false;
    Page* top = root_of(p);
    Steps s   = {0};
    i64 to    = (i64)steps_at(top, &s) + delta;
    bool ok   = to >= 0 && to < (i64)s.n;
    vec_free(&s);
    return ok;
}

/**
 * Navigate a page to entry i of its history, with the method and body it was made by.
 * @param p (Page*)
 * @param i (int)
 * @param mode (HistMode)
 * @param cache (CacheMode)
 * @param by_script (bool)
 * @return (bool) false when the user did not want that
 */
static bool load_entry(Page* p, int i, HistMode mode, CacheMode cache, bool by_script) {
    Entry* e = &p->hist.p[i];
    if (str_eq(e->method, S("POST")) && root_of(p)->h.dialog &&
        !page_ask(p, DIALOG_RESEND, S(""), S(""), NULL))
        return false;
    Nav* n       = nav_new(p, e->url);
    n->mode      = mode;
    n->entry     = i;
    n->cache     = cache;
    n->by_script = by_script;
    if (e->method.n)
        set_own(&n->method, e->method);
    n->body           = own(e->body);
    n->ctype          = own(e->ctype);
    n->has_html       = e->has_html;
    n->creator_beyond = NEAR_ALL & ~e->near;
    n->html           = own(e->html);
    set_own(&n->referrer, p->v->referrer);
    like_before(n, e);
    if (!n->site && p->parent)
        n->site = site_ref(p->parent->v->site);
    else if (!n->site && str_starts(e->url, S("about:blank")) && !p->v->is_error)
        n->site = site_ref(p->v->site);
    nav_start(n);
    return true;
}

/**
 * Return the fragment of a URL with its number sign, or an empty string.
 * @param url (Str)
 * @return (Str)
 */
static Str fragment(Str url) {
    const ptrdiff_t at = str_find_ch(url, '#');
    return at < 0 ? S("") : str_sub(url, (size_t)at, url.n);
}

/**
 * Ask script whether the page may go to an entry of its history that is of the same origin.
 * @param p (Page*)
 * @param to (int)
 * @param scrolls (bool*) set when script sees to the scroll position
 * @return (bool) false when it may not
 */
static bool ask_step(Page* p, int to, bool* scrolls) {
    Page* top = root_of(p);
    PagePlace at;
    int now;
    Navigate n      = {.type          = NAVIGATE_TRAVERSE,
                       .url           = p->hist.p[to].url,
                       .same_doc      = p->hist.p[to].doc == p->v->id,
                       .can_intercept = p->hist.p[to].doc == p->v->id,
                       .user          = !top->go_script,
                       .place         = -1};
    const f64 acted = page_last_activation(p);
    n.can_cancel    = n.same_doc && !p->parent && (top->go_script || acted > p->stayed);
    n.hash          = n.same_doc && !str_eq(fragment(n.url), fragment(p->v->url.href));
    if (page_places(p, &now) && page_place(p, now + to - p->cur, &at))
        n.place = at.at;
    if (n.place < 0)
        return true;
    const bool go = navigation_ask(p, p, &n);
    *scrolls      = n.scrolls;
    if (!go && !p->dead && !top->go_script) {
        p->stayed = acted;
        p->held   = n.scrolls ? p->hist.p[to].step : 0;
    }
    navigate_free(&n);
    return go || p->dead;
}

/**
 * Go to another entry of the document that is shown.
 * @param p (Page*)
 * @param to (int)
 * @param scrolls (bool) script sees to the scroll position
 * @return (void)
 */
static void step_within(Page* p, int to, bool scrolls) {
    View* v = p->v;
    history_save_scroll(p);
    Str old        = own(v->url.href);
    const Entry* e = &p->hist.p[to];
    p->cur         = to;
    if (p->far)
        far_travel(p, to);
    if (p->away)
        away_travel(p, to);
    if (e->step == p->held)
        p->stayed = 0;
    p->held = 0;
    set_url(v, e->url);
    page_url_changed(p);
    view_phase(v, DOC_MOVED);
    const bool hash = !str_eq(fragment(old), fragment(v->url.href));
    const f32 x = e->sx, y = e->sy;
    const bool manual = str_eq(page_scroll_restoration(p), S("manual"));
    if (live(v) && v->web)
        web_navigated(v->web, NAVIGATE_TRAVERSE);
    if (live(v))
        fire_popstate(v);
    if (live(v) && hash)
        hash_changed(v, old);
    if (live(v) && !manual && !scrolls)
        view_scroll(v, x, y);
    drop_own(&old);
}

/**
 * Tell whether an entry that a page is to go to is not there any more, or the page is elsewhere.
 * @param p (const Page*)
 * @param v (const View*) the document it was to go from
 * @param to (int)
 * @param doc (u32) of the entry
 * @return (bool)
 */
static bool step_gone(const Page* p, const View* v, int to, u32 doc) {
    return p->dead || p->v != v || to >= (int)p->hist.n || p->hist.p[to].doc != doc;
}

/**
 * Bring a page and its frames to what they show at a step, loading only where needed.
 * @param p (Page*)
 * @param step (u32)
 * @return (bool) false when the user did not want that
 */
static bool apply_step(Page* p, u32 step) {
    int to = 0;
    for (int i = 0; i < (int)p->hist.n; i++)
        if (p->hist.p[i].step <= step)
            to = i;
    if (to != p->cur) {
        View* v              = p->v;
        const bool by_script = root_of(p)->go_script;
        const u32 doc        = p->hist.p[to].doc;
        bool scrolls         = false;
        if (doc != v->id && !page_may_leave(p))
            return false;
        if (step_gone(p, v, to, doc))
            return true;
        if (!ask_step(p, to, &scrolls))
            return false;
        if (step_gone(p, v, to, doc))
            return true;
        if (doc != v->id) {
            if (bfcache_restore(p, doc, by_script))
                return apply_step(p, step);
            return p->dead || to >= (int)p->hist.n ||
                   load_entry(p, to, HIST_TRAVERSE, CACHE_FORCE, by_script);
        }
        step_within(p, to, scrolls);
        if (p->dead)
            return true;
    }
    bool ok = true;
    for (size_t i = 0; i < p->frames.n; i++)
        ok &= apply_step(p->frames.p[i], step);
    return ok;
}

/**
 * Tell the scripts of a page and its frames that nothing comes of the way back or forth, unless
 * they have asked for another one since: what comes of that decides.
 * @param p (Page*)
 * @return (void)
 */
static void stays(Page* p) {
    if (p->dead || root_of(p)->go_set)
        return;
    for (size_t i = 0; i < p->frames.n; i++)
        stays(p->frames.p[i]);
    if (!p->dead && live(p->v) && p->v->web)
        web_traversal_over(p->v->web);
}

/**
 * Carry out the queued history traversal of a tab.
 * @param top (Page*)
 * @return (void)
 */
void history_run(Page* top) {
    if (!top->go_set)
        return;
    int d       = top->go;
    top->go     = 0;
    top->go_set = false;
    Steps s     = {0};
    i64 to      = (i64)steps_at(top, &s) + d;
    if (!d || to < 0 || to >= (i64)s.n || (top->go_script && nav_is_users(top, top)))
        stays(top);
    else {
        u32 was   = top->step;
        top->step = s.p[to];
        if (!apply_step(top, top->step)) {
            top->step = was;
            if (top->go_set)
                top->go += d;
            stays(top);
        }
    }
    vec_free(&s);
}

/**
 * Queue a move by delta steps, 0 reloads; false when there is no such step.
 * @param p (Page*)
 * @param delta (int)
 * @return (bool)
 */
bool page_go(Page* p, int delta) {
    if (!p || p->dead || p->v->in_unload || (p->b->depth && nav_is_users(root_of(p), p)))
        return false;
    if (!delta) {
        page_reload(p, false);
        return true;
    }
    Page* top = root_of(p);
    if (p->b->travel) {
        p->b->travel(top, delta);
        return true;
    }
    if (!page_can_go(p, delta))
        return false;
    top->go += delta;
    top->go_set    = true;
    top->go_script = p->b->depth > 0;
    if (!top->go_script) {
        top->declined = 0;
        engine_enter(p->b);
        history_run(top);
        engine_leave(p->b);
    }
    return true;
}

/**
 * Queue a move of the tab to the nearest step of some, for script.
 * @param p (Page*)
 * @param first (u32) of them
 * @param end (u32) the one after them
 * @return (bool) false when there is no such step
 */
bool history_go_step(Page* p, u32 first, u32 end) {
    Page* top    = root_of(p);
    Steps s      = {0};
    const int at = (int)steps_at(top, &s);
    int to       = -1;
    for (int i = 0; i < (int)s.n; i++)
        if (s.p[i] >= first && s.p[i] < end && (to < 0 || i <= at))
            to = i;
    const bool ok = to >= 0 && !p->v->in_unload;
    vec_free(&s);
    if (ok) {
        top->go     = to - at;
        top->go_set = top->go_script = true;
    }
    return ok;
}

/**
 * Start over with the page that the user is waiting for, if there is one: that is what he means
 * when he reloads, not the page before it.
 * @param p (Page*)
 * @param bypass (bool)
 * @return (bool) false when it is the page there is that has to be loaded again
 */
static bool wait_anew(Page* p, bool bypass) {
    Nav* n = p->nav;
    if (p->b->depth || !n || (n->from_web && !p->v->initial) || n->by_script ||
        n->mode == HIST_RELOAD || !str_eq(n->method, S("GET")))
        return false;
    if (bypass)
        n->cache = CACHE_RELOAD;
    if (n->done)
        return true;
    engine_enter(p->b);
    Str url = own(n->url);
    nav_again(n, url);
    drop_own(&url);
    engine_leave(p->b);
    return true;
}

/**
 * Load the current entry again; bypass ignores the caches, else they are revalidated.
 * @param p (Page*)
 * @param bypass (bool)
 * @return (void)
 */
void page_reload(Page* p, bool bypass) {
    if (!p || p->dead || p->v->in_unload || (p->b->depth && nav_is_users(p, p)) ||
        wait_anew(p, bypass))
        return;
    bool by_script = p->b->depth > 0;
    if (!by_script)
        root_of(p)->declined = 0;
    engine_enter(p->b);
    history_save_scroll(p);
    formstate_save(p);
    const CacheMode cache = bypass ? CACHE_RELOAD : CACHE_NO_CACHE;
    Navigate asked        = {.type = NAVIGATE_RELOAD, .can_cancel = true, .can_intercept = true};
    asked.url             = p->v->url.href;
    bool ok = navigation_ask(p, by_script ? p : NULL, &asked) && page_may_leave(p) && !p->dead &&
              load_entry(p, p->cur, HIST_RELOAD, cache, by_script);
    if (!ok && !p->dead) {
        Page* top    = root_of(p);
        bool on      = top->nav || top->v->stage != ST_LOADED;
        top->loading = !on;
        page_loading(top, on, 1);
    }
    engine_leave(p->b);
}

/**
 * Load the current entry again for the user who asks from the error page itself, which has no
 * origin that could reach it by a link.
 * @param p (Page*)
 * @return (void)
 */
void history_retry(Page* p) { load_entry(p, p->cur, HIST_RELOAD, CACHE_NO_CACHE, false); }

/**
 * Load the current entry as if the user had come back to it.
 * @param p (Page*)
 * @return (void)
 */
void history_load(Page* p) { load_entry(p, p->cur, HIST_TRAVERSE, CACHE_FORCE, false); }

/**
 * Drop all entries of a page but the current one, which moves to a step.
 * @param p (Page*)
 * @param step (u32)
 * @return (void)
 */
static void keep_current(Page* p, u32 step) {
    Nav* n = p->nav;
    if (n && n->mode == HIST_TRAVERSE && n->entry != p->cur)
        n->mode = HIST_PUSH;
    if (n)
        n->entry = n->mode == HIST_TRAVERSE ? 0 : -1;
    for (int i = 0; i < (int)p->hist.n; i++)
        if (i != p->cur)
            entry_free(&p->hist.p[i]);
    p->hist.p[0]      = p->hist.p[p->cur];
    p->hist.p[0].step = step;
    p->hist.n         = 1;
    p->cur            = 0;
}

/**
 * Forget where a tab was before and could go forward to, with the forms that were sent there.
 * @param p (Page*) of the tab
 * @return (void)
 */
void page_trail_erase(Page* p) {
    if (p->far)
        far_call(p, (FmCall){.what = FAR_TRAIL}, NULL, NULL, 0);
    if (p->dead)
        return;
    engine_enter(p->b);
    each(p, keep_current, p->step);
    engine_leave(p->b);
}

/**
 * Note that the document of a page, which lives in another process, has another address or is at
 * another of its entries.
 * @param p (Page*)
 * @param at (int) counted from the first entry of the document; the one after the last is new
 * @param url (Str)
 * @return (void)
 */
void history_far(Page* p, int at, Str url) {
    int first = p->cur;
    while (first > 0 && p->hist.p[first - 1].doc == p->v->id)
        first--;
    if (first + at > p->cur) {
        push(p)->doc = p->v->id;
    } else if (first + at < p->cur) {
        p->cur  = first + at;
        p->step = page_entry(p)->step;
    }
    set_own(&page_entry(p)->url, url);
    set_url(p->v, url);
    page_url_changed(p);
}

/**
 * Note that the document of a frame, which lives in another process, has made an entry.
 * @param p (Page*)
 * @param url (Str) what stands for its address here
 * @param replace (bool) the entry that is there has another address
 * @return (void)
 */
void history_entry_elsewhere(Page* p, Str url, bool replace) {
    if (!replace)
        push(p)->doc = p->v->id;
    set_own(&page_entry(p)->url, url);
}

/**
 * Return which of its steps, those of frames too, a tab is at.
 * @param p (Page*)
 * @return (int)
 */
int history_at(Page* p) {
    Steps s      = {0};
    const int at = (int)steps_at(p, &s);
    vec_free(&s);
    return at;
}

/**
 * Return the address that a tab has at one of its steps.
 * @param p (Page*)
 * @param at (int) as from history_at
 * @return (Str) borrowed
 */
Str history_url(Page* p, int at) {
    Steps s = {0};
    Str url = p->v->url.href;
    steps_at(p, &s);
    for (size_t i = 0; at >= 0 && (size_t)at < s.n && i < p->hist.n; i++)
        if (p->hist.p[i].step <= s.p[at])
            url = p->hist.p[i].url;
    vec_free(&s);
    return url;
}

/**
 * Go to a step of the document that is shown, as the browser has it.
 * @param p (Page*)
 * @param at (int)
 * @return (void)
 */
void history_to(Page* p, int at) {
    Steps s = {0};
    steps_at(p, &s);
    if (at >= 0 && at < (int)s.n) {
        engine_enter(p->b);
        p->step = s.p[at];
        apply_step(p, p->step);
        engine_leave(p->b);
    }
    vec_free(&s);
}
