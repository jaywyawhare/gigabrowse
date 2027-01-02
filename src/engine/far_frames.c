#include "far.h"
#include "input.h"

enum {
    FRAME_PROCESSES = 200,
    FRAME_SITES     = 64,
    WAYS_MAX        = 300,
    PORTS_MAX       = 20000,
    PORTS_OWN       = 5000,
    KIN_MS          = 1000,
    KIN_MOST        = 2000
};

typedef struct FarPort {
    u64 id;
    FarProcess *a, *b;
} FarPort;

static VEC(FarPort) g_ports;

/**
 * Return the page around a frame.
 * @param f (const Far*)
 * @return (Far*) NULL: f is the page of a tab
 */
Far* far_up(const Far* f) { return f->p->parent ? f->p->parent->far : NULL; }

/**
 * Return the page of the tab that a page is in.
 * @param f (const Far*)
 * @return (Far*)
 */
Far* far_root(const Far* f) {
    Page* top = top_of(f->p);
    return top->far ? top->far : f->p->far;
}

/**
 * Return the host of the tab that a page is in.
 * @param f (const Far*)
 * @return (PageHost*)
 */
PageHost* far_host(const Far* f) { return &top_of(f->p)->h; }

/**
 * Return the page in a frame.
 * @param f (const Far*) the page around it
 * @param frame (u32) as its renderer calls it
 * @return (Far*) NULL: its document is not in another process
 */
Far* far_in(const Far* f, u32 frame) {
    for (size_t i = 0; frame && i < f->p->frames.n; i++) {
        Far* c = f->p->frames.p[i]->far;
        if (c && c->frame == frame)
            return c;
    }
    return NULL;
}

/**
 * Go through a page and all frames in it, those around others first.
 * @param p (const Page*)
 * @param fn (FarEach)
 * @param ud (void*)
 * @return (bool) false: fn has stopped it
 */
bool far_each(const Page* p, FarEach fn, void* ud) {
    if (p->far && !fn(p->far, ud))
        return false;
    for (size_t i = 0; i < p->frames.n; i++)
        if (!far_each(p->frames.p[i], fn, ud))
            return false;
    return true;
}

/**
 * Tell whether a tab has frames in processes of their own.
 * @param top (const Page*)
 * @return (bool)
 */
bool far_has_frames(const Page* top) {
    for (size_t i = 0; i < top->frames.n; i++)
        if (top->frames.p[i]->far)
            return true;
    return false;
}

/**
 * Tell what a page may do that the user decides on, by what the pages around it leave to it too.
 * @param f (const Far*)
 * @param what (u32) Permission
 * @return (PermState)
 */
PermState far_permission(const Far* f, u32 what) {
    const PageHost* h = far_host(f);
    if (what >= PERM__N)
        return PERM_BLOCK;
    if (f->p->parent)
        return page_permission(f->p, (Permission)what);
    return h->permission        ? h->permission(h->ud, page_origin(f->p), (Permission)what)
           : what < PERM_POPUPS ? PERM_BLOCK
                                : PERM_ALLOW;
}

/**
 * Tell whether a renderer has, or had, a frame in a tab: what it still writes for one that has just
 * gone counts, and it knew that partition anyway.
 * @param pr (const FarProcess*)
 * @param top (Str) as the network calls it, or an origin of its site
 * @param site (bool) that is enough
 * @return (bool)
 */
bool far_in_tab_of(const FarProcess* pr, Str top, bool site) {
    bool in = false;
    for (size_t i = 0; i < pr->tops.n && !in; i++) {
        const Str of = str_c(pr->tops.p[i]);
        in           = str_eq(of, top);
        if (in || !site)
            continue;
        Buf a = {0}, b = {0};
        in = sandbox_site(of, &a) && sandbox_site(top, &b) && str_eq(buf_str(&a), buf_str(&b));
        buf_free(&a);
        buf_free(&b);
    }
    return in;
}

/**
 * Note that a renderer gets a frame in a tab.
 * @param pr (FarProcess*)
 * @param top (Str) as the network calls it
 * @return (void)
 */
static void tops_note(FarProcess* pr, Str top) {
    enum { TOPS_MAX = 1000 };

    if (far_in_tab_of(pr, top, false))
        return;
    if (pr->tops.n >= TOPS_MAX) {
        free(pr->tops.p[0]);
        vec_remove(&pr->tops, 0);
    }
    vec_push(&pr->tops, str_dupz(top));
    far_sw_more(pr);
}

typedef struct Census {
    Arena mem;
    VEC(FarKin) all;
} Census;

/**
 * Cut the address in the src of a frame down to its origin or scheme, all that other sites may
 * know.
 * @param up (View*) the document around the frame
 * @param src (Str)
 * @param mem (Arena*) that the result lives in
 * @return (Str)
 */
static Str src_for_all(View* up, Str src, Arena* mem) {
    const Str at = src.n ? view_url_of(up, mem, src) : S("");
    Buf b        = {0};
    Url u;
    if (!at.n || !url_parse(at, NULL, &u))
        return S("");
    if (str_starts(u.scheme, S("http")))
        url_origin(&u, &b);
    else
        buf_printf(&b, STR_FMT ":", STR_ARG(u.scheme));
    const Str out = arena_str(mem, buf_str(&b));
    buf_free(&b);
    url_free(&u);
    return out;
}

/**
 * Append a page to the census of its tab.
 * @param f (Far*)
 * @param ud (void*) Census
 * @return (bool)
 */
static bool count(Far* f, void* ud) {
    Census* c     = ud;
    const Far* up = far_up(f);
    const View* v = f->p->v;
    FarKin k      = {0};
    Pack r        = {.in = buf_str(&f->kin), .mem = &c->mem};
    if (f->kin.n)
        far_pack_kin(&r, &k);
    if (r.bad || !f->kin.n)
        k = (FarKin){0};
    FarNode* own = arena_array(&c->mem, FarNode, k.n + f->p->frames.n + 1);
    if (k.n)
        memcpy(own, k.p, k.n * sizeof *own);
    for (u32 i = 0; i < k.n; i++)
        own[i].child = 0;
    for (size_t i = 0; i < f->p->frames.n; i++) {
        const Far* x = f->p->frames.p[i]->far;
        u32 at       = 0;
        while (x && at < k.n && own[at].serial != x->frame)
            at++;
        if (!x || (at == k.n && k.n >= FAR_NODES_MAX))
            continue;
        if (at == k.n)
            own[k.n++] = (FarNode){.serial = x->frame, .name = page_name(x->p)};
        own[at].child  = x->number;
        own[at].origin = page_origin(x->p);
    }
    k.p      = own;
    k.number = f->number;
    k.is =
        (v->isolates ? KIN_ISOLATES : 0) | v->embed * KIN_EMBED | (v->site_keyed ? KIN_KEYED : 0);
    k.origin   = page_origin(f->p);
    k.features = v->features;
    k.name     = page_name(f->p);
    if (up) {
        k.in    = (FarAddress){up->number, f->frame};
        k.allow = el_get(f->p->frame_el, ATOM("allow"));
        k.src   = src_for_all(up->p->v, el_get(f->p->frame_el, A_src), &c->mem);
        k.fills = el_has(f->p->frame_el, ATOM("allowfullscreen"));
        k.bare  = f->p->v->bare;
    }
    if (c->all.n < FAR_KINS_MAX)
        vec_push(&c->all, k);
    return true;
}

/**
 * Tell all renderers that have a page of a tab which pages and frames there are.
 * @param top (Page*)
 * @return (void)
 */
static void tell_kin(Page* top) {
    Census c              = {0};
    Buf b                 = {0};
    VEC(FarProcess*) told = {0};
    if (!top->far)
        return;
    far_each(top, count, &c);
    FarKins k = {.tab  = top->far->number,
                 .w    = (u32)CLAMP(top->w, 1, 32767),
                 .h    = (u32)CLAMP(top->hgt, 1, 32767),
                 .bare = top->v->bare_part,
                 .n    = (u32)c.all.n,
                 .p    = c.all.p};
    far_pack_kins(&(Pack){.out = &b}, &k);
    for (size_t i = 0; i < c.all.n; i++)
        for (FarProcess* pr = top->b->renderers; pr; pr = pr->next) {
            Far* f    = pr->lost ? NULL : far_of(pr, c.all.p[i].number);
            bool have = false;
            for (size_t j = 0; j < told.n; j++)
                have |= told.p[j] == pr;
            if (!f || have)
                continue;
            vec_push(&told, pr);
            far_post(f, (FmCall){.what = FAR_KIN_IS, .text = buf_str(&b)});
        }
    vec_free(&told);
    vec_free(&c.all);
    arena_free(&c.mem);
    buf_free(&b);
}

/**
 * Tell the page around a frame something about it.
 * @param f (const Far*) in the frame
 * @param what (FrameNews)
 * @param n (u32)
 * @param text (Str)
 * @return (void)
 */
static void news(const Far* f, FrameNews what, u32 n, Str text) {
    Far* up = far_up(f);
    if (up && !up->pr->lost)
        far_post(up, (FmCall){.what = FAR_FRAME, .a = f->frame, .b = what, .c = n, .text = text});
}

typedef VEC(const FarProcess*) Processes;

/**
 * Note the process of a frame, once.
 * @param f (Far*)
 * @param ud (void*) Processes
 * @return (bool)
 */
static bool process_note(Far* f, void* ud) {
    Processes* all = ud;
    for (size_t i = 0; i < all->n; i++)
        if (all->p[i] == f->pr)
            return true;
    if (f->p->parent)
        vec_push(all, f->pr);
    return true;
}

/**
 * Return the process that only documents of one site in frames have.
 * @param top (const Page*) the page of the tab
 * @param site (Str)
 * @return (FarProcess*) NULL: there are too many, or it could not be started
 */
FarProcess* far_frame_process(const Page* top, Str site) {
    Browser* b    = top->b;
    int n         = 0;
    Processes own = {0};
    for (FarProcess* pr = b->renderers; pr; pr = pr->next) {
        if (!pr->lost && str_eq(pr->who.site, site))
            return pr;
        n += !pr->lost && !pr->tabbed;
    }
    far_each(top, process_note, &own);
    const bool full = n >= FRAME_PROCESSES || own.n >= FRAME_SITES;
    vec_free(&own);
    return full ? NULL : far_process(b, site);
}

/**
 * Make the page of a frame.
 * @param up (Far*) around it
 * @param frame (u32)
 * @return (Page*)
 */
static Page* frame_new(Far* up, u32 frame) {
    View* v    = up->p->v;
    Element* e = keep(el_new(v->doc, NS_HTML, T_iframe));
    Page* p    = page_new_child(v, e, 0);
    UNUSED(frame);
    p->look    = up->p->look;
    p->hidden  = up->p->hidden;
    p->focused = false;
    return p;
}

/**
 * Note what the page around a frame says of it.
 * @param p (Page*) of the frame
 * @param b (const FarBox*)
 * @return (bool) others hear something new
 */
static bool describe(Page* p, const FarBox* b) {
    Element* e      = p->frame_el;
    const bool news = !str_eq(el_get(e, ATOM("allow")), b->allow) ||
                      !str_eq(el_get(e, A_src), b->src) ||
                      el_has(e, ATOM("allowfullscreen")) != b->fills;
    if (news) {
        el_set(e, ATOM("allow"), b->allow);
        el_set(e, A_src, b->src);
        if (b->fills)
            el_set(e, ATOM("allowfullscreen"), S(""));
        else
            el_remove_attr(e, ATOM("allowfullscreen"));
    }
    p->w    = (int)MAX(b->w, 1);
    p->hgt  = (int)MAX(b->h, 1);
    p->zoom = b->zoom > 0.05f && b->zoom < 20 ? b->zoom : 1;
    p->dark = b->dark;
    return news;
}

/**
 * Put the view of a document that has just been answered into the page of a frame.
 * @param p (Page*)
 * @param r (const NetResponse*)
 * @param a (const FarGuestAsk*)
 * @param sandbox (u32) of the element
 * @return (void)
 */
static void view_for(Page* p, const NetResponse* r, const FarGuestAsk* a, u32 sandbox) {
    Buf features   = {0};
    Str flags      = {0};
    Csp* csp       = csp_of(r);
    p->sandbox     = sandbox;
    p->csp_sandbox = csp_sandbox(csp, &flags) ? sandbox_parse(flags) : 0;
    Site* s        = sandboxed(p, SB_SAME_ORIGIN) ? site_opaque() : site_of_url(&r->raw_url);
    View *old = p->v, *v = view_new(p, r->raw_url.href, s, DOC_HTML, (Str){0});
    site_unref(s);
    v->scripting = false;
    page_blank(v);
    headers_get_all(&r->raw_headers, S("permissions-policy"), &features);
    set_own(&v->features, buf_str(&features));
    buf_free(&features);
    v->embed    = headers_embed(&r->raw_headers);
    v->isolates = headers_isolate(&r->raw_headers);
    v->site_keyed =
        str_eq(str_trim(headers_get(&r->raw_headers, S("origin-agent-cluster"))), S("?0"));
    v->bare   = str_starts(a->top, S(NET_BARE));
    View* top = top_of(p)->v;
    if (v->bare && !top->bare_part.n)
        set_own(&top->bare_part, a->top);
    v->beyond = near_beyond(MAX(r->raw_near, net_host_near(p->b->net, r->raw_url.host)));
    nav_say_referrer(v, &(Nav){.referrer = a->referrer, .policy = a->policy});
    view_drop(old);
    p->v = v;
    csp_unref(csp);
}

/**
 * Let the page of a frame live in the process for its document.
 * @param p (Page*)
 * @param pr (FarProcess*)
 * @param old (Far**) gets what it was before, for leave_old
 * @return (Far*)
 */
static Far* settle(Page* p, FarProcess* pr, Far** old) {
    *old = NULL;
    if (p->far && p->far->pr == pr)
        return p->far;
    *old   = p->far;
    p->far = NULL;
    return far_enter(pr, p, 0);
}

/**
 * Let go of the renderer that a frame was in before.
 * @param p (Page*)
 * @param old (Far*) or NULL
 * @return (void)
 */
static void leave_old(Page* p, Far* old) {
    Far* now = p->far;
    if (!old)
        return;
    p->far = old;
    far_drop(p);
    p->far = now;
    if (p->dead && now)
        far_leave(now);
}

/**
 * Drop the page of a frame.
 * @param f (Far*) of it, or NULL
 * @return (void)
 */
static void frame_drop(Far* f) {
    if (!f)
        return;
    Browser* b = f->p->b;
    Page* top  = top_of(f->p);
    engine_enter(b);
    page_drop(f->p);
    tell_kin(top);
    engine_leave(b);
}

/**
 * Tell whether an answer is to be saved, or none, or of a type that only a download takes, so that
 * the frame goes on showing what it has.
 * @param up (Far*) the page around it
 * @param r (const NetResponse*)
 * @param sandbox (u32) of the frame
 * @return (bool)
 */
static bool shows_nothing(Far* up, const NetResponse* r, u32 sandbox) {
    const Str how     = str_trim(headers_get(&r->raw_headers, S("content-disposition")));
    const bool attach = (how.n >= 10 && str_ieq(str_sub(how, 0, 10), S("attachment"))) ||
                        nav_unshowable(&r->raw_headers);
    const PageHost* h = far_host(up);
    if (attach && (!sandbox || sandbox & SB_DOWNLOADS) && h->download_from)
        h->download_from(h->ud, r->raw_url.href, S(""), page_origin(up->p), page_top_origin(up->p));
    return attach || r->raw_status == 204 || r->raw_status == 205;
}

/**
 * Begin with a document in a frame.
 * @param f (Far*)
 * @param r (const NetResponse*)
 * @param q (NetRequest*) taken
 * @param a (const FarGuestAsk*)
 * @return (void)
 */
static void begin(Far* f, const NetResponse* r, NetRequest* q, const FarGuestAsk* a) {
    Page* p  = f->p;
    Buf head = {0};
    tops_note(f->pr, page_top_origin(p));
    f->asked_by    = a->id;
    f->landed      = false;
    f->moved       = false;
    f->told_seen   = false;
    f->at          = 0;
    f->busy        = true;
    f->any         = false;
    f->state.typed = f->state.writes = f->state.fullscreen = f->attends = false;
    f->plays.n                                                          = 0;
    f->kin.n                                                            = 0;
    f->holes.n                                                          = 0;
    far_unlock(f, false);
    far_record_end(f, UINT32_MAX);
    far_record_look(f);
    far_pip_end(f);
    tell_kin(top_of(p));
    far_view(p);
    far_sheets(p, false);
    far_send(f, FM_START,
             &(FmStart){.url      = p->v->url.href,
                        .name     = str_sub(page_name(p), 0, 4096),
                        .referrer = str_sub(p->v->referrer, 0, 64 << 10),
                        .doc      = ++f->doc,
                        .how      = HIST_REPLACE,
                        .sandbox  = p->sandbox,
                        .discreet = page_discreet(p, p->v->url.href),
                        .mask     = page_mask(p),
                        .services = browser_service_mask(p->b, f->pr->who.site)});
    net_response_put(r, true, &head);
    far_give_document(f, q, buf_str(&head), S(""), false, S(""));
    buf_free(&head);
}

/**
 * Take the answer for a frame away from the renderer that has asked for it, if its document
 * belongs to another one.
 * @param pr (FarProcess*) that has asked
 * @param a (const FarGuestAsk*)
 * @param r (const NetResponse*) where the answer came from decides, and nothing that a renderer
 * says
 * @param q (NetRequest*) taken over when that gives a document
 * @param error (Buf*) gets what the renderer hears
 * @return (bool) false: the document is for it
 */
bool far_frame_takes(FarProcess* pr, const FarGuestAsk* a, const NetResponse* r, NetRequest* q,
                     Buf* error) {
    Browser* b = pr->b;
    Far* up    = far_of(pr, a->page);
    FarBox box = {.w = 300, .h = 150, .zoom = 1};
    Arena mem  = {0};
    Buf site   = {0};
    if (!b->apart || (up && top_of(up->p)->joins))
        return false;
    Far* f = up ? far_in(up, a->frame) : NULL;
    if (far_speaks_for(pr, r->raw_url.href)) {
        frame_drop(f);
        return false;
    }
    if (!up || !a->frame || up->leaving || !sandbox_site(r->raw_url.href, &site)) {
        buf_puts(error, S("blocked: there is no frame for this document"));
        net_cancel(q);
        buf_free(&site);
        return true;
    }
    Pack p = {.in = a->about, .mem = &mem};
    far_pack_box(&p, &box);
    engine_enter(b);
    box.sandbox = sandbox_both(box.sandbox, sandbox_both(up->p->sandbox, up->p->csp_sandbox));
    if (shows_nothing(up, r, box.sandbox)) {
        buf_puts(error, S(FAR_NOWHERE));
        net_cancel(q);
    } else {
        FarProcess* to = p.bad || top_of(up->p)->b->pages.n > 5 * FAR_KINS_MAX
                             ? NULL
                             : far_frame_process(top_of(up->p), buf_str(&site));
        if (!to) {
            buf_puts(error, S("crash: there is no process for the frame"));
            net_cancel(q);
        } else {
            Page* page = f ? f->p : frame_new(up, a->frame);
            describe(page, &box);
            page_set_name(page, box.name);
            view_for(page, r, a, box.sandbox);
            Far* old;
            f        = settle(page, to, &old);
            f->frame = a->frame;
            buf_puts(error, S(FAR_ELSEWHERE));
            buf_puts(error, page_origin(page));
            begin(f, r, q, a);
            leave_old(page, old);
        }
    }
    engine_leave(b);
    arena_free(&mem);
    buf_free(&site);
    return true;
}

/**
 * A renderer has given up a request: a document that it brought to a frame goes again, unless the
 * frame has it.
 * @param pr (FarProcess*)
 * @param page (u32)
 * @param id (u64)
 * @return (void)
 */
void far_frame_unasked(FarProcess* pr, u32 page, u64 id) {
    const Far* up = far_of(pr, page);
    for (size_t i = 0; up && id && i < up->p->frames.n; i++) {
        Far* c = up->p->frames.p[i]->far;
        if (c && c->asked_by == id && !c->landed) {
            frame_drop(c);
            return;
        }
    }
}

/**
 * A frame goes: nothing of the tab points to it any more.
 * @param f (Far*)
 * @return (void)
 */
void far_frame_left(Far* f) {
    Page* top = top_of(f->p);
    arena_free(&f->holes_mem);
    buf_free(&f->kin);
    if (top->far && top->far != f && top->far->tab) {
        FarTab* t = top->far->tab;
        t->focus  = t->focus == f->number ? top->far->number : t->focus;
        t->over   = t->over == f->number ? top->far->number : t->over;
    }
    far_tab_free(f);
}

/**
 * Free what a way holds.
 * @param w (FarWay*)
 * @return (void)
 */
static void way_free(FarWay* w) {
    Str* all[] = {&w->url, &w->method, &w->type, &w->body, &w->referrer, &w->policy, &w->origin};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        drop_own(all[i]);
}

/**
 * Return what is kept for a tab with frames.
 * @param f (Far*) any page of it
 * @return (FarTab*)
 */
FarTab* far_tab(Far* f) {
    Far* top = far_root(f);
    if (!top->tab) {
        top->tab        = xcalloc(1, sizeof *top->tab);
        top->tab->focus = top->tab->over = top->number;
    }
    return top->tab;
}

/**
 * Forget what is kept for a tab.
 * @param f (Far*) the page of it
 * @return (void)
 */
void far_tab_free(Far* f) {
    if (!f->tab)
        return;
    for (size_t i = 0; i < f->tab->ways.n; i++)
        way_free(&f->tab->ways.p[i]);
    vec_free(&f->tab->ways);
    free(f->tab);
    f->tab = NULL;
}

/**
 * Keep where a frame goes, and tell the page around it a number for that.
 * @param up (Far*) the page around it
 * @param frame (u32)
 * @param w (const FarWay*) copied
 * @param what (FrameNews) NEWS_GO or NEWS_ENTRY
 * @param replace (bool)
 * @return (void)
 */
static void way_tell(Far* up, u32 frame, const FarWay* w, FrameNews what, bool replace) {
    FarTab* t = far_tab(up);
    char text[32];
    FarWay own_way = {.id       = ++t->last,
                      .owner    = up->number,
                      .frame    = frame,
                      .anew     = w->anew,
                      .url      = own(w->url),
                      .method   = own(w->method),
                      .type     = own(w->type),
                      .body     = own(w->body),
                      .referrer = own(w->referrer),
                      .policy   = own(w->policy),
                      .origin   = own(w->origin)};
    if (t->ways.n >= WAYS_MAX) {
        way_free(&t->ways.p[0]);
        vec_remove(&t->ways, 0);
    }
    vec_push(&t->ways, own_way);
    snprintf(text, sizeof text, FAR_WAY "%u", own_way.id);
    far_post(up,
             (FmCall){.what = FAR_FRAME, .a = frame, .b = what, .c = replace, .text = str_c(text)});
}

/**
 * Find where a frame goes by what its renderer was told.
 * @param pr (const FarProcess*)
 * @param page (u32)
 * @param frame (u32)
 * @param url (Str)
 * @return (const FarWay*) NULL: it was told no such thing
 */
const FarWay* far_way(const FarProcess* pr, u32 page, u32 frame, Str url) {
    static const Str mark = S(FAR_WAY);
    const Far* f          = far_of((FarProcess*)pr, page);
    if (!f || !str_starts(url, mark) || url.n > mark.n + 10)
        return NULL;
    char digits[16] = {0};
    memcpy(digits, url.p + mark.n, url.n - mark.n);
    const u32 id    = (u32)strtoul(digits, NULL, 10);
    const FarTab* t = far_root(f)->tab;
    for (size_t i = 0; t && i < t->ways.n; i++)
        if (t->ways.p[i].id == id && t->ways.p[i].owner == page && t->ways.p[i].frame == frame)
            return &t->ways.p[i];
    return NULL;
}

/**
 * Find the page that a window is in, among those of a tab.
 * @param f (const Far*) who asks
 * @param a (FarAddress*) changed to that of the window where its document is
 * @return (Far*) NULL: there is none
 */
static Far* resolve(const Far* f, FarAddress* a) {
    const Page* top = top_of(f->p);
    for (FarProcess* pr = f->pr->b->renderers; pr; pr = pr->next) {
        Far* to = pr->lost ? NULL : far_of(pr, a->number);
        if (!to || top_of(to->p) != top)
            continue;
        Far* in = far_in(to, a->serial);
        if (in)
            *a = (FarAddress){in->number, 0};
        return in ? in : to;
    }
    return NULL;
}

/**
 * Tell whether a page is around another one.
 * @param up (const Far*)
 * @param f (const Far*)
 * @return (bool)
 */
static bool is_around(const Far* up, const Far* f) {
    for (const Page* p = f->p->parent; p; p = p->parent)
        if (p == up->p)
            return true;
    return false;
}

/**
 * Send a tab where one of its frames wants it, if that may.
 * @param f (Far*)
 * @param m (const FmGo*)
 * @param body (Str)
 * @return (void)
 */
static void send_tab(Far* f, const FmGo* m, Str body) {
    Page *p = f->p, *top = top_of(p);
    if (!page_may_navigate(top, p, m->url)) {
        page_console(p, 3, S("A frame may not send the tab elsewhere without a click"), S(""), 0);
        return;
    }
    nav_far(top, m->url, m->method, m->type, body,
            (FarOrigin){.referrer = far_speaks_for(f->pr, m->referrer) ? m->referrer : S(""),
                        .policy   = m->policy,
                        .replace  = m->how != HIST_PUSH,
                        .by       = p});
}

/**
 * Go where the document of a frame wants to go itself, or wants another window to.
 * @param f (Far*)
 * @param m (const FmGo*) whose document is on show, and whose address was judged
 * @param body (Str)
 * @return (bool) false: it is for the tab of f, which is its page
 */
bool far_frame_goes(Far* f, const FmGo* m, Str body) {
    FarAddress a = {m->number, m->serial};
    Far* to      = m->number ? resolve(f, &a) : f;
    if (!far_up(f) && !m->number)
        return false;
    if (!to)
        return true;
    if (!far_up(to) && !a.serial) {
        send_tab(f, m, body);
        return true;
    }
    if (to != f && !is_around(f, to) && (sandboxed(f->p, SB_TOP) || !page_same_origin(f->p, to->p)))
        return true;
    const FarWay w = {.url      = m->how == HIST_RELOAD ? to->p->v->url.href : m->url,
                      .method   = m->method,
                      .type     = m->type,
                      .body     = body,
                      .referrer = far_speaks_for(f->pr, m->referrer) ? m->referrer : S(""),
                      .policy   = m->policy,
                      .origin   = page_origin(f->p),
                      .anew     = m->how == HIST_RELOAD || m->anew};
    if (a.serial)
        way_tell(to, a.serial, &w, NEWS_GO, m->how != HIST_PUSH);
    else
        way_tell(far_up(to), to->frame, &w, NEWS_GO, m->how != HIST_PUSH);
    return true;
}

/**
 * Tell the page around a frame that its document has another address or entry.
 * @param f (Far*)
 * @param replace (bool)
 * @return (void)
 */
static void entry_tell(Far* f, bool replace) {
    way_tell(far_up(f), f->frame,
             &(FarWay){.url = f->p->v->url.href, .origin = page_origin(f->p), .method = S("GET")},
             NEWS_ENTRY, replace);
}

/**
 * Note another address or entry of the document in a frame.
 * @param f (Far*)
 * @param m (const FmEntry*) of the origin of the document
 * @return (void)
 */
void far_frame_entry(Far* f, const FmEntry* m) {
    View* v = f->p->v;
    Url u;
    if ((int)m->at > f->at + 1 || !url_parse(m->url, NULL, &u))
        return;
    const bool back  = (int)m->at<f->at, more = (int)m->at> f->at;
    const bool moved = !str_eq(v->url.href, u.href);
    f->at            = (int)m->at;
    url_free(&v->url);
    v->url = u;
    if (!f->landed)
        f->moved = true;
    else if (more || (moved && !back))
        entry_tell(f, !more);
}

/**
 * Note the ports that go along with a message.
 * @param from (FarProcess*)
 * @param to (FarProcess*)
 * @param bytes (Str)
 * @return (bool) false: it is no message, or has a port that is somebody's already
 */
static bool ports_note(FarProcess* from, FarProcess* to, Str bytes) {
    u64 ids[100];
    const size_t n = web_wires_in(bytes, ids, ARRAY_LEN(ids));
    if (n > ARRAY_LEN(ids) || g_ports.n + n > PORTS_MAX || (n && from == to))
        return false;
    size_t own = n;
    for (size_t k = 0; n && k < g_ports.n; k++)
        own += g_ports.p[k].a == from;
    if (n && own > PORTS_OWN)
        return false;
    for (size_t i = 0; i < n; i++)
        for (size_t k = 0; k < g_ports.n; k++)
            if (g_ports.p[k].id == ids[i])
                return false;
    for (size_t i = 0; i < n; i++)
        vec_push(&g_ports, ((FarPort){ids[i], from, to}));
    return true;
}

/**
 * Give a message to a page of another renderer.
 * @param f (Far*) whose script sends it
 * @param to (Far*) NULL: it is gone
 * @param m (const FmAsk*)
 * @param x (FarPosted) its origin and what it is for are filled in here
 * @param serial (u32) of a frame in there, or 0
 * @return (bool) false: f speaks for others
 */
bool far_bring(Far* f, Far* to, const FmAsk* m, FarPosted x, u32 serial) {
    if (!far_origin_of(f->pr, m->top))
        return false;
    if (!to || to->leaving || (m->a.n && !far_speaks_for(to->pr, m->a)) ||
        !ports_note(f->pr, to->pr, x.bytes))
        return true;
    Buf b    = {0};
    x.origin = m->top;
    x.want   = m->a;
    far_pack_posted(&(Pack){.out = &b}, &x);
    far_post(to, (FmCall){.what = FAR_POSTED,
                          .a    = serial,
                          .b    = m->what == FAR_TIE_POST ? m->n : 0,
                          .text = buf_str(&b)});
    buf_free(&b);
    return true;
}

/**
 * Bring a message to a window of another renderer.
 * @param f (Far*) whose script sends it
 * @param m (const FmAsk*)
 * @param all (Str) its block
 * @return (bool) false: f speaks for others
 */
static bool on_post(Far* f, const FmAsk* m, Str all) {
    FarAddress ends[2];
    if (all.n < sizeof ends)
        return false;
    memcpy(ends, all.p, sizeof ends);
    const Str bytes = str_sub(all, sizeof ends, all.n);
    if (ends[1].number != f->number)
        return false;
    Far* to = resolve(f, &ends[0]);
    return far_bring(f, to, m, (FarPosted){.from = ends[1], .bytes = bytes}, ends[0].serial);
}

/**
 * Tell a renderer something about a port.
 * @param pr (FarProcess*)
 * @param over (bool)
 * @param all (Str) the number, and a message
 * @return (void)
 */
static void port_say(FarProcess* pr, bool over, Str all) {
    for (size_t i = 0; i < pr->pages.n; i++)
        if (!pr->pages.p[i]->leaving) {
            far_post(pr->pages.p[i], (FmCall){.what = FAR_PORT_IS, .a = over, .text = all});
            return;
        }
}

/**
 * Pass on what a renderer sends by one of its ports.
 * @param pr (FarProcess*)
 * @param m (const FmAsk*)
 * @return (bool) false: only one that was taken over says that
 */
bool far_port_tell(FarProcess* pr, const FmAsk* m) {
    u64 id;
    buf_puts(&pr->now, m->b);
    const Str all = buf_str(&pr->now);
    if (all.n < sizeof id)
        return false;
    memcpy(&id, all.p, sizeof id);
    for (size_t i = 0; i < g_ports.n; i++) {
        const FarPort x = g_ports.p[i];
        if (x.id != id || (x.a != pr && x.b != pr))
            continue;
        FarProcess* to = x.a == pr ? x.b : x.a;
        if (m->n)
            vec_remove(&g_ports, i);
        if (m->n || ports_note(pr, to, str_sub(all, sizeof id, all.n)))
            port_say(to, m->n, m->n ? str_sub(all, 0, sizeof id) : all);
        return true;
    }
    return true;
}

/**
 * A renderer is over: the other halves of its ports hear that they are closed.
 * @param pr (const FarProcess*)
 * @return (void)
 */
void far_ports_end(const FarProcess* pr) {
    for (size_t i = g_ports.n; i-- > 0;) {
        const FarPort x = g_ports.p[i];
        if (x.a != pr && x.b != pr)
            continue;
        vec_remove(&g_ports, i);
        FarProcess* to = x.a == pr ? x.b : x.a;
        if (!to->lost)
            port_say(to, true, str_n((const char*)&x.id, sizeof x.id));
    }
}

/**
 * Take in which frames a page has.
 * @param f (Far*)
 * @param bytes (Str)
 * @return (bool) false: that is no such list, or there are too many of them
 */
static bool on_kin(Far* f, Str bytes) {
    Arena mem     = {0};
    Pack p        = {.in = bytes, .mem = &mem};
    FarKin k      = {0};
    const f64 now = now_ms();
    if (now - f->kin_since > KIN_MS) {
        f->kin_since = now;
        f->kin_said  = 0;
    }
    if (++f->kin_said > KIN_MOST)
        return false;
    far_pack_kin(&p, &k);
    for (u32 i = 0; i < k.n && !p.bad; i++)
        if (k.p[i].origin.n && !far_speaks_for(f->pr, k.p[i].origin))
            k.p[i].origin = S("null");
    if (!p.bad) {
        set_own(&f->p->v->features, f->p->parent ? f->p->v->features : k.features);
        f->kin.n = 0;
        far_pack_kin(&(Pack){.out = &f->kin}, &k);
        if (far_has_frames(top_of(f->p)))
            tell_kin(top_of(f->p));
    }
    arena_free(&mem);
    return !p.bad;
}

/**
 * The page around a frame has it now, and hears what has become of its document until then.
 * @param f (Far*) in the frame
 * @return (void)
 */
static void land(Far* f) {
    f->landed = true;
    if (f->moved)
        entry_tell(f, true);
    f->moved = false;
    if (!f->busy)
        news(f, NEWS_LOADED, 0, S(""));
}

/**
 * Take in the place of a frame.
 * @param f (Far*) the page around it
 * @param frame (u32)
 * @param bytes (Str)
 * @return (bool)
 */
static bool on_box(Far* f, u32 frame, Str bytes) {
    Arena mem = {0};
    FarBox b  = {0};
    Pack p    = {.in = bytes, .mem = &mem};
    Far* c    = far_in(f, frame);
    far_pack_box(&p, &b);
    if (!p.bad && !c)
        far_post(f, (FmCall){.what = FAR_FRAME, .a = frame, .b = NEWS_CRASHED});
    if (!p.bad && c) {
        if (!c->landed)
            land(c);
        if (describe(c->p, &b))
            tell_kin(top_of(c->p));
        far_view(c->p);
        if (!c->told_seen || memcmp(&c->seen, &b.seen, sizeof b.seen)) {
            c->seen      = b.seen;
            c->told_seen = true;
            far_post(c, (FmCall){.what = FAR_SEEN,
                                 .text = str_n((const char*)&c->seen, sizeof c->seen)});
        }
    }
    arena_free(&mem);
    return !p.bad;
}

/**
 * Do what a page says about a frame of it.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param all (Str)
 * @return (bool) false: only one that was taken over says that
 */
static bool about_frame(Far* f, const FmAsk* m, Str all) {
    Far* c = far_in(f, m->n);
    u32 at;
    Point by;
    switch (m->what) {
    case FAR_LOST:
        frame_drop(c);
        return true;
    case FAR_STEP:
        if (all.n != sizeof at)
            return false;
        memcpy(&at, all.p, sizeof at);
        if (c && at < 10000) {
            c->at = (int)at;
            far_send(c, FM_HISTORY, &(FmHistory){at});
        }
        return true;
    case FAR_PART: {
        const ptrdiff_t end = c ? str_find_ch(c->p->v->url.href, '#') : 0;
        const Str now       = c ? c->p->v->url.href : S("");
        const ptrdiff_t cut = str_find_ch(m->a, '#');
        if (c && cut > 0 &&
            str_eq(str_sub(m->a, 0, (size_t)cut), str_sub(now, 0, end < 0 ? now.n : (size_t)end)))
            far_post(c, (FmCall){.what = FAR_FRAGMENT, .text = m->a});
        return true;
    }
    case FAR_CHAIN:
        if (all.n != sizeof by)
            return false;
        memcpy(&by, all.p, sizeof by);
        if (isfinite(by.x) && isfinite(by.y))
            news(f, NEWS_WHEEL, 0, all);
        return true;
    case FAR_REVEAL:
        news(f, NEWS_REVEAL, 0, S(""));
        return true;
    default:
        return false;
    }
}

/**
 * Do what a page tells about frames, or a frame about itself.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param ok (bool*) false: only one that was taken over says that
 * @return (bool) false: it is about something else
 */
bool far_frame_tell(Far* f, const FmAsk* m, bool* ok) {
    if (m->what < FAR_KIN || m->what > FAR_REVEAL || m->what == FAR_PORT)
        return false;
    *ok = true;
    if (!f->pr->b->apart || m->doc != f->doc)
        return true;
    buf_puts(&f->pr->now, m->b);
    const Str all = buf_str(&f->pr->now);
    if (m->what == FAR_TIE_POST || m->what == FAR_TIE_CLOSE) {
        *ok = far_tie_tell(f, m, all);
        return true;
    }
    engine_enter(f->pr->b);
    Browser* b = f->pr->b;
    if (m->what == FAR_KIN)
        *ok = on_kin(f, all);
    else if (m->what == FAR_BOX)
        *ok = on_box(f, m->n, all);
    else if (m->what == FAR_POST)
        *ok = on_post(f, m, all);
    else if (m->what == FAR_PASS)
        *ok = far_passed(f, m->n, all);
    else if (m->what == FAR_FOCUS)
        *ok = far_focused(f, m->n, all);
    else
        *ok = about_frame(f, m, all);
    engine_leave(b);
    return true;
}

/**
 * A page has told of its state: what is around it hears when it is there, or fills the screen.
 * @param f (Far*)
 * @param was_busy (bool)
 * @param was_filled (bool)
 * @return (void)
 */
void far_frame_state(Far* f, bool was_busy, bool was_filled) {
    if (far_up(f) && was_busy && !f->busy)
        news(f, NEWS_LOADED, 0, S(""));
    if (was_filled == f->state.fullscreen)
        return;
    if (far_up(f) && (was_filled || page_feature(f->p, S("fullscreen"))))
        news(f, NEWS_FILLS, f->state.fullscreen, S(""));
    for (size_t i = 0; was_filled && i < f->p->frames.n; i++) {
        Far* c = f->p->frames.p[i]->far;
        if (c && c->state.fullscreen)
            far_post(c, (FmCall){.what = FAR_UNFILL});
    }
}

typedef struct Turn {
    f64 end;
    bool more;
    Far* lost;
    VEC(FarProcess*) seen;
} Turn;

/**
 * Note the process of a frame, and whether it is over.
 * @param f (Far*)
 * @param ud (void*) Turn
 * @return (bool)
 */
static bool note_process(Far* f, void* ud) {
    Turn* t = ud;
    if (!f->p->parent)
        return true;
    if (f->pr->lost)
        t->lost = f;
    for (size_t i = 0; i < t->seen.n; i++)
        if (t->seen.p[i] == f->pr)
            return true;
    vec_push(&t->seen, f->pr);
    return true;
}

/**
 * Tell whether a process is still there.
 * @param b (const Browser*)
 * @param pr (const FarProcess*) only compared
 * @return (bool)
 */
static bool is_there(const Browser* b, const FarProcess* pr) {
    for (const FarProcess* x = b->renderers; x; x = x->next)
        if (x == pr)
            return true;
    return false;
}

/**
 * Take in what the processes of the frames of a tab have said.
 * @param top (Page*)
 * @param end (f64) when to stop
 * @return (bool) true: nothing is left to do now
 */
bool far_frames_step(Page* top, f64 end) {
    Turn t     = {.end = end};
    Browser* b = top->b;
    if (!far_has_frames(top))
        return true;
    engine_enter(b);
    far_each(top, note_process, &t);
    for (size_t i = 0; i < t.seen.n && !top->dead; i++) {
        FarProcess* pr = t.seen.p[i];
        IpcResult r    = IPC_NOTHING;
        if (!is_there(b, pr) || pr->lost)
            continue;
        far_flush(pr);
        do
            r = far_take(pr, 0);
        while (r == IPC_GOT && is_there(b, pr) && !top->dead && now_ms() < end);
        t.more |= r != IPC_NOTHING;
    }
    vec_free(&t.seen);
    t.lost = NULL;
    far_each(top, note_process, &t);
    vec_free(&t.seen);
    if (t.lost && !top->dead) {
        news(t.lost, NEWS_CRASHED, 0, S(""));
        frame_drop(t.lost);
        t.more = true;
    }
    if (t.more)
        net_nudge(b->net);
    engine_leave(b);
    return !t.more;
}

/**
 * Take the time at which a frame has something to do.
 * @param f (Far*)
 * @param ud (void*) f64
 * @return (bool)
 */
static bool wake_of(Far* f, void* ud) {
    f64* at = ud;
    if (f->p->parent)
        *at = MIN(*at, f->pr->lost ? 0 : far_next_wake(f->p));
    return true;
}

/**
 * Tell when far_frames_step has something to do, beside what the processes say.
 * @param top (const Page*)
 * @return (f64)
 */
f64 far_frames_wake(const Page* top) {
    f64 at = INFINITY;
    if (top->frames.n)
        far_each(top, wake_of, &at);
    return at;
}

/**
 * Tell the frames of a page how that looks now.
 * @param p (Page*)
 * @return (void)
 */
void far_frames_view(Page* p) {
    const Far* top = p->far ? far_root(p->far) : NULL;
    for (size_t i = 0; top && i < p->frames.n; i++) {
        Page* c = p->frames.p[i];
        if (!c->far)
            continue;
        c->hidden  = p->hidden;
        c->dpr     = p->dpr;
        c->look    = p->look;
        c->focused = top->p->focused && far_on_path(c->far);
        far_view(c);
    }
}
