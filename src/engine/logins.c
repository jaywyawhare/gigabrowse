#include "input.h"
#include "far.h"

#define NODES_MAX 50000

typedef enum { PASS_ANY, PASS_CURRENT, PASS_NEW, PASS_OTHER } PassKind;

typedef struct Form {
    Element *user, *current, *fresh[2];
    int nfresh;
} Form;

/**
 * Compute where an element is on the tab.
 * @param v (View*)
 * @param e (Element*)
 * @param r (Rect*) client px of the top document
 * @return (bool) false when nothing of it is drawn, or too little to be a field
 */
bool field_drawn(View* v, Element* e, Rect* r) {
    Box* b = box_of(&e->n);
    if (!b || !b->cs || b->cs->visibility != VIS_VISIBLE)
        return false;
    f32 opacity = 1;
    for (Node* n = &e->n; n; n = flat_up(n)) {
        const ComputedStyle* cs = is_el(n) ? ((Element*)n)->style : NULL;
        opacity *= cs ? cs->opacity : 1;
    }
    *r = box_page_rect(b, true);
    rect_to_top(v, r);
    return opacity > .3f && r->w >= 20 && r->h >= 8;
}

/**
 * Tell whether the user sees a field: it is drawn, and what lies on the middle of it is the field,
 * or its label.
 * @param v (View*)
 * @param e (Element*)
 * @return (bool)
 */
bool field_seen(View* v, Element* e) {
    Rect r;
    Page* top = root_of(v->p);
    f32 w, h;
    int found = 0;
    view_update(v);
    if (!in_view(v, e) || !field_drawn(v, e, &r))
        return false;
    page_view_size(top, &w, &h);
    for (int i = 1; i <= 3; i++) {
        const f32 x = r.x + r.w * (f32)i / 4, y = r.y + r.h / 2;
        if (x < 0 || y < 0 || x >= w || y >= h)
            continue;
        const Spot s = spot_at(top, x, y);
        found += s.v == v && s.el && (s.el == e || label_control(s.el) == e);
    }
    return found >= 2;
}

/**
 * Tell whether a document is in a frame with a page of another site around it.
 * @param v (View*)
 * @return (bool)
 */
static bool of_other_site(View* v) {
    if (v->p->parent && v->site->opaque)
        return true;
    for (Page* p = v->p; p->parent; p = p->parent) {
        const View* around = p->parent->v;
        if (around->site->opaque || !url_same_site(&around->url, &p->v->url))
            return true;
    }
    return false;
}

/**
 * Tell whether a document may have passwords: it is on http or https, and so is all around it, on
 * the same site, and it is not to be kept from knowing the user.
 * @param v (View*)
 * @return (bool)
 */
bool view_may_fill(View* v) {
    if (v->site->opaque || v->is_error || v->bare || !str_starts(v->site->ser, S("http")))
        return false;
    return !of_other_site(v);
}

/**
 * Tell whether what an encrypted page sends to an address goes without encryption, and not to this
 * Mac itself.
 * @param v (View*)
 * @param to (Str) relative to the document
 * @return (bool)
 */
static bool goes_bare(View* v, Str to) {
    Url u;
    Buf up        = {0};
    Arena a       = {0};
    const bool is = str_starts(v->site->ser, S("https:")) &&
                    url_parse(url_resolve(&a, v->doc->base_url, to), NULL, &u);
    arena_free(&a);
    if (!is)
        return false;
    const bool bare = str_eq(u.scheme, S("http")) && !host_is_local(u.host) &&
                      !(str_eq(u.host, v->url.host) && csp_upgrade(v->csp, u.href, &up));
    buf_free(&up);
    url_free(&u);
    return bare;
}

/**
 * Tell whether the form of a field in an encrypted page, or one of the buttons that send it, says
 * that it goes without encryption.
 * @param v (View*)
 * @param e (Element*)
 * @return (bool)
 */
bool field_sent_bare(View* v, Element* e) {
    Element* form = control_form(e);
    if (!form || !str_starts(v->site->ser, S("https:")))
        return false;
    if (el_get(form, A_action).n && goes_bare(v, el_get(form, A_action)))
        return true;
    Node* root = node_root(&form->n);
    int left   = NODES_MAX;
    for (Node* n = root; n && left-- > 0; n = node_next(n, root)) {
        const Str to = as_el(n) ? el_get(as_el(n), ATOM("formaction")) : S("");
        if (to.n && control_form(as_el(n)) == form && goes_bare(v, to))
            return true;
    }
    return false;
}

/**
 * Ask the user before a document in which they were about to sign in, or a frame in one, sends a
 * form without encryption: the page may have changed where it goes since anybody looked.
 * @param v (View*)
 * @param url (Str)
 * @return (bool) false: do not send it
 */
bool login_may_send(View* v, Str url) {
    Page* p       = v->p;
    bool signs_in = false;
    for (const Page* at = p; at; at = at->parent)
        signs_in |= at->v->signs_in;
    if (!signs_in || !goes_bare(v, url))
        return true;
    return page_ask(p, DIALOG_BARE, S(""), url, NULL) && !p->dead && p->v == v;
}

/**
 * Tell whether an attribute holds one of some words, in any case.
 * @param s (Str)
 * @param words (const char* const*) small letters, ends with NULL
 * @return (bool)
 */
static bool hints(Str s, const char* const* words) {
    for (; *words; words++) {
        const Str w = str_c(*words);
        for (size_t i = 0; i + w.n <= s.n; i++)
            if (str_ieq(str_sub(s, i, i + w.n), w))
                return true;
    }
    return false;
}

/**
 * Tell whether the autocomplete attribute of a field has a token.
 * @param e (const Element*)
 * @param token (Str)
 * @return (bool)
 */
static bool completes(const Element* e, Str token) {
    const Str s = el_get(e, A_autocomplete);
    for (size_t i = 0; i < s.n;) {
        size_t a = i;
        while (i < s.n && !ch_ws(s.p[i]))
            i++;
        if (str_ieq(str_sub(s, a, i), token))
            return true;
        while (i < s.n && ch_ws(s.p[i]))
            i++;
    }
    return false;
}

/**
 * Tell what a password field says it is for.
 * @param e (const Element*)
 * @return (PassKind)
 */
static PassKind pass_kind(const Element* e) {
    static const char* const old[] = {"current", "old", NULL};
    if (completes(e, S("current-password")))
        return PASS_CURRENT;
    if (completes(e, S("new-password")))
        return PASS_NEW;
    if (completes(e, S("one-time-code")) || completes(e, S("cc-csc")) ||
        completes(e, S("cc-number")))
        return PASS_OTHER;
    return hints(el_get(e, A_name), old) || hints(atom_str(e->id), old) ? PASS_CURRENT : PASS_ANY;
}

/**
 * Tell whether a field takes a name: of an account, or the text that may be one.
 * @param e (Element*)
 * @return (bool)
 */
static bool names(Element* e) {
    const ControlType t = control_type(e);
    return el_is(&e->n, T_input) &&
           (t == CTL_TEXT || t == CTL_EMAIL || t == CTL_TEL || t == CTL_SEARCH || t == CTL_URL);
}

/**
 * Tell whether a field without a password beside it asks for the name of an account.
 * @param e (Element*)
 * @return (bool)
 */
static bool names_account(Element* e) {
    static const char* const words[] = {"user", "login", "email", "account", "identifier", NULL};
    if (!names(e) || control_type(e) == CTL_SEARCH || control_type(e) == CTL_URL)
        return false;
    return completes(e, S("username")) || completes(e, S("webauthn")) || completes(e, S("email")) ||
           control_type(e) == CTL_EMAIL || hints(el_get(e, A_name), words) ||
           hints(atom_str(e->id), words);
}

/**
 * Tell whether a field takes a password or the name of an account.
 * @param e (Element*)
 * @return (bool)
 */
bool login_field(Element* e) { return control_type(e) == CTL_PASSWORD || names_account(e); }

enum { CODE_MOST = 8 };

/**
 * Collect the fields of a form that take one character each and are of one type.
 * @param of (Element*) one of them
 * @param to (Element**) CODE_MOST, or NULL
 * @return (size_t) how many, or 0: they are more than a code has characters
 */
static size_t box_row(Element* of, Element** to) {
    Node* root          = node_root(&of->n);
    const ControlType t = control_type(of);
    size_t n            = 0;
    int left            = NODES_MAX;
    if (field_most(of) != 1)
        return 0;
    for (Node* k = root; k && left-- > 0; k = node_next(k, root)) {
        Element* e = as_el(k);
        if (!e || !el_is(k, T_input) || control_type(e) != t || field_most(e) != 1 ||
            control_form(e) != control_form(of))
            continue;
        if (n == CODE_MOST)
            return 0;
        if (to)
            to[n] = e;
        n++;
    }
    return n;
}

/**
 * Tell whether a field asks for a one-time code.
 * @param e (Element*)
 * @return (bool)
 */
static bool takes_code(Element* e) {
    static const char* const words[] = {"otp",
                                        "totp",
                                        "2fa",
                                        "mfa",
                                        "onetime",
                                        "one-time",
                                        "one_time",
                                        "twofactor",
                                        "two-factor",
                                        "two_factor",
                                        "authcode",
                                        "authenticator",
                                        "verificationcode",
                                        "verification-code",
                                        "verification_code",
                                        "tfa",
                                        "verifycode",
                                        "verify-code",
                                        "verify_code",
                                        "smscode",
                                        "sms-code",
                                        "sms_code",
                                        "idvpin",
                                        NULL};
    const ControlType t              = control_type(e);
    if (!el_is(&e->n, T_input) || (!names(e) && t != CTL_NUMBER && t != CTL_PASSWORD) ||
        t == CTL_EMAIL || t == CTL_SEARCH || t == CTL_URL)
        return false;
    if (completes(e, S("one-time-code")))
        return true;
    const i64 most = field_most(e);
    if (most == 1 && (t == CTL_TEXT || t == CTL_TEL) && box_row(e, NULL) >= 4)
        return true;
    const bool digits = t == CTL_NUMBER || t == CTL_TEL ||
                        str_ieq(el_get(e, ATOM("inputmode")), S("numeric")) ||
                        (most >= 1 && most <= 8);
    return digits && (!el_get(e, A_autocomplete).n || completes(e, S("off"))) &&
           (hints(el_get(e, A_name), words) || hints(atom_str(e->id), words));
}

/**
 * Tell whether a form is for a new account, by its own words and by its address.
 * @param v (const View*)
 * @param form (const Element*) or NULL
 * @return (bool)
 */
static bool signs_up(const View* v, const Element* form) {
    static const char* const words[] = {
        "signup",       "sign-up",        "sign_up",       "register",
        "registration", "create-account", "createaccount", NULL};
    return hints(v->url.path, words) ||
           (form && (hints(atom_str(form->id), words) || hints(el_get(form, A_name), words) ||
                     hints(el_get(form, A_class), words) || hints(el_get(form, A_action), words)));
}

/**
 * Take a password field into its form.
 * @param f (Form*)
 * @param e (Element*)
 * @param k (PassKind)
 * @return (void)
 */
static void add_pass(Form* f, Element* e, PassKind k) {
    if (k == PASS_CURRENT && !f->current)
        f->current = e;
    else if (k == PASS_NEW && f->nfresh < 2)
        f->fresh[f->nfresh++] = e;
}

typedef struct Search {
    Element *any[3], *before, *by_token;
    int nany;
} Search;

/**
 * Take a field of a form into what is known of it.
 * @param f (Form*)
 * @param s (Search*)
 * @param e (Element*)
 * @return (void)
 */
static void add_field(Form* f, Search* s, Element* e) {
    if (control_type(e) == CTL_PASSWORD) {
        PassKind k = pass_kind(e);
        if (k == PASS_ANY && f->nfresh)
            k = PASS_NEW;
        add_pass(f, e, k);
        if (k == PASS_ANY && s->nany < 3)
            s->any[s->nany++] = e;
    } else if (names(e)) {
        const bool passed = s->nany || f->current || f->nfresh;
        if (completes(e, S("username")) || (!s->by_token && completes(e, S("email"))))
            s->by_token = e;
        if (!passed && (!s->before || control_type(e) != CTL_SEARCH))
            s->before = e;
    }
}

/**
 * Find the fields of the sign-in form that a field is in; those that have no form belong together.
 * @param v (View*)
 * @param at (Element*)
 * @param out (Form*)
 * @return (void)
 */
static void form_around(View* v, Element* at, Form* out) {
    Element* form = control_form(at);
    Node* root    = form && node_contains(&form->n, &at->n) ? &form->n : node_root(&at->n);
    int left      = NODES_MAX;
    Search s      = {0};
    *out          = (Form){0};
    for (Node* n = root; n && left-- > 0; n = node_next(n, root))
        if (as_el(n) && el_is(n, T_input) && control_form(as_el(n)) == form)
            add_field(out, &s, as_el(n));
    const bool fresh = s.nany >= 2 || out->current || signs_up(v, form);
    for (int i = 0; i < s.nany; i++)
        add_pass(out, s.any[i],
                 !fresh || (s.nany == 3 && !i && !out->current) ? PASS_CURRENT : PASS_NEW);
    out->user = s.by_token ? s.by_token : s.before;
}

/**
 * Find out what a field is to sign-in: the field for a name or a password, with those around it.
 * @param v (View*)
 * @param e (Element*)
 * @param out (Form*)
 * @return (bool) false when it has nothing to do with it
 */
static bool form_of_login(View* v, Element* e, Form* out) {
    if (!e || !el_is(&e->n, T_input) || (control_type(e) != CTL_PASSWORD && !names(e)))
        return false;
    form_around(v, e, out);
    if (e == out->current || e == out->fresh[0] || e == out->fresh[1])
        return true;
    if (control_type(e) == CTL_PASSWORD)
        return false;
    if (out->current || out->nfresh)
        return e == out->user;
    out->user = e;
    return names_account(e);
}

/**
 * Copy a string into a field of LoginSpot; one that is too long is left out.
 * @param to (char*)
 * @param cap (size_t)
 * @param s (Str)
 * @return (bool)
 */
static bool copy(char* to, size_t cap, Str s) {
    const bool fits = s.n < cap;
    if (fits && s.n)
        memcpy(to, s.p, s.n);
    to[fits ? s.n : 0] = 0;
    return fits;
}

/**
 * Describe the sign-in field that has the focus in a tab.
 * @param top (Page*)
 * @param out (LoginSpot*)
 * @return (bool) false when there is none
 */
bool page_login_at(Page* top, LoginSpot* out) {
    if (top && !top->dead && top->far)
        return far_login_at(top, out);
    *out = (LoginSpot){0};
    if (!top || top->dead || is_inner(top))
        return false;
    View* v    = focused_view(top);
    Element* e = live(v) ? v->focus : NULL;
    Form f     = {0};
    if (e)
        page_update_rendering(top);
    out->code = e && takes_code(e);
    if (!e || (!out->code && !form_of_login(v, e, &f)))
        return false;
    Element *pass = f.current ? f.current : f.fresh[0], *fresh = f.fresh[0];
    out->fresh = fresh && (e == fresh || e == f.fresh[1] || !f.current);
    if (out->fresh)
        pass = fresh;
    if (!field_drawn(v, e, &out->r) || !copy(out->origin, sizeof out->origin, v->site->ser))
        return false;
    out->r.x *= top->zoom;
    out->r.y *= top->zoom;
    out->r.w *= top->zoom;
    out->r.h *= top->zoom;
    out->page    = v->p->serial;
    out->doc     = v->id;
    out->at      = e;
    out->user    = f.user;
    out->pass    = pass;
    out->barred  = !view_may_fill(v) || field_sent_bare(v, e);
    out->foreign = of_other_site(v);
    out->held    = control_value(e).n;
    if (f.user)
        copy(out->name, sizeof out->name, control_value(f.user));
    if (pass) {
        const Str least = el_get(pass, ATOM("minlength")), most = el_get(pass, A_maxlength);
        out->least = least.n ? CLAMP(atoi(least.p), 0, 1000) : 0;
        out->most  = most.n ? CLAMP(atoi(most.p), 0, 1000) : 0;
        copy(out->rules, sizeof out->rules, el_get(pass, ATOM("passwordrules")));
    }
    return true;
}

/**
 * Return the field to begin with, when one is a password or takes a one-time code.
 * @param v (View*)
 * @param e (Element*)
 * @return (Element*) NULL: it is neither, or cannot be seen
 */
static Element* begins_at(View* v, Element* e) {
    Form f          = {0};
    const bool code = takes_code(e);
    if ((!code && control_type(e) != CTL_PASSWORD) || !field_seen(v, e))
        return NULL;
    if (!code)
        form_around(v, e, &f);
    return f.user && field_seen(v, f.user) && !control_value(f.user).n ? f.user : e;
}

/**
 * Give the focus to the first sign-in field that the user sees, unless one has it.
 * @param top (Page*)
 * @return (bool) false when there is none
 */
bool page_login_seek(Page* top) {
    FmResult r;
    if (top && !top->dead && top->far)
        return far_call(top, (FmCall){.what = FAR_LOGIN_SEEK}, &r, NULL, 0) && r.a;
    LoginSpot s;
    if (!top || top->dead || page_login_at(top, &s))
        return top && !top->dead;
    bool found = false;
    engine_enter(top->b);
    ViewList vs = {0};
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n && !found; i++) {
        View* v  = vs.p[i];
        int left = NODES_MAX;
        for (Node* n = live(v) ? &v->doc->n : NULL; n && !found && left-- > 0;
             n       = node_next(n, &v->doc->n)) {
            Element* to = as_el(n) && el_is(n, T_input) ? begins_at(v, as_el(n)) : NULL;
            if (!to)
                continue;
            page_focus(top, true);
            focus_set(v, to, FOCUS_KEY);
            found = !top->dead && live(v) && v->focus == to;
            break;
        }
    }
    vec_free(&vs);
    engine_leave(top->b);
    return found;
}

/**
 * Tell whether a field takes all of a value.
 * @param e (Element*)
 * @param s (Str)
 * @return (bool)
 */
static bool fits(Element* e, Str s) {
    const i64 most = field_most(e);
    return most < 0 || utf8_to_utf16_len(s) <= (u64)most;
}

/**
 * Type a value into a field that the user sees, in place of what is there.
 * @param v (View*)
 * @param e (Element*) or NULL
 * @param s (Str)
 * @return (bool)
 */
static bool fill(View* v, Element* e, Str s) {
    if (!e || !s.n || !live(v) || !control_mutable(e) || !fits(e, s) || !view_may_fill(v) ||
        !field_seen(v, e))
        return false;
    v->secret |= control_type(e) == CTL_PASSWORD;
    field_pick(v, e, s);
    return true;
}

/**
 * Tell whether the field with the focus is still the one that the user was looking at.
 * @param top (Page*)
 * @param s (const LoginSpot*)
 * @return (bool)
 */
static bool still_at(Page* top, const LoginSpot* s) {
    LoginSpot now;
    return page_login_at(top, &now) && now.code == s->code && !now.barred && now.page == s->page &&
           now.doc == s->doc && now.at == s->at && now.user == s->user && now.pass == s->pass &&
           !strcmp(now.origin, s->origin);
}

/**
 * Collect the field for a one-time code, or the row of fields that take a character each.
 * @param v (View*)
 * @param first (Element*)
 * @param want (size_t) characters
 * @param to (Element**) CODE_MOST; each is kept
 * @return (size_t) how many
 */
static size_t code_fields(View* v, Element* first, size_t want, Element** to) {
    size_t n = 0;
    int left = NODES_MAX;
    to[n++]  = keep(first);
    if (field_most(first) != 1)
        return n;
    for (Node* k = node_next(&first->n, &v->doc->n); k && n < want && left-- > 0;
         k       = node_next(k, &v->doc->n)) {
        Element* e = as_el(k);
        if (e && el_is(k, T_input) && control_form(e) == control_form(first) &&
            control_type(e) == control_type(first) && field_most(e) == 1)
            to[n++] = keep(e);
    }
    return n;
}

/**
 * Type a one-time code into the field that has the focus.
 * @param top (Page*)
 * @param s (const LoginSpot*) what the user was looking at when he chose
 * @param code (Str)
 * @return (LoginFilled)
 */
LoginFilled page_code_fill(Page* top, const LoginSpot* s, Str code) {
    if (page_is_far(top) && !top->dead)
        return far_code_fill(top, s, code);
    if (!s->code || !code.n || code.n > CODE_MOST || !still_at(top, s))
        return FILLED_NOTHING;
    engine_enter(top->b);
    View* v = focused_view(top);
    Element* to[CODE_MOST];
    size_t done = 0, n = code_fields(v, v->focus, code.n, to);
    for (size_t i = 0; i < n && (n == 1 || n == code.n); i++)
        done +=
            live(v) && in_view(v, to[i]) && fill(v, to[i], n == 1 ? code : str_sub(code, i, i + 1));
    for (size_t i = 0; i < n; i++)
        drop(to[i]);
    engine_leave(top->b);
    return done && done == n ? FILLED_PASSWORD : FILLED_NOTHING;
}

/**
 * Tell whether the field that has the focus in a tab takes a one-time code.
 * @param top (Page*)
 * @return (bool)
 */
bool page_writes_code(Page* top) {
    if (!top || top->dead || is_inner(top))
        return false;
    if (top->far) {
        const Far* at = far_typing(top)->far;
        return at->state.writes && at->state.code;
    }
    const View* v = focused_view(top);
    return live(v) && v->focus && takes_code(v->focus);
}

/**
 * Write a code as a field or row has room for it, without its dash if need be.
 * @param e (Element*)
 * @param code (Str)
 * @param out (Buf*)
 * @return (bool) false: it does not go in there
 */
static bool code_fits(Element* e, Str code, Buf* out) {
    const size_t row = box_row(e, NULL);
    const i64 most   = row >= 2 ? (i64)row : field_most(e);
    buf_puts(out, code);
    if (most > 1 && (i64)out->n > most) {
        out->n = 0;
        for (size_t i = 0; i < code.n; i++)
            if (code.p[i] != '-')
                buf_putc(out, code.p[i]);
    }
    if (control_type(e) == CTL_NUMBER)
        for (size_t i = 0; i < out->n; i++)
            if (!ch_digit(out->p[i]))
                return false;
    return most <= 1 || (row >= 2 ? (i64)out->n == most : (i64)out->n <= most);
}

/**
 * Put a code into a row of fields for a character each, or into the one field.
 * @param v (View*)
 * @param e (Element*) the one with the focus
 * @param code (Str)
 * @param whole (Str) of which it is a part, or empty
 * @return (void)
 */
static void put_code(View* v, Element* e, Str code, Str whole) {
    Element* to[CODE_MOST];
    const size_t n = box_row(e, to);
    if (n < 2 || n != code.n) {
        if (whole.n)
            edit_field_paste_part(v, e, code, whole);
        else
            edit_field_insert(v, e, code, "insertText");
        return;
    }
    for (size_t i = 0; i < n; i++)
        keep(to[i]);
    for (size_t i = 0; i < n; i++) {
        if (live(v) && in_view(v, to[i]) && control_mutable(to[i]))
            field_pick(v, to[i], str_sub(code, i, i + 1));
        drop(to[i]);
    }
}

/**
 * Put the code of a pasted text into the field with the focus, which may be one of a frame.
 * @param top (Page*)
 * @param s (const LoginSpot*) the field with the focus
 * @param code (Str)
 * @param whole (Str) the text; empty: the system types the code
 * @return (bool) false: nothing was done, the field is another one or has no room for it
 */
bool page_code_paste(Page* top, const LoginSpot* s, Str code, Str whole) {
    if (page_is_far(top) && !top->dead)
        return far_code_paste(top, s, code, whole);
    LoginSpot now;
    if (top && !top->dead && whole.n && pointer_of(top)->key_eaten)
        return true;
    if (!code.n || !page_login_at(top, &now) || !now.code || now.page != s->page ||
        now.doc != s->doc || now.at != s->at)
        return false;
    engine_enter(top->b);
    View* v         = focused_view(top);
    Element* e      = keep(v->focus);
    Buf fit         = {0};
    const bool room = code_fits(e, code, &fit);
    code            = buf_str(&fit);
    v->secret |= control_type(e) == CTL_PASSWORD;
    if (room && (!whole.n || clipboard_offer(v, &e->n, code)) && live(v) && v->focus == e &&
        control_mutable(e))
        put_code(v, e, code, whole);
    drop(e);
    buf_free(&fit);
    engine_leave(top->b);
    return room;
}

/**
 * Type a name and a password into the form around the field that has the focus.
 * @param top (Page*)
 * @param s (const LoginSpot*) what the user was looking at when he chose
 * @param user (Str) empty: leave its field
 * @param pass (Str) empty: leave its field
 * @param fresh (bool) pass is a new one
 * @return (LoginFilled) the password counts more than the name
 */
LoginFilled page_login_fill(Page* top, const LoginSpot* s, Str user, Str pass, bool fresh) {
    if (page_is_far(top) && !top->dead)
        return far_login_fill(top, s, user, pass, fresh);
    if (s->code || !still_at(top, s))
        return FILLED_NOTHING;
    engine_enter(top->b);
    View* v = focused_view(top);
    Form f;
    form_of_login(v, v->focus, &f);
    Element* to[3]  = {keep(f.user), keep(fresh ? f.fresh[0] : f.current),
                       keep(fresh ? f.fresh[1] : NULL)};
    v->signs_in     = true;
    LoginFilled did = fill(v, to[0], user) ? FILLED_NAME : FILLED_NOTHING;
    for (int i = 1; i < 3; i++)
        if (to[i] && !fits(to[i], pass))
            did = FILLED_TOO_LONG;

    for (int i = 1; i < 3; i++)
        if (to[i] && did != FILLED_TOO_LONG && live(v) && in_view(v, to[i]) &&
            control_type(to[i]) == CTL_PASSWORD && fill(v, to[i], pass))
            did = FILLED_PASSWORD;
    for (int i = 0; i < 3; i++)
        drop(to[i]);
    engine_leave(top->b);
    return did;
}

/**
 * Tell the host what is in the form around a field, when the user typed a password there.
 * @param v (View*)
 * @param at (Element*)
 * @param entered (bool) with Return
 * @return (void)
 */
static void tell(View* v, Element* at, bool entered) {
    const PageHost* h = &root_of(v->p)->h;
    LoginSent s       = {.doc = v->id, .sends = v->sends, .entered = entered};
    Form f;
    if (!h->login_sent || !view_may_fill(v) || !form_of_login(v, at, &f) ||
        !copy(s.origin, sizeof s.origin, v->site->ser))
        return;
    Element* pass  = f.nfresh && control_value(f.fresh[0]).n ? f.fresh[0] : f.current;
    Element* typed = pass ? pass : f.user;
    if (!typed || !control_of(typed)->by_user)
        return;
    if (pass) {
        s.pass  = control_value(pass);
        s.fresh = pass != f.current;
    }
    if (f.user)
        s.user = control_value(f.user);
    if (s.pass.n || (!pass && s.user.n))
        h->login_sent(h->ud, &s);
}

/**
 * Find a password field with something in it, or else a name of an account, and tell the host about
 * its form.
 * @param v (View*)
 * @param near (const Element*) a form, whose fields come first; or NULL
 * @return (void)
 */
static void tell_any(View* v, const Element* near) {
    Element* best = NULL;
    int score = 0, left = NODES_MAX;
    for (Node* n = &v->doc->n; n && score < 3 && left-- > 0; n = node_next(n, &v->doc->n)) {
        Element* e = as_el(n);
        if (!e || !el_is(n, T_input) || !login_field(e) || !control_value(e).n)
            continue;
        const int now = control_type(e) != CTL_PASSWORD   ? 1
                        : near && control_form(e) == near ? 3
                                                          : 2;
        if (now > score) {
            best  = e;
            score = now;
        }
    }
    if (best)
        tell(v, best, false);
}

/**
 * Note a click that may send a sign-in form: on something that looks as if it does anything, but
 * is no link to elsewhere.
 * @param v (View*)
 * @param e (Element*)
 * @return (void)
 */
void login_click(View* v, Element* e) {
    const ComputedStyle* cs = e ? e->style : NULL;
    if ((!v->signs_in && !v->fills) || !cs || control_is_text(control_type(e)))
        return;
    const Element* link = link_around(&e->n);
    const Str to        = link ? el_get(link, A_href) : S("");
    if (to.n && *to.p != '#' && !str_starts(to, S("javascript:")))
        return;
    Element* b = NULL;
    for (Node* n = &e->n; n && !b; n = n->parent)
        if (el_is(n, T_button) || el_is(n, T_input))
            b = (Element*)n;
    if (!b && !link && cs->cursor != CUR_POINTER && !str_ieq(el_get(e, A_role), S("button")))
        return;
    if (v->signs_in)
        tell_any(v, b ? control_form(b) : NULL);
    fill_tell(v, b ? control_form(b) : NULL);
}

/**
 * Note that Return was pressed: in a field of a sign-in form it sends that.
 * @param v (View*)
 * @return (void)
 */
void login_return(View* v) {
    Element* e = v->focus;
    if (!e || !el_is(&e->n, T_input))
        return;
    if (login_field(e))
        tell(v, e, true);
}

/**
 * Note that a form of a document is sent, by the user or by script.
 * @param v (View*)
 * @return (void)
 */
void login_submit(View* v) {
    if (v->signs_in && live(v))
        tell_any(v, NULL);
    fill_tell(v, NULL);
    v->sends++;
}

enum { SECRET_LEAST = 4 };

/**
 * Tell whether what is sent holds a password: as it is, as a form writes it, or as JSON does.
 * @param text (Str)
 * @param pass (Str)
 * @return (bool)
 */
static bool carries(Str text, Str pass) {
    Buf plus = {0}, plain = {0}, json = {0};
    buf_puts(&plus, text);
    for (size_t i = 0; i < plus.n; i++)
        plus.p[i] = plus.p[i] == '+' ? ' ' : plus.p[i];
    url_percent_decode(buf_str(&plus), &plain);
    for (size_t i = 0; i < pass.n; i++) {
        if (pass.p[i] == '"' || pass.p[i] == '\\')
            buf_putc(&json, '\\');
        buf_putc(&json, pass.p[i]);
    }
    const bool found = str_find(text, pass) >= 0 || str_find(text, buf_str(&json)) >= 0 ||
                       str_find(buf_str(&plain), pass) >= 0;
    buf_free(&plus);
    buf_free(&plain);
    buf_free(&json);
    return found;
}

/**
 * Note a request that a script sends: one that takes a typed password along signs in, whether or
 * not a form is sent.
 * @param v (View*) live
 * @param url (Str)
 * @param body (Str)
 * @return (void)
 */
void login_carried(View* v, Str url, Str body) {
    int left = NODES_MAX;
    if (!v->signs_in || !str_starts(url, S("http")))
        return;
    for (Node* n = &v->doc->n; n && left-- > 0; n = node_next(n, &v->doc->n)) {
        Element* e = as_el(n);
        if (!e || !el_is(n, T_input) || control_type(e) != CTL_PASSWORD || !control_of(e) ||
            !control_of(e)->by_user)
            continue;
        const Str pass = control_value(e);
        if (pass.n >= SECRET_LEAST && (carries(body, pass) || carries(url, pass))) {
            tell(v, e, false);
            return;
        }
    }
}

/**
 * Note that a script of a page sends something by a way that is not a fetch.
 * @param p (Page*)
 * @param url (Str) where to
 * @param body (Str)
 * @return (void)
 */
void page_login_sends(Page* p, Str url, Str body) {
    if (!live(p->v))
        return;
    login_carried(p->v, url, body);
    p->v->sends++;
}

/**
 * Look for a password field in a document that the user sees, or for the password itself in a field
 * that shows it.
 * @param v (View*)
 * @param pass (Str)
 * @return (bool)
 */
static bool asks(View* v, Str pass) {
    int left = NODES_MAX;
    for (Node* n = &v->doc->n; n && left-- > 0; n = node_next(n, &v->doc->n)) {
        Element* e = as_el(n);
        Rect r;
        if (!e || !el_is(n, T_input) || !box_of(n))
            continue;
        if ((control_type(e) == CTL_PASSWORD || (pass.n && str_eq(control_value(e), pass))) &&
            field_drawn(v, e, &r))
            return true;
    }
    return false;
}

/**
 * Tell what came of a sign-in: a page that asks for the password again has refused it.
 * @param top (Page*)
 * @param s (const LoginSent*)
 * @return (LoginResult)
 */
LoginResult page_login_result(Page* top, const LoginSent* s) {
    if (top && !top->dead && top->far && !top->loading && !s->http)
        return far_login_result(top, s);
    if (!top || top->dead || top->loading)
        return LOGIN_WAITING;
    if (s->http)
        return top->v->id == s->doc ? LOGIN_WAITING
               : top->v->is_error || top->v->nav_res.status >= 400 ||
                       !str_eq(top->v->site->ser, str_c(s->origin))
                   ? LOGIN_REFUSED
                   : LOGIN_PASSED;
    ViewList vs = {0};
    bool same = false, asked = false, sent = true;
    views_of(top, &vs);
    for (size_t i = 0; i < vs.n; i++) {
        if (vs.p[i]->id == s->doc) {
            same = true;
            sent = vs.p[i]->sends != s->sends;
        }
        asked |= live(vs.p[i]) && asks(vs.p[i], s->pass);
    }
    vec_free(&vs);
    if (same)
        return asked ? LOGIN_WAITING : sent ? LOGIN_PASSED : LOGIN_GONE;
    return asked || top->v->is_error || top->v->nav_res.status >= 400 ? LOGIN_REFUSED
                                                                      : LOGIN_PASSED;
}
