#include "autofill.h"
#include "otp.h"
#include "phones.h"
#include "passkey_ask.h"
#include "window_priv.h"
#include <math.h>
#include <openssl/crypto.h>
#include <stdio.h>

#define HASTE_MS 350
#define WORKS_MS 6e4
#define STEP_MS 6e5
#define KEEP_MS 3e5
#define NOTHING "Nothing was filled: the form changed or is covered"
#define TOO_LONG "Password not filled: it is longer than this field takes"
#define PROMPT_MS 3e3
#define GONE_MS 1e4
#define AGAIN_MS 600
#define LOOK_MS 120

f64 login_sure_ms = 700;

/**
 * Tell whether nothing may be kept of what this window does.
 * @return (bool)
 */
static bool forgetful(void) { return app.prof.incognito; }

/**
 * Append how an origin is called: its host, with the port when it has one, and the scheme when that
 * is not https.
 * @param origin (Str)
 * @param out (Buf*)
 * @return (void)
 */
void vault_origin_shown(Str origin, Buf* out) {
    buf_puts(out, str_starts(origin, S("https://")) ? str_sub(origin, 8, origin.n) : origin);
}

/**
 * Return the card of a window, making it first.
 * @param w (Win*)
 * @return (LoginCard*)
 */
static LoginCard* card_of(Win* w) {
    if (!w->login)
        w->login = xcalloc(1, sizeof *w->login);
    return w->login;
}

/**
 * Return what is on show in a window.
 * @param w (const Win*)
 * @return (LoginMode)
 */
LoginMode login_mode(const Win* w) { return w->login ? (LoginMode)w->login->mode : LOGIN_OFF; }

/**
 * Change what is on show.
 * @param w (Win*)
 * @param mode (LoginMode)
 * @return (void)
 */
void login_show(Win* w, LoginMode mode) {
    LoginCard* c = card_of(w);
    if (c->mode == mode)
        return;
    c->mode  = (u8)mode;
    c->since = now_ms();
    c->sel   = LC_NONE;
    if (mode != LOGIN_PICK)
        OPENSSL_cleanse(c->made, sizeof c->made);
    win_dirty(w, DIRTY(L_LOGIN));
    plat_ax_changed(w);
}

/**
 * Free the card of a window.
 * @param w (Win*)
 * @return (void)
 */
void login_end(Win* w) {
    if (w->login)
        OPENSSL_cleanse(w->login->made, sizeof w->login->made);
    free(w->login);
    w->login = NULL;
}

/**
 * Tell whether a name begins with what is typed, in any case.
 * @param user (Str)
 * @param typed (Str)
 * @return (bool)
 */
static bool begins(Str user, Str typed) {
    return user.n >= typed.n && str_ieq(str_sub(user, 0, typed.n), typed);
}

/**
 * List the passkeys that the page waits for in its sign-in field.
 * @param c (LoginCard*) with its spot
 * @param t (const Tab*)
 * @return (void)
 */
static void list_keys(LoginCard* c, const Tab* t) {
    const Passkey* k[PASSKEY_MAX];
    c->waits       = passkey_waits(t, str_c(c->spot.origin));
    c->nkeys       = 0;
    const size_t n = c->waits ? passkey_offers(t, k, PASSKEY_MAX) : 0;
    c->others      = n > PASSKEY_MAX;
    for (size_t i = 0; i < MIN(n, (size_t)PASSKEY_MAX); i++)
        if (k[i]->id.n == sizeof c->keys[0])
            memcpy(c->keys[c->nkeys++], k[i]->id.p, sizeof c->keys[0]);
}

/**
 * List the accounts of the site of the field that go on from the name that is typed.
 * @param c (LoginCard*) with its spot
 * @param t (const Tab*)
 * @param all (bool) those with another name, too
 * @return (bool) there is something to offer
 */
static bool list(LoginCard* c, const Tab* t, bool all) {
    enum { MANY = 200 };

    const Login* l[MANY];
    const size_t n        = vault_serving(str_c(c->spot.origin), l, MANY);
    const bool asked      = all;
    const PhoneItem* sent = c->spot.code ? phones_code(str_c(c->spot.origin), str_c(t->url)) : NULL;
    c->phone              = sent ? sent->id : 0;
    c->n = c->more = 0;
    if (c->spot.code) {
        c->waits = c->others = false;
        c->nkeys             = 0;
        all                  = true;
    } else
        list_keys(c, t);
    for (size_t i = 0; i < MIN(n, (size_t)MANY); i++)
        all |= !strcmp(l[i]->user, c->spot.name) && !c->typing;
    for (size_t i = 0; i < MIN(n, (size_t)MANY); i++) {
        if ((c->spot.code && !l[i]->code) ||
            (!all && !begins(str_c(l[i]->user), str_c(c->spot.name))))
            continue;
        if (c->n < PICK_MAX)
            c->ids[c->n++] = l[i]->id;
        else
            c->more++;
    }
    return c->n || c->phone || c->spot.fresh || c->nkeys || (c->waits && asked);
}

/**
 * Tell whether the card still hangs from the field with the focus, and follow that.
 * @param w (Win*)
 * @param t (Tab*)
 * @return (bool)
 */
static bool follow(Win* w, Tab* t) {
    LoginCard* c = w->login;
    LoginSpot s;
    bool there;
    if (c->phone && !phones_item_by(c->phone))
        return false;
    PG(there = page_login_at(t->page, &s));
    if (!there || s.barred || s.page != c->spot.page || s.doc != c->spot.doc ||
        s.at != c->spot.at || strcmp(s.origin, c->spot.origin))
        return false;
    if ((s.code || s.at == s.pass) && s.held != c->spot.held)
        return false;
    const Rect was = c->spot.r;
    if (fabsf(was.x - s.r.x) > 2 || fabsf(was.y - s.r.y) > 2) {
        c->since = now_ms();
        win_dirty(w, DIRTY(L_LOGIN));
    }
    const bool typed = strcmp(s.name, c->spot.name) != 0;
    c->spot          = s;
    if (typed) {
        c->typing = true;
        c->sel    = LC_NONE;
        win_dirty(w, DIRTY(L_LOGIN));
        return list(c, t, false);
    }
    return true;
}

/**
 * Tell the user why there is nothing to choose from here.
 * @param w (Win*)
 * @param s (const LoginSpot*) or NULL, when there is no field
 * @return (void)
 */
static void explain(Win* w, const LoginSpot* s) {
    Buf m = {0};
    if (!s)
        buf_puts(&m, tr_text(S("No sign-in form was found on this page")));
    else if (s->barred)
        buf_puts(&m,
                 tr_text(S("Passwords are not filled here: this form belongs to another site, or "
                           "sends them without encryption")));
    else if (vault_state() == SECRET_NO_STORE)
        buf_puts(&m, tr_text(S(APP_NAME " cannot keep passwords on this system yet")));
    else if (vault_state() != SECRET_OK)
        buf_puts(&m, tr_text(S("The system did not let this browser read its saved passwords")));
    else if (s->code) {
        buf_puts(&m, tr_text(S("No one-time code is kept for ")));
        vault_origin_shown(str_c(s->origin), &m);
    } else {
        buf_puts(&m, tr_text(S("No password is saved for ")));
        vault_origin_shown(str_c(s->origin), &m);
        Buf twin = {0};
        if (str_starts(str_c(s->origin), S("http://")))
            buf_printf(&twin, "https%s", s->origin + 4);
        if (vault_for(buf_str(&twin), NULL, 0))
            buf_puts(&m, tr_text(S(", only for its encrypted pages")));
        buf_free(&twin);
    }
    buf_putc(&m, 0);
    win_toast(w, m.p, 0);
    buf_free(&m);
}

/**
 * Nothing is to be chosen for a field: look for addresses and cards, or say why.
 * @param w (Win*)
 * @param asked (bool) the user wanted passwords
 * @param s (const LoginSpot*) or NULL, when there is no field
 * @return (void)
 */
static void no_accounts(Win* w, bool asked, const LoginSpot* s) {
    if (login_mode(w) == LOGIN_PICK)
        login_show(w, LOGIN_OFF);
    if (asked)
        explain(w, s);
    else
        fill_look(w, false);
}

/**
 * Make the new password that the card offers, by the settings and what the field asks for.
 * @param c (LoginCard*) with its spot
 * @return (void)
 */
static void make_password(LoginCard* c) {
    const Settings* set = &app.prof.set;
    Buf b               = {0};
    pass_generate(&(GenPrefs){set->gen_length, set->gen_kinds, !set->gen_plain},
                  str_c(c->spot.rules), c->spot.least, c->spot.most, &b);
    snprintf(c->made, sizeof c->made, STR_FMT, STR_ARG(buf_str(&b)));
    secret_free(&b);
}

/**
 * Show the accounts for the field that has the focus, when it is one for signing in and there are
 * any.
 * @param w (Win*)
 * @param asked (bool) for this very thing: say so when there are none
 * @return (void)
 */
static void look(Win* w, bool asked) {
    Tab* t = win_tab(w);
    LoginSpot s;
    bool found = false;
    if (t && t->page && w->focus == FOCUS_PAGE && !app.in_page && !t->reader && !t->print &&
        (asked || !page_tells(t->page)))
        PG(found = page_login_at(t->page, &s));
    if (!found) {
        no_accounts(w, asked, NULL);
        return;
    }
    LoginCard* c     = card_of(w);
    c->again         = 0;
    const bool again = c->mode == LOGIN_PICK && c->spot.at == s.at && c->spot.doc == s.doc;
    c->spot          = s;
    c->tab           = t->id;
    c->typing        = false;
    if (s.barred || !list(c, t, asked)) {
        no_accounts(w, asked, &s);
        return;
    }
    if (again)
        return;
    login_show(w, LOGIN_OFF);
    login_show(w, LOGIN_PICK);
    if (s.fresh)
        make_password(c);
    if (asked)
        c->sel = c->phone   ? LC_PHONE
                 : c->nkeys ? LC_PASSKEY
                 : s.fresh  ? LC_MADE
                 : c->n     ? LC_ROW
                            : LC_OTHER_KEY;
}

/**
 * Show what there is for the field with the focus, now or as soon as the page has it.
 * @param w (Win*)
 * @param asked (bool) for this very thing: say so when there are none
 * @return (void)
 */
void login_look(Win* w, bool asked) {
    LoginCard* c = card_of(w);
    c->again     = asked ? 0 : now_ms() + AGAIN_MS;
    c->tab       = win_tab(w) ? win_tab(w)->id : 0;
    look(w, asked);
}

/**
 * Look for the field again that has just been clicked.
 * @param w (Win*)
 * @param now (f64)
 * @return (f64) in how many ms to do it once more
 */
static f64 look_again(Win* w, f64 now) {
    LoginCard* c = w->login;
    if (!c || !c->again)
        return INFINITY;
    if (now > c->again || c->mode != LOGIN_OFF || !win_tab(w) || win_tab(w)->id != c->tab)
        c->again = 0;
    else
        look(w, false);
    return c->again ? LOOK_MS / 2 : INFINITY;
}

/**
 * Give the focus to the first sign-in field of the page and show the accounts for it.
 * @param w (Win*)
 * @return (void)
 */
void login_seek(Win* w) {
    Tab* t = win_tab(w);
    if (!t || !t->page || app.in_page)
        return;
    if (w->focus != FOCUS_PAGE)
        win_focus(w, FOCUS_PAGE);
    if (t->page)
        PG(page_login_seek(t->page));
    if (win_tab(w) == t)
        login_look(w, true);
}

/**
 * Return the tab with an id when it is the one with the input and still has its page.
 * @param w (Win*)
 * @param id (int)
 * @return (Tab*) or NULL
 */
Tab* login_still(Win* w, int id) {
    Tab* t = w->closing ? NULL : win_tab(w);
    return t && t->id == id && t->page && !app.in_page ? t : NULL;
}

/**
 * Fill the field for it with the one-time code of now.
 * @param w (Win*)
 * @param t (Tab*)
 * @param s (const LoginSpot*)
 * @param key (Str)
 * @return (LoginFilled)
 */
static LoginFilled fill_code(Win* w, Tab* t, const LoginSpot* s, Str key) {
    Otp o;
    char code[12];
    LoginFilled did = FILLED_NOTHING;
    if (otp_parse(key, &o) && otp_code(&o, wall_ms(), code))
        PG(did = page_code_fill(t->page, s, str_c(code)));
    OPENSSL_cleanse(&o, sizeof o);
    OPENSSL_cleanse(code, sizeof code);
    if (!w->closing)
        win_toast(w, did ? "One-time code filled" : NOTHING, 0);
    return did;
}

/**
 * Fill the field with the one-time code that a phone has sent.
 * @param w (Win*)
 * @return (void)
 */
static void fill_sent_code(Win* w) {
    const LoginSpot s  = w->login->spot;
    const PhoneItem* i = phones_item_by(w->login->phone);
    const int id       = w->login->phone;
    Tab* t             = login_still(w, w->login->tab);
    char code[PHONE_CODE + 1];
    LoginFilled did = FILLED_NOTHING;
    login_show(w, LOGIN_OFF);
    if (!i || !t)
        return;
    memcpy(code, i->code, sizeof code);
    PG(did = page_code_fill(t->page, &s, str_c(code)));
    OPENSSL_cleanse(code, sizeof code);
    if (did)
        phones_item_done(id);
    if (!w->closing)
        win_toast(w, did ? "One-time code filled" : NOTHING, 0);
}

/**
 * Fill the form with an account, once the user has proven that it is theirs.
 * @param w (Win*)
 * @param id (u64)
 * @return (void)
 */
static void fill_account(Win* w, u64 id) {
    const LoginSpot s = w->login->spot;
    const int tab     = w->login->tab;
    const Login* l    = vault_find(id);
    login_show(w, LOGIN_OFF);
    if (!l || !vault_serves(l, str_c(s.origin)))
        return;
    Buf why = {0};
    buf_puts(&why, s.code ? tr_text(S("fill the one-time code for "))
                          : tr_text(S("fill the password for ")));
    vault_origin_shown(str_c(s.origin), &why);
    buf_putc(&why, 0);
    const bool open = vault_unlock(why.p);
    buf_free(&why);
    Tab* t = login_still(w, tab);
    l      = vault_find(id);
    LoginSecret secret;
    if (!open || !t || !l)
        return;
    if (!vault_secret(id, &secret)) {
        win_toast(w, "The password could not be read from the password store", 0);
        return;
    }
    if (s.code) {
        const bool filled = fill_code(w, t, &s, secret.code) != FILLED_NOTHING;
        if (filled)
            vault_code_used(id, secret.code);
        if (filled && !forgetful())
            vault_used(id);
        login_secret_free(&secret);
        return;
    }
    char* user = str_dupz(str_c(l->user));
    LoginFilled did;
    PG(did = page_login_fill(t->page, &s, str_c(user), secret.pass, s.fresh));
    login_secret_free(&secret);
    free(user);
    if (did && did != FILLED_TOO_LONG && !forgetful())
        vault_used(id);
    if (!w->closing)
        win_toast(w,
                  did == FILLED_PASSWORD   ? "Password filled"
                  : did == FILLED_TOO_LONG ? TOO_LONG
                  : did                    ? "Name filled. No field for the password is to be seen"
                                           : NOTHING,
                  0);
}

/**
 * Fill the form with the password that was made for it, and keep that at once: the site may take it
 * even when nothing tells so.
 * @param w (Win*)
 * @return (void)
 */
static void fill_made(Win* w) {
    LoginCard* c      = w->login;
    const LoginSpot s = c->spot;
    Tab* t            = login_still(w, c->tab);
    char made[sizeof c->made];
    memcpy(made, c->made, sizeof made);
    login_show(w, LOGIN_OFF);
    LoginFilled did = FILLED_NOTHING;
    bool kept       = false;
    if (t && *made)
        PG(did = page_login_fill(t->page, &s, S(""), str_c(made), true));
    if (did == FILLED_PASSWORD && !forgetful())
        kept = vault_put(str_c(s.origin), str_c(s.name), str_c(made));
    OPENSSL_cleanse(made, sizeof made);
    if (w->closing)
        return;
    win_toast(w,
              did == FILLED_TOO_LONG   ? TOO_LONG
              : did != FILLED_PASSWORD ? NOTHING
              : kept                   ? "Strong password filled and saved"
              : forgetful()            ? "Strong password filled. Private windows do not save it"
                                       : "Strong password filled, but it could not be saved",
              0);
    if (kept)
        pages_touch(LIB_PASSWORDS);
}

/**
 * Forget what the user has sent from a tab.
 * @param t (Tab*)
 * @return (void)
 */
void login_drop(Tab* t) {
    if (!t->offer)
        return;
    secret_free(&t->offer->text);
    free(t->offer);
    t->offer = NULL;
    if (t->win && login_mode(t->win) == LOGIN_SAVE && t->win->login->tab == t->id)
        login_show(t->win, LOGIN_OFF);
}

/**
 * Page host: the user may have sent a sign-in form.
 * @param ud (void*)
 * @param s (const LoginSent*)
 * @return (void)
 */
void login_sent(void* ud, const LoginSent* s) {
    Tab* t = ud;
    if (!t->win || !app.prof.set.vault_offer || forgetful() || vault_state() == SECRET_NO_STORE)
        return;
    const LoginOffer* was = t->offer;
    if (was && was->ready && !s->pass.n)
        return;
    const bool goes_on = was && !s->http && !strcmp(was->sent.origin, s->origin) &&
                         wall_ms() - was->at < STEP_MS && was->sent.user.n;
    LoginOffer* now    = xcalloc(1, sizeof *now);
    const Str user     = s->user.n || !goes_on ? s->user : was->sent.user;
    now->sent          = *s;
    now->at            = wall_ms();
    buf_reserve(&now->text, user.n + s->pass.n + 1);
    buf_puts(&now->text, user);
    buf_puts(&now->text, s->pass);
    now->sent.user = str_n(now->text.p, user.n);
    now->sent.pass = str_n(now->text.p + user.n, s->pass.n);
    login_drop(t);
    t->offer = now;
    plat_wake();
}

/**
 * Guess the account of a page that did not say: the one used last, before those without a name.
 * @param origin (Str)
 * @return (u64) 0: there is none
 */
static u64 likely(Str origin) {
    enum { MANY = 30 };

    const Login* l[MANY];
    const size_t n = MIN(vault_for(origin, l, MANY), (size_t)MANY);
    for (size_t i = 0; i < n; i++)
        if (*l[i]->user)
            return l[i]->id;
    return n ? l[0]->id : 0;
}

/**
 * Decide what to do with a password that has worked.
 * @param t (Tab*)
 * @return (void)
 */
static void judge(Tab* t) {
    LoginOffer* o        = t->offer;
    const Str origin     = str_c(o->sent.origin);
    const VaultVerdict v = vault_judge(origin, o->sent.user, o->sent.pass);
    if (v == VAULT_NEW || v == VAULT_CHANGED) {
        o->ready = true;
        o->known = v == VAULT_CHANGED;
        o->who   = o->known && !o->sent.user.n ? likely(origin) : 0;
        o->from  = o->known ? 0 : vault_outdated(origin, o->sent.user, o->sent.pass);
        o->at    = wall_ms();
        return;
    }
    if (v == VAULT_NAMELESS && vault_put(origin, o->sent.user, o->sent.pass))
        pages_touch(LIB_PASSWORDS);
    if (v == VAULT_SAME)
        for (size_t i = 0; i < vault_count(); i++) {
            const Login* l = vault_at(i);
            if (str_eq(str_c(l->origin), origin) && str_eq(str_c(l->user), o->sent.user)) {
                vault_used(l->id);
                break;
            }
        }
    login_drop(t);
}

/**
 * Decide about a form that went away while its document sent nothing.
 * @param o (LoginOffer*)
 * @return (LoginResult)
 */
static LoginResult without_request(LoginOffer* o) {
    const f64 now = wall_ms();
    if (!o->gone)
        o->gone = now;
    if (o->sent.entered && o->gone - o->at < PROMPT_MS)
        return LOGIN_PASSED;
    return now - o->gone > GONE_MS ? LOGIN_REFUSED : LOGIN_WAITING;
}

/**
 * See what came of what was sent from a tab.
 * @param t (Tab*)
 * @return (f64) in how many ms to look again
 */
static f64 watch(Tab* t) {
    LoginOffer* o = t->offer;
    if (!o)
        return INFINITY;
    const f64 sent = o->at, past = wall_ms() - sent;
    if (past < 0 || past > (o->ready ? KEEP_MS : o->sent.pass.n ? WORKS_MS : STEP_MS)) {
        login_drop(t);
        return INFINITY;
    }
    if (o->ready)
        return KEEP_MS - past;
    if (!o->sent.pass.n)
        return STEP_MS - past;
    LoginResult r = LOGIN_WAITING;
    if (t->page)
        PG(r = page_login_result(t->page, &o->sent));
    if (t->offer != o || o->at != sent)
        return 0;
    if (r == LOGIN_GONE)
        r = without_request(o);
    else
        o->gone = 0;
    o->passed = r != LOGIN_PASSED ? 0 : o->passed ? o->passed : wall_ms();
    if (r == LOGIN_WAITING || (o->passed && wall_ms() - o->passed < login_sure_ms))
        return LOOK_MS;
    if (r == LOGIN_PASSED)
        judge(t);
    else {
        OPENSSL_cleanse((char*)o->sent.pass.p, o->sent.pass.n);
        o->sent.pass = S("");
        o->at        = wall_ms();
    }
    return 0;
}

/**
 * Return what a window offers to keep, or NULL.
 * @param w (const Win*)
 * @return (const LoginOffer*)
 */
const LoginOffer* login_offer(const Win* w) {
    const Tab* t = win_tab((Win*)w);
    return t && t->offer && t->offer->ready ? t->offer : NULL;
}

/**
 * Keep the password that the card is about, and say so.
 * @param w (Win*)
 * @param t (Tab*)
 * @return (void)
 */
static void keep(Win* w, Tab* t) {
    const LoginOffer* o = t->offer;
    const Login* l      = o->who ? vault_find(o->who) : NULL;
    char* user          = str_dupz(l ? str_c(l->user) : o->sent.user);
    const bool known = o->known, moves = o->from && vault_upgrade(o->from),
               ok = moves || vault_put(str_c(o->sent.origin), str_c(user), o->sent.pass);
    free(user);
    if (!ok) {
        win_toast(w, "The password could not be saved: the password store refused it", 0);
        return;
    }
    login_drop(t);
    pages_touch(LIB_PASSWORDS);
    win_toast(w,
              moves   ? "Password moved to the encrypted site"
              : known ? "Password updated"
                      : "Password saved",
              0);
}

/**
 * Let the user choose the account that the new password is for.
 * @param w (Win*)
 * @param o (LoginOffer*)
 * @return (void)
 */
static void choose_who(Win* w, LoginOffer* o) {
    enum { MANY = 30 };

    const Login* l[MANY];
    MenuItem items[MANY];
    u64 ids[MANY];
    const int n = (int)MIN(vault_for(str_c(o->sent.origin), l, MANY), (size_t)MANY);
    for (int i = 0; i < n; i++) {
        ids[i] = l[i]->id;
        items[i] =
            (MenuItem){*l[i]->user ? l[i]->user : "No name", i + 1, false, l[i]->id == o->who};
    }
    const Rect r   = login_rect(w, LC_WHO);
    const int tab  = w->login->tab;
    const int pick = plat_menu(w, r.x, r.y + r.h, items, n);
    const Tab* t   = w->closing ? NULL : win_tab(w);
    if (pick && t && t->id == tab && t->offer == o)
        o->who = ids[pick - 1];
}

/**
 * Sign in with a passkey of the list, or with another one.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
static void press_passkey(Win* w, int i) {
    const LoginCard* c = w->login;
    u8 id[sizeof c->keys[0]];
    const bool listed = i < c->nkeys;
    if (listed)
        memcpy(id, c->keys[i], sizeof id);
    login_show(w, LOGIN_OFF);
    passkey_use(w, listed ? str_n((char*)id, sizeof id) : S(""));
}

/**
 * Do what a control of the card is for, unless it came up or moved just now: then the click was
 * meant for the page.
 * @param w (Win*)
 * @param control (int) a LoginControl
 * @return (void)
 */
void login_press(Win* w, int control) {
    LoginCard* c = w->login;
    Tab* t       = win_tab(w);
    if (login_mode(w) == LOGIN_OFF || app.in_page || !t || t->id != c->tab ||
        rect_empty(login_rect(w, control)) || !pressed_after(c->since, HASTE_MS))
        return;
    if (c->mode == LOGIN_FILL || c->mode == LOGIN_KEEP) {
        fill_press(w, control);
        return;
    }
    if (control >= LC_PASSKEY) {
        if (control == LC_PHONE)
            fill_sent_code(w);
        else
            press_passkey(w, control - LC_PASSKEY);
        return;
    }
    if (control >= LC_ROW && control < LC_ROW + c->n)
        fill_account(w, c->ids[control - LC_ROW]);
    else if (control == LC_MADE)
        fill_made(w);
    else if (control == LC_MORE) {
        login_show(w, LOGIN_OFF);
        win_command(w, CMD_PASSWORDS);
    }
    if (control < LC_WHO)
        return;
    LoginOffer* o = t->offer;
    if (!o)
        return;
    if (w->focus == FOCUS_CHROME && control != LC_WHO)
        win_focus(w, FOCUS_PAGE);
    if (control == LC_WHO)
        choose_who(w, o);
    else if (control == LC_SAVE)
        keep(w, t);
    else {
        if (control == LC_NEVER) {
            const bool ok = vault_never(str_c(o->sent.origin), true);
            win_toast(w,
                      ok ? "You will not be asked for this site again"
                         : "The password store did not take this down: you may be asked again",
                      0);
        }
        login_drop(t);
    }
    win_dirty(w, DIRTY(L_LOGIN));
}

/**
 * Go to the next choice of the card, and say what it is.
 * @param w (Win*)
 * @param by (int) 1 or -1
 * @return (void)
 */
static void step(Win* w, int by) {
    LoginCard* c = w->login;
    int there[LC__N], n = 0, at = by > 0 ? -1 : 0;
    if (!rect_empty(c->item[LC_PHONE]))
        there[n++] = LC_PHONE;
    for (int i = LC_PASSKEY; i <= LC_OTHER_KEY; i++)
        if (!rect_empty(c->item[i]))
            there[n++] = i;
    if (!rect_empty(c->item[LC_MADE]))
        there[n++] = LC_MADE;
    for (int i = LC_ROW; i <= LC_MORE; i++)
        if (i != LC_MADE && !rect_empty(c->item[i]))
            there[n++] = i;
    for (int i = 0; i < n; i++)
        at = there[i] == c->sel ? i : at;
    if (!n)
        return;
    c->sel = there[(at + by + n) % n];
    Buf b  = {0};
    login_name(w, c->sel, &b);
    access_say(w, STR_FMT, STR_ARG(buf_str(&b)));
    buf_free(&b);
    win_dirty(w, DIRTY(L_LOGIN));
}

/**
 * Handle a key while the accounts are listed: the arrows choose, Return fills, Escape closes.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) true when the page is not to get it
 */
bool login_key(Win* w, const KeyInfo* k, bool dn) {
    LoginCard* c = w->login;
    const bool open =
        (login_mode(w) == LOGIN_PICK || login_mode(w) == LOGIN_FILL) && w->focus == FOCUS_PAGE;
    if (!dn) {
        const bool mine = c && c->took;
        if (c)
            c->took = false;
        return mine;
    }
    if (c)
        c->again = 0;
    if (!open || k->meta || k->ctrl || k->alt || k->shift || app.in_page)
        return false;
    const bool below = str_eq(k->key, S("ArrowDown")), above = str_eq(k->key, S("ArrowUp"));
    const bool go = str_eq(k->key, S("Enter")) && c->sel, out = str_eq(k->key, S("Escape"));
    if (!below && !above && !go && !out)
        return false;
    c->took = true;
    if (out) {
        c->fills = false;
        login_show(w, LOGIN_OFF);
    } else if (go && !k->repeat)
        login_press(w, c->sel);
    else if (!go)
        step(w, below ? 1 : -1);
    return true;
}

/**
 * Bring the card up to date with the page and the tab that the window shows.
 * @param w (Win*)
 * @return (void)
 */
void login_frame(Win* w) {
    Tab* t          = win_tab(w);
    LoginMode mode  = login_mode(w);
    const bool here = mode && t && t->id == w->login->tab;
    if (app.in_page || !t)
        return;
    if (mode == LOGIN_PICK && (!here || !t->page || w->focus != FOCUS_PAGE || !follow(w, t)))
        login_show(w, LOGIN_OFF);
    if (mode == LOGIN_SAVE && (!here || !login_offer(w)))
        login_show(w, LOGIN_OFF);
    if (login_mode(w) == LOGIN_OFF && login_offer(w)) {
        card_of(w)->tab = t->id;
        login_show(w, LOGIN_SAVE);
        const LoginOffer* o = login_offer(w);
        access_say(w, tr("%s for %s? Press F6 to answer"),
                   o->from    ? tr("Move the password to the encrypted site")
                   : o->known ? tr("Update the password")
                              : tr("Save the password"),
                   o->sent.origin);
    }
    fill_frame(w);
}

/**
 * Look at what was sent and at the cards that are open, and lock the passwords when it is time.
 * @param now (f64) now_ms
 * @return (f64) when to call again
 */
f64 login_pump(f64 now) {
    const u32 was = vault_gen();
    f64 wait      = forgetful() ? INFINITY : vault_pump();
    if (vault_gen() != was)
        pages_touch(LIB_PASSWORDS);
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        for (size_t k = 0; k < w->tabs.n; k++)
            wait = MIN(wait, watch(w->tabs.p[k]));
        if (w->peek)
            wait = MIN(wait, watch(w->peek));
        if (login_mode(w) || login_offer(w) || fill_offer(w))
            login_frame(w);
        wait = MIN(wait, look_again(w, now));
        if (login_mode(w) == LOGIN_PICK || login_mode(w) == LOGIN_FILL)
            wait = MIN(wait, LOOK_MS);
    }
    return now + wait;
}
