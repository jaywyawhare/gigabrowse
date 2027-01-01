#include "input.h"
#include "far.h"

/**
 * Get the target of a link: its own, or that of the first base element with one.
 * @param v (View*)
 * @param e (Element*)
 * @return (Str) p is NULL when there is none
 */
Str link_target(View* v, Element* e) {
    Str target = el_get(e, A_target);
    for (Node* n = &v->doc->n; n && !target.p && !el_is(n, T_body); n = node_next(n, &v->doc->n))
        if (el_is(n, T_base))
            target = el_get((Element*)n, A_target);
    return target;
}

/**
 * Send the hyperlink auditing requests of a link whose ping attribute asks for them.
 * @param v (View*)
 * @param e (Element*)
 * @param to (Str) the URL it leads to
 * @return (void)
 */
static void send_pings(View* v, Element* e, Str to) {
    enum { MAX_PINGS = 32 };

    if (page_discreet(v->p, v->url.href))
        return;
    static Atom ping;
    if (!ping)
        ping = atom(S("ping"));
    Str list = el_get(e, ping);
    Arena a  = {0};
    int sent = 0;
    for (size_t i = 0, end; i < list.n && sent < MAX_PINGS; i = end + 1) {
        for (end = i; end < list.n && !ch_ws((u8)list.p[end]);)
            end++;
        Str url = end > i ? view_url_of(v, &a, str_sub(list, i, end)) : S("");
        Url parsed;
        if (!url.n || !url_parse(url, NULL, &parsed))
            continue;
        if ((str_eq(parsed.scheme, S("http")) || str_eq(parsed.scheme, S("https"))) &&
            page_csp_url(v->p, S("beacon"), url)) {
            Headers h = {0};
            headers_add(&h, S("Content-Type"), S("text/ping"));
            if (url_same_origin(&parsed, &v->url) || !str_eq(v->url.scheme, S("https")))
                headers_add(&h, S("Ping-From"), v->url.href);
            headers_add(&h, S("Ping-To"), to);
            net_fetch(v->b->net,
                      &(NetFetch){.method          = S("POST"),
                                  .url             = url,
                                  .headers         = &h,
                                  .body            = S("PING"),
                                  .referrer_policy = S("no-referrer"),
                                  .mode            = MODE_NO_CORS,
                                  .cred            = CRED_INCLUDE,
                                  .priority        = -1,
                                  .outside         = v->beyond,
                                  .origin          = v->site->ser,
                                  .top_origin      = page_top_origin(v->p),
                                  .barred          = !page_may_ask_storage(v->p)},
                      &(NetCallbacks){0});
            headers_free(&h);
            sent++;
        }
        url_free(&parsed);
    }
    arena_free(&a);
}

/**
 * Return the referrer policy a link sets for the way to it: its rel, its attribute, or the page's.
 * @param v (const View*)
 * @param e (const Element*)
 * @return (Str) borrowed from the view, or static
 */
static Str link_policy(const View* v, const Element* e) {
    if (str_find(el_get(e, A_rel), S("noreferrer")) >= 0)
        return S("no-referrer");
    Headers h = {0};
    headers_add(&h, S("Referrer-Policy"), el_get(e, A_referrerpolicy));
    Str own = referrer_policy_parse(&h);
    headers_free(&h);
    return own.n ? own : v->policy;
}

/**
 * Save what a link points to, unless script sees to it.
 * @param p (Page*)
 * @param e (Element*)
 * @param u (Str)
 * @param asked (bool) the link has a download attribute; otherwise the user wants it saved
 * @return (void)
 */
static void save_link(Page* p, Element* e, Str u, bool asked) {
    const Str name = asked ? el_get(e, A_download) : S("");
    if (asked) {
        Navigate ask  = {.type = NAVIGATE_PUSH, .url = u, .download = name, .can_cancel = true};
        const bool go = navigation_ask(p, p, &ask);
        navigate_free(&ask);
        if (!go)
            return;
        if (live(p->v) && p->v->web)
            web_navigation_stop(p->v->web);
    }
    if (link_opens(p->v, u))
        host_download(p, u, name, p->v->site);
}

/**
 * Follow a link: download it, open it in a new tab or window, or go to it, as m and e say.
 * @param p (Page*)
 * @param e (Element*)
 * @param u (Str)
 * @param m (const MouseInfo*) or NULL
 * @return (void)
 */
static void follow_link(Page* p, Element* e, Str u, const MouseInfo* m) {
    Page* top = root_of(p);
    bool js   = str_starts(u, S("javascript:"));
    bool save = el_has(e, A_download);
    if (!js && (save || (m && m->alt && !m->meta))) {
        save_link(p, e, u, save);
        return;
    }
    if (m && (m->meta || m->button == 1 || (m->shift && !js))) {
        if (top->h.open && link_opens(p->v, u) && !str_starts(u, S("data:")) && !js) {
            page_lead(p->b, p);
            top->h.open(top->h.ud, u, S("_blank"), m->shift);
            page_lead(p->b, NULL);
        }
        return;
    }
    if (top->h.follow && top->h.follow(top->h.ud, u))
        return;
    Str rel = el_get(e, A_rel), target = link_target(p->v, e);
    bool noopener = str_find(rel, S("noopener")) >= 0;
    bool opener   = str_find(rel, S("opener")) >= 0 && !noopener;
    View* v       = p->v;
    Str policy    = v->policy;
    v->policy     = link_policy(v, e);
    page_open(p, u, target,
              (str_ieq(target, S("_blank")) && !opener) || noopener ||
                  str_find(rel, S("noreferrer")) >= 0,
              NULL);
    if (p->v == v)
        v->policy = policy;
}

/**
 * Do what a click on a link or picker control does by default, m telling the modifiers.
 * @param p (Page*)
 * @param e (Element*)
 * @param m (const MouseInfo*)
 * @return (void)
 */
void page_activate(Page* p, Element* e, const MouseInfo* m) {
    View* v = p && !p->dead ? p->v : NULL;
    if (!live(v) || e->n.doc != v->doc)
        return;
    ControlType t = control_type(e);
    if (t == CTL_FILE || t == CTL_COLOR || t == CTL_SELECT) {
        if (!sel_is_disabled(e))
            page_show_picker(p, e);
        return;
    }
    if (link_around(&e->n) != e)
        return;
    engine_enter(p->b);
    Arena a       = {0};
    Str u         = link_url(v, e, &a);
    p->by_user    = m != NULL;
    p->by_element = e;
    if (u.n) {
        if (el_is(&e->n, T_a) || el_is(&e->n, T_area))
            send_pings(v, e, u);
        if (!nav_outside(p, p, page_origin(p), u, 0))
            follow_link(p, e, u, m);
    }
    p->by_user    = false;
    p->by_element = NULL;
    arena_free(&a);
    engine_leave(p->b);
}

/**
 * Open the picker or list of a control, or have the host ask for a file.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_show_picker(Page* p, Element* e) {
    if (!p || p->dead || !e)
        return;
    Page* top     = root_of(p);
    ControlType t = control_type(e);
    if (!in_view(p->v, e) && t != CTL_FILE)
        return;
    engine_enter(p->b);
    view_update(p->v);
    if (t == CTL_FILE) {
        if (top->h.choose_file)
            top->h.choose_file(top->h.ud, e);
    } else if (picker_fits(t) || (t == CTL_SELECT && !select_is_list(e)) || input_datalist(e))
        popup_open(p->v, e, false);
    engine_leave(p->b);
}

/**
 * Give a file input the files that the user has chosen, by their paths or their bytes.
 * @param p (Page*)
 * @param e (Element*)
 * @param paths (const Str*) or NULL
 * @param f (const ControlFile*) when there are no paths
 * @param n (int)
 * @return (void)
 */
void files_chosen(Page* p, Element* e, const Str* paths, const ControlFile* f, int n) {
    View* v = p && !p->dead ? view_of(e->n.doc) : NULL;
    if (!live(v) || control_type(e) != CTL_FILE || sel_is_disabled(e))
        return;
    engine_enter(p->b);
    keep(e);
    if (paths)
        control_set_files(e, paths, n);
    else
        control_give_files(e, f, n);
    fire(v, &e->n, "input", true, false);
    if (live(v))
        fire(v, &e->n, "change", true, false);
    drop(e);
    engine_leave(p->b);
}

/**
 * Give a file input the files that the user has chosen.
 * @param p (Page*)
 * @param e (Element*)
 * @param paths (const Str*)
 * @param n (int)
 * @return (void)
 */
void page_set_files(Page* p, Element* e, const Str* paths, int n) {
    const View* v = p && !p->dead ? view_of(e->n.doc) : NULL;
    if (v && v->p->far)
        far_files_put(paths, n, true, &v->p->far->chosen);
    else
        files_chosen(p, e, paths, NULL, n);
}

/**
 * The same with what is in the files, where they cannot be opened.
 * @param p (Page*)
 * @param e (Element*)
 * @param f (const ControlFile*)
 * @param n (int)
 * @return (void)
 */
void page_give_files(Page* p, Element* e, const ControlFile* f, int n) {
    files_chosen(p, e, NULL, f, n);
}

/**
 * Tell whether e is a submit button.
 * @param e (const Element*)
 * @return (bool)
 */
static bool submits(const Element* e) {
    ControlType t = control_type(e);
    return t == CTL_SUBMIT || t == CTL_IMAGE;
}

/**
 * Submit the form of a field as Return does: by its first button, or without one.
 * @param v (View*)
 * @param field (Element*)
 * @return (void)
 */
void submit_implicitly(View* v, Element* field) {
    if (v->kind == DOC_PDF && pdf_view_enter(v, field))
        return;
    Element *form = control_form(field), *button = NULL;
    if (!form || !in_view(v, form))
        return;
    int blocking = 0;
    Node* root   = node_root(&form->n);
    for (Node* n = root; n && !button; n = node_next(n, root)) {
        Element* e    = as_el(n);
        ControlType t = e ? control_type(e) : CTL_NONE;
        if (t == CTL_NONE || t == CTL_OPTION || control_form(e) != form)
            continue;
        if (submits(e))
            button = e;
        else if (control_is_text(t) && t != CTL_TEXTAREA &&
                 (t < CTL_DATE || t > CTL_DATETIME ||
                  (control_type(field) >= CTL_DATE && control_type(field) <= CTL_DATETIME)))
            blocking++;
    }
    if (button)
        click_on(v, button);
    else if (blocking <= 1 && control_hooks.submit)
        control_hooks.submit(v->p, form);
}

/**
 * Return the node key events go to: the focus, else the body, the root or the document.
 * @param v (View*)
 * @return (Node*)
 */
static Node* key_target(View* v) {
    Element* b = doc_body(v->doc);
    return v->focus              ? &v->focus->n
           : b                   ? &b->n
           : doc_element(v->doc) ? &doc_element(v->doc)->n
                                 : &v->doc->n;
}

/**
 * Fire the keypress that belongs to the last keydown, once; false when it was cancelled.
 * @param v (View*)
 * @param cp (u32)
 * @return (bool)
 */
bool key_typed(View* v, u32 cp) {
    Pointer* q = pointer_of(v->p);
    if (!q->key_press)
        return true;
    q->key_press = false;
    if (q->key.ctrl || q->key.meta || !live(v) || !v->web)
        return true;
    KeyInfo k = q->key;
    k.keycode = (int)cp;
    return web_dispatch_key(v->web, key_target(v), S("keypress"), &k);
}

/**
 * Tell whether a key name is that of a modifier key.
 * @param k (Str)
 * @return (bool)
 */
static bool modifier(Str k) {
    return str_eq(k, S("Shift")) || str_eq(k, S("Control")) || str_eq(k, S("Alt")) ||
           str_eq(k, S("Meta")) || str_eq(k, S("CapsLock")) || str_eq(k, S("Fn"));
}

/**
 * Focus and click the element with this accesskey; false when there is none.
 * @param v (View*)
 * @param key (Str)
 * @return (bool)
 */
static bool access_key(View* v, Str key) {
    static Atom ak;
    if (!ak)
        ak = ATOM("accesskey");
    for (Node* n = &v->doc->n; n; n = node_next(n, &v->doc->n)) {
        Str s = is_el(n) ? el_get((Element*)n, ak) : (Str){0};
        for (size_t i = 0; i < s.n;) {
            size_t k = i;
            while (k < s.n && !ch_ws((u8)s.p[k]))
                k++;
            if (k > i && str_ieq(str_sub(s, i, k), key)) {
                Element *e = keep((Element*)n), *t = focus_target(v, e, FOCUS_KEY);
                if (t)
                    focus_set(v, t, FOCUS_KEY);
                if (in_view(v, e) && !control_is_text(control_type(e)))
                    click_on(v, e);
                drop(e);
                return true;
            }
            i = k + 1;
        }
    }
    return false;
}

/**
 * Keep a copy of a key, with its texts, as the last one of the tab.
 * @param q (Pointer*)
 * @param k (const KeyInfo*)
 * @return (void)
 */
static void remember_key(Pointer* q, const KeyInfo* k) {
    q->key = *k;
    snprintf(q->key_buf, sizeof q->key_buf, STR_FMT, STR_ARG(k->key));
    snprintf(q->code_buf, sizeof q->code_buf, STR_FMT, STR_ARG(k->code));
    q->key.key  = str_c(q->key_buf);
    q->key.code = str_c(q->code_buf);
}

/**
 * Click the button that the space bar has held down, now that a key came up.
 * @param q (Pointer*)
 * @param a (Element*) the button
 * @param click (bool) false only releases it
 * @return (void)
 */
static void release_button(Pointer* q, Element* a, bool click) {
    q->key_active = NULL;
    View* v       = view_of(a->n.doc);
    if (live(v))
        state_chain(&ui_of(v)->pressed, NULL, EL_ACTIVE);
    if (click && in_view(v, a) && v->focus == a)
        click_on(v, a);
}

/**
 * Make the text of an editor bold, italic or underlined for Command and B, I or U.
 * @param v (View*)
 * @param c (const KeyInfo*)
 * @return (bool) false when the key is another one or there is no such text
 */
static bool style_key(View* v, const KeyInfo* c) {
    Element *f, *h;
    const char* cmd = str_ieq(c->key, S("b"))   ? "bold"
                      : str_ieq(c->key, S("i")) ? "italic"
                      : str_ieq(c->key, S("u")) ? "underline"
                                                : NULL;
    if (!cmd || !c->meta || c->ctrl || c->alt || c->shift || !typing_in(v, &f, &h) || !h ||
        host_plain(h))
        return false;
    return rich_command(v, h, str_c(cmd));
}

/**
 * Send keydown or keyup and do what follows from it: access keys, the end of a press.
 * @param v (View*)
 * @param c (KeyInfo*)
 * @param down (bool)
 * @return (void)
 */
static void send_key(View* v, KeyInfo* c, bool down) {
    Page* top  = root_of(v->p);
    Pointer* q = pointer_of(top);
    Element* a = keep(q->key_active);
    u64 was    = v->doc->version;
    bool ok =
        !v->web || web_dispatch_key(v->web, key_target(v), down ? S("keydown") : S("keyup"), c);
    if (!top->dead && down) {
        bool letter  = c->code.n == 4 && str_starts(c->code, S("Key"));
        Str key      = letter ? str_sub(c->code, 3, 4) : c->key;
        q->key_did   = !live(v) || v->doc->version != was;
        q->key_eaten = !ok || (live(v) && c->ctrl && c->alt && access_key(v, key)) ||
                       (live(v) && (media_ui_key(v->focus, c) || style_key(v, c)));
    } else if (!top->dead && a && !modifier(c->key))
        release_button(q, a, ok && str_eq(c->key, S(" ")));
    drop(a);
}

/**
 * Tell whether a key that goes down counts as doing something in the page.
 * @param key (Str)
 * @return (bool)
 */
static bool activates(Str key) { return !modifier(key) && !str_eq(key, S("Escape")); }

/**
 * Handle a key going down or up: key events, access keys and the space bar on a button.
 * @param p (Page*)
 * @param k (const KeyInfo*)
 * @param down (bool)
 * @return (void)
 */
void page_key(Page* p, const KeyInfo* k, bool down) {
    if (p && !p->dead && p->far) {
        if (down && activates(k->key))
            view_keep_site(p->v, false);
        far_key(p, k, down);
        return;
    }
    if (!p || p->dead || is_inner(p))
        return;
    engine_enter(p->b);
    page_stir(p);
    Pointer* q = pointer_of(p);
    remember_key(q, k);
    KeyInfo c = q->key;
    if (down) {
        q->key_eaten = q->key_did = false;
        q->key_press              = true;
        q->keyboard |= !modifier(c.key);
    }
    View* v = focused_view(p);
    if (down && v && activates(c.key))
        view_activated(v);
    page_update_rendering(v->p);
    if (down && live(v) && str_eq(c.key, S("Enter")))
        login_return(v);
    if (live(v) && !popup_modal(p))
        send_key(v, &c, down);
    engine_leave(p->b);
}

/**
 * Tell whether the page kept the last key that went down for itself.
 * @param p (Page*)
 * @return (bool)
 */
bool page_key_taken(Page* p) {
    FmResult r;
    if (p && !p->dead && p->far)
        return far_call(far_typing(p), (FmCall){.what = FAR_KEY_TAKEN}, &r, NULL, 0) && r.a;
    return p && !p->dead && !is_inner(p) && pointer_of(p)->key_eaten;
}

/**
 * Tell whether the space bar clicks e when it has the focus.
 * @param e (const Element*)
 * @return (bool)
 */
static bool pressable(const Element* e) {
    ControlType t = control_type(e);
    return (t >= CTL_CHECKBOX && t <= CTL_BUTTON) || t == CTL_COLOR ||
           (el_is(&e->n, T_summary) && el_is(e->n.parent, T_details));
}

/**
 * Return the node from which keyboard scrolling looks for a scroller.
 * @param v (View*)
 * @return (Node*)
 */
static Node* scroll_start(View* v) {
    Node* n = v->focus ? &v->focus->n : ui_of(v)->nav_from;
    return n && n->in_document ? n : key_target(v);
}

/**
 * Do what the space bar does outside of text: press, open a menu, or scroll a page.
 * @param v (View*)
 * @param shift (bool)
 * @return (void)
 */
static void space(View* v, bool shift) {
    Element* f = v->focus;
    f32 h;
    if (f && pressable(f)) {
        if (sel_is_disabled(f))
            return;
        pointer_of(v->p)->key_active = f;
        state_chain(&ui_of(v)->pressed, f, EL_ACTIVE);
        return;
    }
    if (f && control_type(f) == CTL_SELECT) {
        if (select_is_list(f))
            select_typed(v, f, S(" "));
        else
            popup_open(v, f, false);
        return;
    }
    page_view_size(v->p, NULL, &h);
    scroll_from(v, scroll_start(v), 0, h * (shift ? -0.875f : 0.875f), true);
}

/**
 * Pass text on to a page in another process.
 * @param p (Page*)
 * @param text (Str)
 * @param composing (bool)
 * @return (bool) true: nothing is left to do here
 */
static bool goes_far(Page* p, Str text, bool composing) {
    if (!p || p->dead || is_inner(p))
        return true;
    if (!p->far)
        return false;
    view_keep_site(p->v, false);
    far_text(p, text, composing);
    return true;
}

/**
 * Handle typed or composed text: a popup, a field, an editor, a select or scrolling.
 * @param p (Page*)
 * @param text (Str)
 * @param composing (bool)
 * @return (void)
 */
void page_insert_text(Page* p, Str text, bool composing) {
    if (goes_far(p, text, composing))
        return;
    Pointer* q = pointer_of(p);
    if (q->key_eaten)
        return;
    engine_enter(p->b);
    View* v = focused_view(p);
    Element *f, *h;
    page_update_rendering(v->p);
    if (popup_type(p, text) || !live(v))
        goto out;
    bool typing = typing_in(v, &f, &h);
    DomPoint a, b;
    u32 x, y;
    bool busy = typing && (f ? field_composition(f, &x, &y) : rich_composition(v, &a, &b));
    if (!composing && !busy && text.n) {
        const char* c = text.p;
        u32 cp        = utf8_next(&c, text.p + text.n);
        if (!key_typed(v, cp) || !live(v))
            goto out;
        typing = typing_in(v, &f, &h);
    }
    if (typing) {
        if (f && !control_mutable(f))
            goto out;
        if (composing || busy) {
            q->key_press = false;
            if (f)
                field_compose(v, f, text, !composing);
            else
                rich_compose(v, h, text, !composing);
        } else if (f)
            edit_field_insert(v, f, text, "insertText");
        else
            rich_insert(v, h, text, "insertText");
    } else if (!composing && str_eq(text, S(" ")))
        space(v, q->key.shift);
    else if (!composing && v->focus && control_type(v->focus) == CTL_SELECT)
        select_typed(v, v->focus, text);
out:
    engine_leave(p->b);
}

/**
 * Put text and HTML on the clipboard; the host's gets the text only.
 * @param top (Page*)
 * @param text (Str)
 * @param html (Str)
 * @return (void)
 */
static void clip_write(Page* top, Str text, Str html) {
    Pointer* q     = pointer_of(top);
    q->clip_text.n = q->clip_html.n = 0;
    buf_puts(&q->clip_text, text);
    buf_puts(&q->clip_html, html);
    if (top->h.clipboard) {
        Buf b = {0};
        buf_puts(&b, text);
        top->h.clipboard(top->h.ud, true, &b);
        buf_free(&b);
    }
}

/**
 * Put plain text on the clipboard.
 * @param p (Page*)
 * @param text (Str)
 * @return (void)
 */
void page_clipboard_write(Page* p, Str text) { clip_write(root_of(p), text, S("")); }

/**
 * Create a rooted DataTransfer, which the caller unroots; NULL when there is no script.
 * @param v (View*)
 * @param items (const DataItem*)
 * @param n (int)
 * @param writable (bool)
 * @return (JSValue*)
 */
static JSValue* transfer(View* v, const DataItem* items, int n, bool writable) {
    if (!control_hooks.transfer_new || !v->web)
        return NULL;
    JSValue t = control_hooks.transfer_new(v->p, items, n, writable);
    return js_is_object(t) ? js_root(v->b->rt, t) : NULL;
}

/**
 * Dispatch a ClipboardEvent at t; false when a listener cancelled it.
 * @param v (View*)
 * @param t (Node*)
 * @param type (const char*)
 * @param data (JSValue*)
 * @return (bool)
 */
static bool clip_event(View* v, Node* t, const char* type, JSValue* data) {
    if (!live(v) || !v->web)
        return true;
    JSContext* cx = web_context(v->web);
    JSValue o = js_object(cx), *r = js_root(v->b->rt, o);
    js_set(cx, o, S("clipboardData"), data ? *data : JS_NULL);
    bool ok = web_dispatch_custom(v->web, t, S("ClipboardEvent"), str_c(type),
                                  (EventInit){true, true, true}, o);
    js_unroot(v->b->rt, r);
    return ok;
}

/**
 * Put on the clipboard what the page has set in the data of its copy or cut event, if anything.
 * @param top (Page*)
 * @param data (JSValue*) the DataTransfer, or NULL
 * @return (void)
 */
static void copy_from_page(Page* top, JSValue* data) {
    Buf text = {0}, html = {0};
    bool any = false;
    DataItem it;
    if (data && control_hooks.transfer_get)
        for (int i = 0; i < 100 && control_hooks.transfer_get(*data, i, &it); i++) {
            Buf* to = str_eq(it.type, S("text/plain"))  ? &text
                      : str_eq(it.type, S("text/html")) ? &html
                                                        : NULL;
            if (!to)
                continue;
            any = true;
            buf_puts(to, it.data);
        }
    if (any && !top->dead)
        clip_write(top, buf_str(&text), buf_str(&html));
    buf_free(&text);
    buf_free(&html);
}

/**
 * Put the selection on the clipboard, except that of a password field, and delete it for a cut.
 * @param v (View*)
 * @param cut (bool)
 * @return (void)
 */
static void copy_selection(View* v, bool cut) {
    Buf text = {0}, html = {0};
    Element *f, *h;
    bool typing = typing_in(v, &f, &h);
    if (!f) {
        sel_text(v, &text);
        if (!v->pdf)
            sel_html(v, &html);
    } else if (control_type(f) != CTL_PASSWORD)
        buf_puts(&text, field_selected(f));
    if (text.n || html.n) {
        clip_write(root_of(v->p), buf_str(&text), buf_str(&html));
        if (cut && typing && !f)
            rich_delete(v, h, "deleteByCut");
        else if (cut && typing && control_mutable(f))
            edit_field_insert(v, f, (Str){0}, "deleteByCut");
    }
    buf_free(&text);
    buf_free(&html);
}

/**
 * Read the clipboard; the HTML is known only for what was copied in this tab.
 * @param top (Page*)
 * @param plain (bool) leave out the HTML
 * @param text (Buf*)
 * @param html (Buf*)
 * @return (void)
 */
static void clip_read(Page* top, bool plain, Buf* text, Buf* html) {
    Pointer* q = pointer_of(top);
    if (!top->h.clipboard || !top->h.clipboard(top->h.ud, false, text)) {
        text->n = 0;
        if (!top->h.clipboard)
            buf_puts(text, buf_str(&q->clip_text));
    }
    if (!plain && q->clip_html.n && str_eq(buf_str(text), buf_str(&q->clip_text)))
        buf_puts(html, buf_str(&q->clip_html));
}

/**
 * Insert pasted text or HTML in the field or editor with the focus, if there is one.
 * @param v (View*)
 * @param text (Str)
 * @param html (Str)
 * @return (void)
 */
static void insert_pasted(View* v, Str text, Str html) {
    Element *f, *h;
    if ((!text.n && !html.n) || !typing_in(v, &f, &h))
        return;
    if (f) {
        if (control_mutable(f))
            edit_field_insert(v, f, text, "insertFromPaste");
    } else if (html.n && !host_plain(h))
        rich_insert_html(v, h, html, "insertFromPaste");
    else
        rich_insert(v, h, text, "insertFromPaste");
}

/**
 * Fire a paste event at a node and insert the clipboard unless the page objects.
 * @param v (View*)
 * @param t (Node*)
 * @param plain (bool)
 * @return (void)
 */
static void paste_event(View* v, Node* t, bool plain) {
    JSRuntime* rt = v->b->rt;
    Buf text = {0}, html = {0};
    clip_read(root_of(v->p), plain, &text, &html);
    DataItem items[2] = {{S("text/plain"), buf_str(&text), NULL},
                         {S("text/html"), buf_str(&html), NULL}};
    JSValue* data     = transfer(v, items, html.n ? 2 : text.n ? 1 : 0, false);
    if (clip_event(v, t, "paste", data) && live(v))
        insert_pasted(v, buf_str(&text), buf_str(&html));
    if (data)
        js_unroot(rt, data);
    buf_free(&text);
    buf_free(&html);
}

/**
 * Fire a paste event for a text in place of what is on the clipboard.
 * @param v (View*)
 * @param t (Node*)
 * @param text (Str)
 * @return (bool) false when the page has dealt with it
 */
bool clipboard_offer(View* v, Node* t, Str text) {
    const DataItem item = {S("text/plain"), text, NULL};
    JSRuntime* rt       = v->b->rt;
    JSValue* data       = transfer(v, &item, 1, false);
    const bool ok       = clip_event(v, t, "paste", data);
    if (data)
        js_unroot(rt, data);
    return ok;
}

/**
 * Fire copy, cut or paste and carry it out as the page or the default says.
 * @param v (View*)
 * @param type (const char*)
 * @param cut (bool)
 * @param plain (bool)
 * @return (void)
 */
void clipboard_event(View* v, const char* type, bool cut, bool plain) {
    Page* top     = root_of(v->p);
    JSRuntime* rt = v->b->rt;
    view_update(v);
    Element* at = !v->focus && v->caret.node && v->caret.node->in_document
                      ? event_element(v->caret.node)
                      : NULL;
    Node* t     = at ? &at->n : key_target(v);
    if (!t)
        return;
    t->pins++;
    if (!strcmp(type, "paste"))
        paste_event(v, t, plain);
    else {
        JSValue* data = transfer(v, NULL, 0, true);
        if (!clip_event(v, t, type, data))
            copy_from_page(top, data);
        else if (live(v))
            copy_selection(v, cut);
        if (data)
            js_unroot(rt, data);
    }
    t->pins--;
}

/**
 * Scroll by a cocoa command such as pageDown; false when cmd is not one.
 * @param v (View*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool scroll_command(View* v, Str cmd) {
    static const struct {
        const char* cmd;
        f32 x, lines, pages;
        i8 end;
    } k[] = {{"moveUp", 0, -1, 0, 0},
             {"moveDown", 0, 1, 0, 0},
             {"moveLeft", -1, 0, 0, 0},
             {"moveRight", 1, 0, 0, 0},
             {"scrollLineUp", 0, -1, 0, 0},
             {"scrollLineDown", 0, 1, 0, 0},
             {"scrollPageUp", 0, 0, -1, 0},
             {"scrollPageDown", 0, 0, 1, 0},
             {"pageUp", 0, 0, -1, 0},
             {"pageDown", 0, 0, 1, 0},
             {"scrollToBeginningOfDocument", 0, 0, 0, -1},
             {"scrollToEndOfDocument", 0, 0, 0, 1},
             {"moveToBeginningOfLine", 0, 0, 0, -1},
             {"moveToEndOfLine", 0, 0, 0, 1},
             {"moveToBeginningOfDocument", 0, 0, 0, -1},
             {"moveToEndOfDocument", 0, 0, 0, 1}};

    f32 h;
    page_view_size(v->p, NULL, &h);
    for (size_t i = 0; i < ARRAY_LEN(k); i++)
        if (str_eq(cmd, str_c(k[i].cmd))) {
            if (k[i].end)
                scroll_edge(v, scroll_start(v), k[i].end > 0);
            else
                scroll_from(v, scroll_start(v), k[i].x * 40,
                            k[i].lines * 40 + k[i].pages * h * 0.875f, true);
            return true;
        }
    return false;
}

/**
 * Move to another radio button of the group and click it.
 * @param v (View*)
 * @param f (Element*)
 * @param forward (bool)
 * @return (void)
 */
static void radio_step(View* v, Element* f, bool forward) {
    Element* n = radio_next(f, forward);
    if (!n || !focusable(v, n, false))
        return;
    keep(n);
    focus_set(v, n, FOCUS_KEY);
    if (in_view(v, n) && v->focus == n)
        click_on(v, n);
    drop(n);
}

/**
 * Move a slider as a command says; false when the command is none for a slider.
 * @param v (View*)
 * @param f (Element*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool range_command(View* v, Element* f, Str cmd) {
    static const struct {
        const char* cmd;
        i8 steps;
        u8 kind;
        bool flips;
    } moves[] = {{"moveUp", 1, 0, false},
                 {"moveDown", -1, 0, false},
                 {"moveRight", 1, 0, true},
                 {"moveLeft", -1, 0, true},
                 {"scrollPageUp", 1, 1, false},
                 {"pageUp", 1, 1, false},
                 {"scrollPageDown", -1, 1, false},
                 {"pageDown", -1, 1, false},
                 {"scrollToBeginningOfDocument", -1, 2, false},
                 {"moveToBeginningOfDocument", -1, 2, false},
                 {"moveToBeginningOfLine", -1, 2, false},
                 {"scrollToEndOfDocument", 1, 2, false},
                 {"moveToEndOfDocument", 1, 2, false},
                 {"moveToEndOfLine", 1, 2, false}};

    size_t i = 0;
    while (i < ARRAY_LEN(moves) && !str_eq(cmd, str_c(moves[i].cmd)))
        i++;
    if (i == ARRAY_LEN(moves))
        return false;
    const ComputedStyle* cs = f->style;
    bool rtl                = cs && cs->direction == 1;
    int steps               = moves[i].flips && rtl ? -moves[i].steps : moves[i].steps;
    keep(f);
    if (control_mutable(f) && range_step(v, f, steps, moves[i].kind) && in_view(v, f))
        field_commit(v, f);
    drop(f);
    return true;
}

/**
 * Arrows and Return on a focused control that is not typed into.
 * @param v (View*)
 * @param f (Element*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool control_command(View* v, Element* f, Str cmd) {
    ControlType t = control_type(f);
    bool vertical = str_eq(cmd, S("moveUp")) || str_eq(cmd, S("moveDown"));
    bool sideways = str_eq(cmd, S("moveLeft")) || str_eq(cmd, S("moveRight"));
    if (t == CTL_SELECT) {
        if (select_is_list(f))
            return list_command(v, f, cmd);
        if (vertical)
            popup_open(v, f, false);
        return vertical || sideways;
    }
    if (t == CTL_RADIO && (vertical || sideways)) {
        radio_step(v, f, str_eq(cmd, S("moveDown")) || str_eq(cmd, S("moveRight")));
        return true;
    }
    if (t == CTL_RANGE && range_command(v, f, cmd))
        return true;
    if (!str_eq(cmd, S("insertNewline")))
        return false;
    if (t == CTL_CHECKBOX || t == CTL_RADIO || t == CTL_RANGE)
        submit_implicitly(v, f);
    else if (pressable(f) || link_around(&f->n) == f)
        click_on(v, f);
    else
        return false;
    return true;
}

/**
 * Run a command that means the same whatever has the focus: the clipboard and Tab.
 * @param p (Page*)
 * @param v (View*)
 * @param cmd (Str)
 * @return (bool) false when cmd is none of these
 */
static bool common_command(Page* p, View* v, Str cmd) {
    if (str_eq(cmd, S("copy")))
        clipboard_event(v, "copy", false, false);
    else if (str_eq(cmd, S("cut")))
        clipboard_event(v, "cut", true, false);
    else if (str_eq(cmd, S("paste")))
        clipboard_event(v, "paste", false, false);
    else if (str_eq(cmd, S("pasteAsPlainText")) || str_eq(cmd, S("pasteAndMatchStyle")))
        clipboard_event(v, "paste", false, true);
    else if (str_eq(cmd, S("insertTab")))
        focus_step(p, true);
    else if (str_eq(cmd, S("insertBacktab")))
        focus_step(p, false);
    else
        return false;
    return true;
}

/**
 * Take back the text being composed, else close what is open, else empty a search field.
 * @param v (View*)
 * @param f (Element*) the field typed into, or NULL
 * @param h (Element*) the editing host typed into, or NULL
 * @param typing (bool)
 * @return (bool) false when there was nothing of the kind
 */
static bool cancel_command(View* v, Element* f, Element* h, bool typing) {
    u32 a, b;
    DomPoint x, y;
    if (typing && (f ? field_composition(f, &a, &b) : rich_composition(v, &x, &y))) {
        if (f)
            field_compose(v, f, S(""), false);
        else
            rich_compose(v, h, S(""), false);
        return true;
    }
    if (control_hooks.close_request && control_hooks.close_request(v->p))
        return true;
    if (!live(v) || !f || !in_view(v, f) || control_type(f) != CTL_SEARCH || !control_mutable(f) ||
        !control_shown(f).n)
        return !live(v);
    field_pick(v, f, S(""));
    return true;
}

/**
 * Give a command to the field, editor or control with the focus.
 * @param v (View*)
 * @param f (Element*) the field typed into, or NULL
 * @param h (Element*) the editing host typed into, or NULL
 * @param typing (bool)
 * @param cmd (Str)
 * @return (bool) true when it was taken or the view is gone
 */
static bool focus_command(View* v, Element* f, Element* h, bool typing, Str cmd) {
    if (typing && f && edit_field_command(v, f, cmd))
        return true;
    if (!live(v))
        return true;
    if (typing && h && (sel_command(v, cmd, h) || rich_command(v, h, cmd)))
        return true;
    if (!live(v))
        return true;
    return (!typing && v->focus && control_command(v, v->focus, cmd)) || !live(v);
}

/**
 * Send an editing command to the first that takes it: popup, field, editor, control, page.
 * @param p (Page*)
 * @param cmd (Str)
 * @return (bool) false when it is cancelOperation and there was nothing to cancel
 */
static bool run_command(Page* p, Str cmd) {
    Pointer* q  = pointer_of(p);
    bool cancel = str_eq(cmd, S("cancelOperation"));
    if (cancel && q->drag == DRAG_DATA) {
        drag_data_end(p, &q->last, false);
        return true;
    }
    if (popup_command(p, cmd) || p->dead)
        return true;
    View* v = focused_view(p);
    page_update_rendering(v->p);
    if (!live(v) || common_command(p, v, cmd))
        return true;
    bool shift = q->key_press && q->key.shift;
    if (str_starts(cmd, S("insert")) && (!key_typed(v, 13) || !live(v)))
        return true;
    Element *f, *h;
    bool typing = typing_in(v, &f, &h);
    if (h && shift && str_eq(cmd, S("insertNewline")))
        cmd = S("insertLineBreak");
    if (cancel)
        return cancel_command(v, f, h, typing) || q->key_did;
    if (focus_command(v, f, h, typing, cmd))
        return true;
    if (str_eq(cmd, S("selectAll")))
        select_all(v, typing ? h : NULL);
    else if (typing || !sel_command(v, cmd, NULL))
        scroll_command(v, cmd);
    return true;
}

/**
 * Run an editing command of the host, unless the page cancelled its keydown.
 * @param p (Page*)
 * @param cmd (const char*)
 * @return (bool) false when it is cancelOperation and there was nothing to cancel
 */
bool page_edit_command(Page* p, const char* cmd) {
    if (p && !p->dead && p->far)
        return far_command(p, str_c(cmd));
    if (!p || p->dead || is_inner(p) || pointer_of(p)->key_eaten)
        return true;
    engine_enter(p->b);
    bool used = run_command(p, str_c(cmd));
    engine_leave(p->b);
    return used;
}
