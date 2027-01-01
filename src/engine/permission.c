#include "internal.h"
#include "far.h"

/**
 * Cut the next item off a list of origins: a word, or a string without its quotes.
 * @param rest (Str*)
 * @param out (Str*)
 * @param quoted (bool*)
 * @return (bool) false at the end
 */
static bool next_origin(Str* rest, Str* out, bool* quoted) {
    size_t i = 0;
    while (i < rest->n && ch_ws((u8)rest->p[i]))
        i++;
    if (i == rest->n)
        return false;
    char q   = rest->p[i];
    *quoted  = q == '"' || q == '\'';
    size_t a = i + *quoted, b = a;
    while (b < rest->n && (*quoted ? rest->p[b] != q : !ch_ws((u8)rest->p[b])))
        b++;
    *out  = str_sub(*rest, a, b);
    *rest = str_sub(*rest, MIN(b + *quoted, rest->n), rest->n);
    return true;
}

/**
 * Find the origins that a Permissions-Policy header, "camera=(self), usb=()", gives a feature to.
 * @param header (Str)
 * @param feature (Str)
 * @param list (Str*) borrowed; without the brackets
 * @return (bool) false when the header does not speak of it
 */
static bool header_list(Str header, Str feature, Str* list) {
    bool found = false;
    while (header.n) {
        size_t i = 0;
        for (bool string = false; i < header.n && (string || header.p[i] != ','); i++)
            string ^= header.p[i] == '"';
        Str one      = str_trim(str_sub(header, 0, i));
        header       = str_sub(header, MIN(i + 1, header.n), header.n);
        ptrdiff_t eq = str_find_ch(one, '=');
        if (eq < 0 || !str_eq(str_trim(str_sub(one, 0, (size_t)eq)), feature))
            continue;
        Str value     = str_trim(str_sub(one, (size_t)eq + 1, one.n));
        bool brackets = str_starts(value, S("("));
        ptrdiff_t end = str_find_ch(value, brackets ? ')' : ';');
        *list         = str_sub(value, brackets, end < 0 ? value.n : (size_t)end);
        found         = true;
    }
    return found;
}

/**
 * Find the origins that the allow attribute of a frame gives a feature to: "camera 'src'; ...".
 * @param allow (Str)
 * @param feature (Str)
 * @param list (Str*) borrowed; empty stands for 'src'
 * @return (bool) false when the attribute does not speak of it
 */
static bool attribute_list(Str allow, Str feature, Str* list) {
    bool found = false;
    while (allow.n) {
        ptrdiff_t semi = str_find_ch(allow, ';');
        Str one        = str_trim(semi < 0 ? allow : str_sub(allow, 0, (size_t)semi));
        allow          = semi < 0 ? (Str){0} : str_sub(allow, (size_t)semi + 1, allow.n);
        size_t i       = 0;
        while (i < one.n && !ch_ws((u8)one.p[i]))
            i++;
        if (!str_ieq(str_sub(one, 0, i), feature))
            continue;
        *list = str_trim(str_sub(one, i, one.n));
        found = true;
    }
    return found;
}

/**
 * Tell whether an address has the origin of a document; a star stands for all hosts below one.
 * @param address (Str)
 * @param site (const Site*) of the document
 * @return (bool)
 */
static bool names_origin(Str address, const Site* site) {
    ptrdiff_t star = str_find(address, S("://*."));
    if (site->opaque)
        return false;
    if (star > 0) {
        Str scheme = str_sub(address, 0, (size_t)star + 3),
            under  = str_sub(address, (size_t)star + 4, address.n);
        return str_starts(site->ser, scheme) && str_ends(site->ser, under);
    }
    Url u;
    if (!url_parse(address, NULL, &u))
        return false;
    Buf b = {0};
    url_origin(&u, &b);
    bool same = str_eq(buf_str(&b), site->ser);
    buf_free(&b);
    url_free(&u);
    return same;
}

/**
 * Tell whether a frame still shows the site that its src names, in a sandbox or not.
 * @param at (Str) the address that src stands for
 * @param now (const Url*) of the document
 * @return (bool)
 */
static bool at_src(Str at, const Url* now) {
    Url u;
    if (!url_parse(at, NULL, &u))
        return false;
    bool http = str_starts(at, S("http"));
    bool same = str_eq(u.scheme, now->scheme);
    Buf a = {0}, b = {0};
    url_origin(&u, &a);
    url_origin(now, &b);
    same = same && (!http || str_eq(buf_str(&a), buf_str(&b)));
    buf_free(&a);
    buf_free(&b);
    url_free(&u);
    return same;
}

/**
 * Tell whether a list of origins in a policy of p includes a document.
 * @param list (Str)
 * @param p (const Page*) whose policy it is
 * @param who (const Site*) of the document
 * @return (bool)
 */
static bool list_has(Str list, const Page* p, const Site* who) {
    Str one;
    bool quoted;
    while (next_origin(&list, &one, &quoted)) {
        if (str_eq(one, S("*")) || (str_eq(one, S("self")) && site_same(p->v->site, who)))
            return true;
        if (str_eq(one, S("none")) || str_eq(one, S("self")))
            continue;
        if (names_origin(one, who))
            return true;
    }
    return false;
}

/**
 * Tell whether the header of a document leaves a feature to another document.
 * @param p (const Page*)
 * @param feature (Str)
 * @param who (const Site*) of the other document
 * @return (bool)
 */
static bool header_gives(const Page* p, Str feature, const Site* who) {
    Str list;
    return !header_list(p->v->features, feature, &list) || list_has(list, p, who);
}

/**
 * Tell whether the page around a frame hands a feature on to it.
 * @param p (const Page*) a frame
 * @param feature (Str)
 * @param open (bool) all frames have it, unless the page says otherwise
 * @param who (const Site*) of the document in the frame
 * @param at (const Url*) its address
 * @return (bool)
 */
static bool frame_gets(const Page* p, Str feature, bool open, const Site* who, const Url* at) {
    const Page* up   = p->parent;
    const Element* f = p->frame_el;
    Str list;
    if (!f || !up->v)
        return false;
    if (attribute_list(el_get(f, ATOM("allow")), feature, &list)) {
        Str src = el_get(f, A_src);
        if (list.n && !str_eq(list, S("'src'")))
            return list_has(list, up, who);
        if (!src.n || el_has(f, A_srcdoc))
            return site_same(up->v->site, who);
        Arena a   = {0};
        Str named = view_url_of(up->v, &a, src);
        bool same = at_src(named, at);
        arena_free(&a);
        return same;
    }
    return open || site_same(up->v->site, who) ||
           (str_eq(feature, S("fullscreen")) && el_has(f, ATOM("allowfullscreen")));
}

/**
 * Tell whether the pages around a frame leave a feature to the document in it.
 * @param p (const Page*)
 * @param feature (Str)
 * @param open (bool) as for frame_gets
 * @param who (const Site*) of the document in p
 * @param at (const Url*) its address
 * @return (bool)
 */
static bool handed_down(const Page* p, Str feature, bool open, const Site* who, const Url* at) {
    for (const Page* f = p; f->parent; f = f->parent) {
        const Site* site = f == p ? who : f->v->site;
        const Url* url   = f == p ? at : &f->v->url;
        if (!header_gives(f->parent, feature, f->parent->v->site) ||
            !header_gives(f->parent, feature, site) || !frame_gets(f, feature, open, site, url))
            return false;
    }
    return true;
}

/**
 * Tell whether Permissions Policy lets a document use a feature.
 * @param p (Page*)
 * @param feature (Str)
 * @param open (bool) as for frame_gets
 * @return (bool)
 */
static bool has_feature(Page* p, Str feature, bool open) {
    return p && !p->dead && header_gives(p, feature, p->v->site) &&
           handed_down(p, feature, open, p->v->site, &p->v->url);
}

/**
 * Tell whether the document that a frame is about to load may use a feature that all have unless it
 * is taken away; what that document says of itself is not known yet.
 * @param p (Page*)
 * @param feature (Str)
 * @param url (Str) what it loads
 * @return (bool)
 */
bool page_next_feature_open(Page* p, Str feature, Str url) {
    Url u;
    if (p->dead || !url_parse(url, NULL, &u))
        return false;
    Site* who = site_of_url(&u);
    bool r    = handed_down(p, feature, true, who, &u);
    site_unref(who);
    url_free(&u);
    return r;
}

/**
 * Tell whether Permissions Policy lets a document use a feature that is meant for the site itself
 * unless it is given away.
 * @param p (Page*)
 * @param feature (Str)
 * @return (bool)
 */
bool page_feature(Page* p, Str feature) { return has_feature(p, feature, false); }

/**
 * Tell whether Permissions Policy lets a document use a feature that all have unless it is taken
 * away.
 * @param p (Page*)
 * @param feature (Str)
 * @return (bool)
 */
bool page_feature_open(Page* p, Str feature) { return has_feature(p, feature, true); }

/**
 * Tell what the user said about a permission of the site that a document is shown on.
 * @param p (Page*)
 * @param what (Permission)
 * @return (PermState)
 */
PermState page_permission(Page* p, Permission what) {
    static const char* const features[PERM__N] = {
        [PERM_LOCATION] = "geolocation",     [PERM_CAMERA] = "camera",
        [PERM_MICROPHONE] = "microphone",    [PERM_CLIPBOARD] = "clipboard-read",
        [PERM_SCREEN] = "display-capture",   [PERM_DEVICES] = "local-network",
        [PERM_PROGRAMS] = "loopback-network"};
    if (!p || p->dead || what >= PERM__N)
        return PERM_BLOCK;
    Page* top  = top_of(p);
    bool harms = what < PERM_POPUPS || what > PERM_DOWNLOADS;
    if (harms && (features[what] ? !page_feature(p, str_c(features[what]))
                                 : !site_same(p->v->site, top->v->site)))
        return PERM_BLOCK;
    const PageHost* h = &root_of(p)->h;
    if (harms && (top->v->site->opaque || top->v->is_error || !h->permission))
        return PERM_BLOCK;
    return h->permission ? h->permission(h->ud, top->v->site->ser, what) : PERM_ALLOW;
}

/**
 * Put a question to the user for a document.
 * @param p (Page*)
 * @param what (u32) bits of Permission
 * @return (u32) its ticket, or 0 when nobody is asked
 */
u32 page_request(Page* p, u32 what) {
    Page* top = p && !p->dead ? root_of(p) : NULL;
    if (!top || top->dead || !top->h.ask || p->v->dead || p->v->in_unload)
        return 0;
    f64 active = page_last_activation(p);
    PageAsk a  = {.ticket  = MAX(1u, ++p->b->tickets),
                  .what    = what,
                  .origin  = top_of(p)->v->site->ser,
                  .clicked = active > 0 && now_ms() - active < 5000};
    vec_push(&p->b->asks, (struct Ask){a.ticket, p->v->id});
    if (top->h.ask(top->h.ud, &a))
        return a.ticket;
    vec_pop(&p->b->asks);
    return 0;
}

/**
 * Take a question back.
 * @param p (Page*)
 * @param ticket (u32)
 * @return (void)
 */
void page_unrequest(Page* p, u32 ticket) {
    const Page* top = root_of(p);
    for (size_t i = p->b->asks.n; i-- > 0;)
        if (p->b->asks.p[i].ticket == ticket)
            vec_remove(&p->b->asks, i);
    if (top->h.ask_over)
        top->h.ask_over(top->h.ud, ticket);
}

/**
 * Bring the answer of the user to the document that asked.
 * @param p (Page*) a tab
 * @param ticket (u32)
 * @param granted (u32) bits of Permission
 * @return (void)
 */
void page_answer(Page* p, u32 ticket, u32 granted) {
    if (!p || p->dead)
        return;
    if (p->far) {
        far_answer(p, ticket, granted);
        return;
    }
    u32 id = 0;
    for (size_t i = 0; i < p->b->asks.n && !id; i++)
        if (p->b->asks.p[i].ticket == ticket) {
            id = p->b->asks.p[i].view;
            vec_remove(&p->b->asks, i);
        }
    engine_enter(p->b);
    near_answered(p->b, ticket, granted);
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        if (id && vs.p[i]->id == id && !vs.p[i]->dead && vs.p[i]->web)
            web_answered(vs.p[i]->web, ticket, granted);
    vec_free(&vs);
    engine_leave(p->b);
}

/**
 * Tell the scripts of a tab that the user changed what sites may do.
 * @param p (Page*) a tab
 * @return (void)
 */
void page_permissions_changed(Page* p) {
    if (!p || p->dead)
        return;
    if (p->far) {
        far_post_all(p, (FmCall){.what = FAR_PERMITS});
        return;
    }
    engine_enter(p->b);
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        if (!vs.p[i]->dead && vs.p[i]->web)
            web_permissions_changed(vs.p[i]->web);
    vec_free(&vs);
    engine_leave(p->b);
}

/**
 * Tell whether a document of a tab waits for positions.
 * @param top (Page*)
 * @return (bool)
 */
static bool locating(Page* top) {
    bool on     = false;
    ViewList vs = {0};
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n; i++)
        on |= vs.p[i]->locating && !vs.p[i]->dead;
    vec_free(&vs);
    return on;
}

/**
 * Begin or end to wait for positions in a document.
 * @param p (Page*)
 * @param on (bool)
 * @return (void)
 */
void page_locate(Page* p, bool on) {
    if (!p || p->v->locating == on)
        return;
    Page* top           = root_of(p);
    bool was            = locating(top);
    p->v->locating      = on;
    bool now            = locating(top);
    const PageActs* act = page_acts(top);
    if (act->placed && on)
        page_located(top, &act->fix);
    else if (!act->placed && was != now && top->h.locate)
        top->h.locate(top->h.ud, now);
}

/**
 * Bring a position, or the news that there is none, to the documents that wait for it.
 * @param p (Page*) a tab
 * @param f (const GeoFix*)
 * @return (void)
 */
void page_located(Page* p, const GeoFix* f) {
    if (!p || p->dead)
        return;
    if (p->far) {
        far_located(p, f);
        return;
    }
    engine_enter(p->b);
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        if (vs.p[i]->locating && !vs.p[i]->dead && vs.p[i]->web)
            web_located(vs.p[i]->web, f);
    vec_free(&vs);
    engine_leave(p->b);
}

/**
 * Show a notification of a document.
 * @param p (Page*)
 * @param n (WebNotice*) gets its id and origin
 * @return (u32) the id, or 0 when it is not shown
 */
u32 page_notify(Page* p, WebNotice* n) {
    Page* top = p && !p->dead ? root_of(p) : NULL;
    if (!top || !top->h.notify || page_permission(p, PERM_NOTIFY) != PERM_ALLOW)
        return 0;
    n->id     = MAX(1u, ++p->b->notices);
    n->origin = top_of(p)->v->site->ser;
    n->url    = p->v->url.href;
    return top->h.notify(top->h.ud, n) ? n->id : 0;
}

/**
 * Take a notification away.
 * @param p (Page*)
 * @param id (u32)
 * @return (void)
 */
void page_notify_close(Page* p, u32 id) {
    Page* top = p ? root_of(p) : NULL;
    if (top && top->h.notify_close)
        top->h.notify_close(top->h.ud, id);
}

/**
 * Tell the scripts of a tab what became of a notification.
 * @param p (Page*) a tab
 * @param id (u32)
 * @param e (NoticeEvent)
 * @return (void)
 */
void page_noticed(Page* p, u32 id, NoticeEvent e) {
    if (!p || p->dead)
        return;
    if (p->far) {
        far_call(p, (FmCall){.what = FAR_NOTICED, .a = id, .b = e}, NULL, NULL, 0);
        return;
    }
    engine_enter(p->b);
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++) {
        if (vs.p[i]->dead || !vs.p[i]->web)
            continue;
        if (e == NOTICE_CLICKED && web_has_notice(vs.p[i]->web, id))
            view_activated(vs.p[i]);
        web_noticed(vs.p[i]->web, id, e);
    }
    vec_free(&vs);
    engine_leave(p->b);
}

/**
 * List the cameras and microphones of this computer.
 * @param p (Page*)
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
int page_devices(Page* p, CaptureDevice* out, int max) {
    Page* top = p && !p->dead ? root_of(p) : NULL;
    return top && top->h.devices ? top->h.devices(top->h.ud, out, max) : 0;
}

/**
 * Tell the host what a tab records in all of its documents.
 * @param top (Page*)
 * @return (void)
 */
static void tell_capture(Page* top) {
    u32 what    = 0;
    ViewList vs = {0};
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n; i++)
        what |= vs.p[i]->dead ? 0 : vs.p[i]->capturing;
    vec_free(&vs);
    if (top->h.capture)
        top->h.capture(top->h.ud, what);
}

/**
 * Say what a document records from now on.
 * @param p (Page*)
 * @param what (u32) bits of Permission
 * @return (void)
 */
void page_capture(Page* p, u32 what) {
    if (!p || p->dead)
        return;
    p->v->capturing = what;
    tell_capture(root_of(p));
}

/**
 * Open a device for a document that may use it.
 * @param p (Page*)
 * @param wish (const CaptureWish*)
 * @return (struct LiveSource*) with a reference; NULL when it cannot be used
 */
struct LiveSource* page_record(Page* p, const CaptureWish* wish) {
    Page* top = p && !p->dead ? root_of(p) : NULL;
    return top && top->h.record && page_permission(p, wish->what) == PERM_ALLOW
               ? top->h.record(top->h.ud, wish)
               : NULL;
}

/**
 * End the recordings of a tab because the user says so.
 * @param p (Page*) a tab
 * @param what (u32) bits of Permission
 * @return (void)
 */
void page_stop_capture(Page* p, u32 what) {
    if (!p || p->dead)
        return;
    if (p->far) {
        far_unrecord(p, what);
        return;
    }
    engine_enter(p->b);
    ViewList vs = {0};
    views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        if (!vs.p[i]->dead && vs.p[i]->web && vs.p[i]->capturing & what)
            web_stop_capture(vs.p[i]->web, what);
    vec_free(&vs);
    engine_leave(p->b);
}

/**
 * Read the text of the clipboard for a page that may.
 * @param p (Page*)
 * @param out (Buf*)
 * @return (bool)
 */
bool page_clipboard_read(Page* p, Buf* out) {
    Page* top = p && !p->dead ? root_of(p) : NULL;
    return top && top->h.clipboard && page_permission(p, PERM_CLIPBOARD) == PERM_ALLOW &&
           (!top->h.attended || top->h.attended(top->h.ud)) &&
           top->h.clipboard(top->h.ud, false, out);
}

/**
 * A document goes: take back its questions, and end its positions and recordings.
 * @param v (View*) already marked as dead
 * @return (void)
 */
void view_forgo(View* v) {
    Browser* b = v->b;
    Page* top  = root_of(v->p);
    for (size_t i = b->asks.n; i-- > 0;) {
        if (b->asks.p[i].view != v->id)
            continue;
        u32 ticket = b->asks.p[i].ticket;
        vec_remove(&b->asks, i);
        if (top->h.ask_over)
            top->h.ask_over(top->h.ud, ticket);
    }
    near_forgo(b, v->id);
    if (v->capturing) {
        v->capturing = 0;
        tell_capture(top);
    }
    if (v->locating) {
        v->locating = false;
        if (!locating(top) && top->h.locate)
            top->h.locate(top->h.ud, false);
    }
}

/**
 * Tell whether a document waits for an answer, records or is in a call: it must not rest or sleep
 * meanwhile.
 * @param v (const View*)
 * @return (bool)
 */
bool view_engaged(const View* v) {
    bool on = v->capturing || v->locating || (v->web && web_in_call(v->web));
    for (size_t i = 0; i < v->b->asks.n; i++)
        on |= v->b->asks.p[i].view == v->id;
    return on;
}

/**
 * Tell whether a tab waits for an answer, records, or may send notifications: then it has to go on
 * when nobody looks at it.
 * @param top (Page*)
 * @return (bool)
 */
bool page_attends(Page* top) {
    bool on     = page_permission(top, PERM_NOTIFY) == PERM_ALLOW;
    ViewList vs = {0};
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n; i++)
        on |= view_engaged(vs.p[i]);
    vec_free(&vs);
    return on;
}
