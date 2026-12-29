#include "autofill.h"
#include "passkey_ask.h"
#include "phones.h"
#include "kit.h"
#include "mirror.h"
#include <stdio.h>

#define PAD 6.f
#define HEAD_H 28.f
#define ROW_H 34.f
#define MADE_H 50.f
#define FOOT_H 32.f
#define PICK_W 280.f
#define PICK_W_MOST 380.f
#define SAVE_W 332.f
#define SAVE_PAD 16.f
#define SAVE_HEAD 60.f
#define SAVE_ROW 32.f
#define BTN_H 28.f
#define DOTS                                                                                       \
    "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80" \
    "\xA2"

#define HTTP_TAG "from http"

static const TextStyle T_MADE = {12, 500, true};

static const char* const buttons[LC__N] = {
    [LC_SAVE] = "Save", [LC_LATER] = "Not Now", [LC_NEVER] = "Never"};

/**
 * Place the rows of the accounts below the field, or above it when there is more room.
 * @param w (Win*)
 * @param c (LoginCard*)
 * @return (void)
 */
static void layout_pick(Win* w, LoginCard* c) {
    const Rect page = w->g.page;
    const Rect at   = mirror_rect_in((Rect){0, 0, page.w, page.h}, c->spot.r);
    const f32 bw    = MIN(CLAMP(at.w, PICK_W, PICK_W_MOST), page.w - 12);
    const f32 top = page.y + at.y, low = top + at.h, base = HEAD_H + FOOT_H + PAD + 3;
    const f32 room  = MAX(page.y + page.h - 6 - low - 4, top - 4 - page.y);
    const f32 above = (c->spot.fresh || c->phone ? MADE_H : 0) + (f32)(c->nkeys + c->waits) * ROW_H;
    c->rows         = c->n;
    while (c->rows > 1 && base + above + (f32)c->rows * ROW_H > room)
        c->rows--;
    const f32 h = base + above + (f32)c->rows * ROW_H;
    if (at.y + at.h < 0 || at.y > page.h || at.x > page.w || at.x + at.w < 0)
        return;
    f32 y = low + 4;
    if (y + h > page.y + page.h - 6 && top - h - 4 > page.y)
        y = top - h - 4;
    c->box = (Rect){roundf(CLAMP(page.x + at.x, page.x + 6, page.x + page.w - bw - 6)), roundf(y),
                    roundf(bw), h};
    f32 x = c->box.x + PAD, rw = c->box.w - 2 * PAD;
    y = c->box.y + HEAD_H;
    for (int i = 0; i < c->nkeys + c->waits; i++, y += ROW_H)
        c->item[i < c->nkeys ? LC_PASSKEY + i : LC_OTHER_KEY] = (Rect){x, y, rw, ROW_H - 2};
    if (c->phone) {
        c->item[LC_PHONE] = (Rect){x, y, rw, MADE_H - 2};
        y += MADE_H;
    } else if (c->spot.fresh) {
        c->item[LC_MADE] = (Rect){x, y, rw, MADE_H - 2};
        y += MADE_H;
    }
    for (int i = 0; i < c->rows; i++, y += ROW_H)
        c->item[LC_ROW + i] = (Rect){x, y, rw, ROW_H - 2};
    c->item[LC_MORE] = (Rect){x, y + 5, rw, FOOT_H - 2};
}

/**
 * Tell whether the site of an offer is reached without encryption, but for this Mac itself.
 * @param o (const LoginOffer*)
 * @return (bool)
 */
static bool bare(const LoginOffer* o) {
    const Str origin = str_c(o->sent.origin);
    return str_starts(origin, S("http://")) && !host_is_local(url_host_of(origin));
}

/**
 * Return what there is to say about the encryption of the site of an offer.
 * @param o (const LoginOffer*)
 * @return (Str) empty when it is as it should be
 */
static Str remark(const LoginOffer* o) {
    return bare(o)   ? S("This page is not encrypted: others can read it.")
           : o->from ? S("Until now it was saved for the site without encryption.")
                     : S("");
}

/**
 * Return the label of the button that says yes to an offer.
 * @param o (const LoginOffer*)
 * @return (const char*)
 */
static const char* yes_label(const LoginOffer* o) {
    return o->from ? "Move" : o->known ? "Update" : buttons[LC_SAVE];
}

/**
 * Place the question at the top right of the page, below the find bar.
 * @param w (Win*)
 * @param c (LoginCard*)
 * @param o (const LoginOffer*)
 * @return (void)
 */
static void layout_save(Win* w, LoginCard* c, const LoginOffer* o) {
    const Rect page = w->g.page, find = w->g.find;
    const f32 bw  = MIN(SAVE_W, page.w - 16),
              h   = SAVE_HEAD + 2 * SAVE_ROW + (remark(o).n ? 24 : 0) + 62;
    const f32 top = rect_empty(find) ? page.y + 12 : find.y + find.h + 8;
    c->box        = (Rect){roundf(page.x + page.w - bw - 16), roundf(top), bw, h};
    c->box.x      = MAX(c->box.x, page.x + 8);
    f32 x = c->box.x + c->box.w - SAVE_PAD, y = c->box.y + h - SAVE_PAD - BTN_H;
    for (int i = LC_SAVE; i <= LC_NEVER; i++) {
        if (i == LC_NEVER && o->known)
            break;
        const char* label = i == LC_SAVE ? yes_label(o) : buttons[i];
        const f32 wide    = roundf(ui_text_w(str_c(label), T_TAB_ON)) + 24;
        x -= wide;
        c->item[i] = (Rect){i == LC_NEVER ? c->box.x + SAVE_PAD : x, y, wide, BTN_H};
        x -= 8;
    }
    if (o->who && vault_for(str_c(o->sent.origin), NULL, 0) > 1)
        c->item[LC_WHO] =
            (Rect){c->box.x + SAVE_PAD, c->box.y + SAVE_HEAD, c->box.w - 2 * SAVE_PAD, SAVE_ROW};
}

/**
 * Place the card that is open.
 * @param w (Win*)
 * @return (void)
 */
void login_layout(Win* w) {
    LoginCard* c        = w->login;
    const LoginOffer* o = login_offer(w);
    const Tab* t        = win_tab(w);
    if (!c)
        return;
    c->box = (Rect){0};
    memset(c->item, 0, sizeof c->item);
    if (!t || t->id != c->tab)
        return;
    if (c->mode == LOGIN_PICK)
        layout_pick(w, c);
    else if (c->mode == LOGIN_SAVE && o)
        layout_save(w, c, o);
    else
        fill_layout(w, c);
}

/**
 * Return the part of the window that the card draws on, its shadow included.
 * @param w (const Win*)
 * @return (Rect) empty when there is none
 */
Rect login_drawn(const Win* w) {
    return !w->login || rect_empty(w->login->box) ? (Rect){0} : grow(w->login->box, 28);
}

/**
 * Return where a control of the card is.
 * @param w (const Win*)
 * @param i (int) a LoginControl, LC_NONE for the card itself
 * @return (Rect) empty when it is not there
 */
Rect login_rect(const Win* w, int i) {
    return !w->login || i < 0 || i >= LC__N ? (Rect){0} : i ? w->login->item[i] : w->login->box;
}

/**
 * Return what is at a point of the card.
 * @param w (const Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when the card is not there
 */
HitId login_hit(const Win* w, f32 x, f32 y) {
    if (!w->login || !in(w->login->box, x, y))
        return (HitId){0, 0};
    for (int i = LC_ROW; i < LC__N; i++)
        if (in(w->login->item[i], x, y))
            return (HitId){H_LOGIN, i};
    return (HitId){H_LOGIN, LC_NONE};
}

/**
 * Return whom a passkey is for.
 * @param id (const u8[32])
 * @return (Str)
 */
static Str passkey_user(const u8 id[32]) {
    const Str s = str_n((const char*)id, 32);
    for (size_t i = 0; i < passkeys_count(); i++) {
        const Passkey* k = passkey_at(i);
        if (str_eq(k->id, s))
            return str_c(*k->name ? k->name : *k->shown ? k->shown : "No name");
    }
    return S("No name");
}

/**
 * Return what the row below the passkeys is called.
 * @param c (const LoginCard*)
 * @return (Str)
 */
static Str other_key(const LoginCard* c) {
    return c->others ? S("Other Passkeys\xE2\x80\xA6") : S("Use a Security Key\xE2\x80\xA6");
}

/**
 * Return the name of an account as it is shown.
 * @param user (const char*)
 * @return (Str)
 */
static Str name_shown(const char* user) { return *user ? str_c(user) : S("No name"); }

/**
 * Tell whether an account was saved at the origin of the field, and not where that site had no
 * encryption.
 * @param l (const Login*)
 * @param c (const LoginCard*)
 * @return (bool)
 */
static bool same_origin(const Login* l, const LoginCard* c) {
    return !strcmp(l->origin, c->spot.origin);
}

/**
 * Return the name that an offer is about.
 * @param o (const LoginOffer*)
 * @return (Str)
 */
static Str offered(const LoginOffer* o) {
    const Login* l = o->who ? vault_find(o->who) : NULL;
    return l ? name_shown(l->user) : o->sent.user.n ? o->sent.user : S("No name");
}

/**
 * Append who has sent a code, and over which phone.
 * @param t (const PhoneItem*)
 * @param out (Buf*)
 * @return (void)
 */
static void sent_by(const PhoneItem* t, Buf* out) {
    if (*t->from)
        buf_printf(out, "%s, ", t->from);
    phones_put_name(t->phone, out);
}

/**
 * Append what assistive technology calls the row with a code that a phone has sent.
 * @param c (const LoginCard*)
 * @param out (Buf*)
 * @return (void)
 */
static void code_name(const LoginCard* c, Buf* out) {
    const PhoneItem* t = phones_item_by(c->phone);
    buf_puts(out, tr_text(S("Fill the code from ")));
    if (t)
        sent_by(t, out);
}

/**
 * Append the question whether to keep a password.
 * @param o (const LoginOffer*)
 * @param out (Buf*)
 * @return (void)
 */
static void offer_name(const LoginOffer* o, Buf* out) {
    buf_puts(out, o->from    ? tr_text(S("Move the password of "))
                  : o->known ? tr_text(S("Update the password of "))
                             : tr_text(S("Save the password of ")));
    buf_puts(out, offered(o));
    buf_puts(out, o->from ? tr_text(S(" to the encrypted site of ")) : tr_text(S(" for ")));
    vault_origin_shown(str_c(o->sent.origin), out);
    buf_putc(out, '?');
}

/**
 * Append what assistive technology calls a control of the card, or all that the card says.
 * @param w (const Win*)
 * @param i (int) a LoginControl
 * @param out (Buf*)
 * @return (void)
 */
void login_name(const Win* w, int i, Buf* out) {
    const LoginCard* c  = w->login;
    const LoginOffer* o = login_offer(w);
    if (!c)
        return;
    if (c->mode >= LOGIN_FILL || i == LC_PHONE) {
        if (i == LC_PHONE)
            code_name(c, out);
        else
            fill_name(w, i, out);
        return;
    }
    if (i >= LC_ROW && i < LC_ROW + c->n) {
        const Login* l = vault_find(c->ids[i - LC_ROW]);
        buf_puts(out, c->spot.code ? tr_text(S("Fill one-time code of "))
                                   : tr_text(S("Fill password of ")));
        buf_puts(out, l ? name_shown(l->user) : S(""));
        if (l && !same_origin(l, c))
            buf_puts(out, tr_text(S(", saved without encryption")));
    } else if (i >= LC_PASSKEY && i < LC_PASSKEY + c->nkeys) {
        buf_puts(out, tr_text(S("Sign in with the passkey of ")));
        buf_puts(out, passkey_user(c->keys[i - LC_PASSKEY]));
    } else if (i == LC_OTHER_KEY)
        buf_puts(out, other_key(c));
    else if (i == LC_MADE)
        buf_puts(out, tr_text(S("Use a strong password")));
    else if (i == LC_MORE)
        buf_puts(out, tr_text(S("Manage passwords")));
    else if (o && i == LC_WHO) {
        buf_puts(out, tr_text(S("Account: ")));
        buf_puts(out, offered(o));
    } else if (o && i == LC_NONE)
        offer_name(o, out);
    else if (o && i < LC__N && buttons[i])
        buf_puts(out, str_c(i == LC_SAVE ? yes_label(o) : buttons[i]));
}

/**
 * Draw the ground of a row, and return the color of its text.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int) a LoginControl
 * @param second (Color*) of the text that says less
 * @return (Color)
 */
static Color ground(Win* w, Canvas* c, const Theme* t, int i, Color* second) {
    const Rect r = w->login->item[i];
    *second      = t->dim;
    if (w->login->sel == i) {
        ui_rrect(c, r, 7, t->fill);
        *second = t->on_dim;
        return t->on_accent;
    }
    paint_hot(w, c, t, r, 7, H_LOGIN, i);
    return t->text;
}

/**
 * Draw the passkeys, and the way to those on security keys.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_keys(Win* w, Canvas* c, const Theme* t) {
    const LoginCard* k = w->login;
    for (int i = LC_PASSKEY; i <= LC_OTHER_KEY; i++) {
        const Rect r = k->item[i];
        Color dim;
        if (rect_empty(r))
            continue;
        const bool other = i == LC_OTHER_KEY;
        const Color ink  = ground(w, c, t, i, &dim);
        if (!other)
            ui_icon(c, IC_KEY, r.x + 18, r.y + r.h / 2, 16, k->sel == i ? ink : t->link);
        const f32 wide = other ? 0 : ui_text_w(S("Passkey"), T_SMALL) + 12;
        ui_text(c, (Rect){r.x + 36, r.y, r.w - 44 - wide, r.h},
                other ? other_key(k) : passkey_user(k->keys[i - LC_PASSKEY]), T_BODY, ink, TX_FADE);
        if (!other)
            ui_text(c, (Rect){r.x, r.y, r.w - 10, r.h}, S("Passkey"), T_SMALL, dim, TX_RIGHT);
    }
}

/**
 * Draw the code that a phone has sent, with who sent it.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_phone(Win* w, Canvas* c, const Theme* t) {
    const PhoneItem* sent = phones_item_by(w->login->phone);
    const Rect r          = w->login->item[LC_PHONE];
    Color dim;
    Buf b = {0};
    if (!sent || rect_empty(r))
        return;
    const Color ink = ground(w, c, t, LC_PHONE, &dim);
    ui_icon(c, IC_KEY, r.x + 18, r.y + r.h / 2, 16, w->login->sel == LC_PHONE ? ink : t->link);
    const Rect line = {r.x + 36, r.y + 6, r.w - 44, 18};
    ui_text(c, line, str_c(sent->code), T_TAB_ON, ink, TX_FADE);
    sent_by(sent, &b);
    ui_text(c, (Rect){line.x, line.y + 18, line.w, 17}, buf_str(&b), T_SMALL, dim, TX_FADE);
    buf_free(&b);
}

/**
 * Draw the accounts, and the password that was made.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_pick(Win* w, Canvas* c, const Theme* t) {
    const LoginCard* k = w->login;
    const Rect box     = k->box;
    Color dim;
    Buf b = {0};
    buf_puts(&b, k->spot.code            ? tr_text(S("One-time codes for "))
                 : k->n || k->spot.fresh ? tr_text(S("Passwords for "))
                                         : tr_text(S("Passkeys for ")));
    vault_origin_shown(str_c(k->spot.origin), &b);
    ui_text(c, (Rect){box.x + PAD + 10, box.y + 3, box.w - 2 * PAD - 20, HEAD_H - 3}, buf_str(&b),
            T_SMALL, t->dim, TX_FADE);
    buf_free(&b);
    paint_keys(w, c, t);
    paint_phone(w, c, t);
    if (k->spot.fresh && !k->phone) {
        const Rect r    = k->item[LC_MADE];
        const Color ink = ground(w, c, t, LC_MADE, &dim);
        ui_icon(c, IC_KEY, r.x + 18, r.y + r.h / 2, 16, k->sel == LC_MADE ? ink : t->link);
        const Rect line = {r.x + 36, r.y + 6, r.w - 44, 18};
        ui_text(c, line, S("Use a Strong Password"), T_TAB_ON, ink, TX_FADE);
        ui_text(c, (Rect){line.x, line.y + 18, line.w, 17}, str_c(k->made), T_MADE, dim, TX_FADE);
    }
    for (int i = 0; i < k->rows; i++) {
        const Rect r    = k->item[LC_ROW + i];
        const Login* l  = vault_find(k->ids[i]);
        const Color ink = ground(w, c, t, LC_ROW + i, &dim);
        ui_icon(c, IC_PERSON, r.x + 18, r.y + r.h / 2, 16, dim);
        if (!l)
            continue;
        const f32 tag = same_origin(l, k) ? 0 : ui_text_w(S(HTTP_TAG), T_SMALL) + 12;
        ui_text(c, (Rect){r.x + 36, r.y, r.w - 44 - tag, r.h}, name_shown(l->user), T_BODY,
                *l->user ? ink : dim, TX_FADE);
        if (tag > 0)
            ui_text(c, (Rect){r.x + 36, r.y, r.w - 46, r.h}, S(HTTP_TAG), T_SMALL, dim, TX_RIGHT);
    }
    const Rect r     = k->item[LC_MORE];
    const Paint line = paint_color(t->card_edge);
    canvas_fill_rect(c, (Rect){box.x + 1, snap(r.y - 3, w->dpr), box.w - 2, 1 / w->dpr}, &line);
    const Color ink = ground(w, c, t, LC_MORE, &dim);
    ui_text(c, (Rect){r.x + 10, r.y, r.w - 20, r.h}, S("Manage Passwords…"), T_TAB, ink, TX_FADE);
    if (k->more + k->n > k->rows) {
        char more[64];
        snprintf(more, sizeof more, tr("%d more"), k->more + k->n - k->rows);
        ui_text(c, (Rect){r.x + 10, r.y, r.w - 20, r.h}, str_c(more), T_SMALL, dim, TX_RIGHT);
    }
}

/**
 * Draw a line with a small heading and what it is about.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param label (Str)
 * @param s (Str)
 * @return (void)
 */
static void paint_line(Canvas* c, const Theme* t, Rect r, Str label, Str s) {
    ui_text(c, (Rect){r.x + 10, r.y, 70, r.h}, label, T_SMALL, t->dim, TX_FADE);
    ui_text(c, (Rect){r.x + 80, r.y, r.w - 106, r.h}, s, T_BODY, t->text, TX_FADE);
}

/**
 * Draw the question whether to keep a password.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param o (const LoginOffer*)
 * @return (void)
 */
static void paint_save(Win* w, Canvas* c, const Theme* t, const LoginOffer* o) {
    const LoginCard* k = w->login;
    const Rect box     = k->box;
    const f32 x = box.x + SAVE_PAD, room = box.w - 2 * SAVE_PAD;
    Buf b = {0};
    vault_origin_shown(str_c(o->sent.origin), &b);
    ui_icon(c, IC_KEY, x + 10, box.y + 31, 20, t->link);
    ui_text(c, (Rect){x + 32, box.y + 13, room - 32, 18},
            o->from    ? S("Move this password to https?")
            : o->known ? S("Update this password?")
                       : S("Save this password?"),
            T_BOLD, t->text, TX_FADE);
    ui_text(c, (Rect){x + 32, box.y + 32, room - 32, 16}, buf_str(&b), T_SMALL, t->dim, TX_FADE);
    buf_free(&b);
    const Rect who = {x, box.y + SAVE_HEAD, room, SAVE_ROW};
    paint_quiet(c, t, (Rect){x, who.y, room, 2 * SAVE_ROW}, 1 / w->dpr);
    if (!rect_empty(k->item[LC_WHO])) {
        paint_hot(w, c, t, who, 7, H_LOGIN, LC_WHO);
        ui_icon(c, IC_DOWN, who.x + who.w - 14, who.y + who.h / 2, 12, t->dim);
    }
    paint_line(c, t, who, S("Name"), offered(o));
    paint_line(c, t, (Rect){x, who.y + SAVE_ROW, room, SAVE_ROW}, S("Password"), S(DOTS));
    if (remark(o).n)
        ui_text(c, (Rect){x, who.y + 2 * SAVE_ROW + 6, room, 18}, remark(o), T_SMALL,
                o->from ? t->dim : t->bad, TX_FADE);
    for (int i = LC_SAVE; i <= LC_NEVER; i++) {
        const Rect r = k->item[i];
        if (rect_empty(r))
            continue;
        const bool main = i == LC_SAVE;
        if (main)
            ui_rrect(c, r, 7, t->fill);
        else
            paint_quiet(c, t, r, 1 / w->dpr);
        paint_hot(w, c, t, r, 7, H_LOGIN, i);
        ui_text(c, r, str_c(main ? yes_label(o) : buttons[i]), T_TAB_ON,
                main ? t->on_accent : t->text, TX_CENTER);
    }
}

/**
 * Draw the card that is open.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void login_paint(Win* w, Canvas* c, const Theme* t) {
    const LoginCard* k  = w->login;
    const LoginOffer* o = login_offer(w);
    if (!k || rect_empty(k->box))
        return;
    paint_card(c, t, k->box, 12, 1 / w->dpr);
    if (k->mode >= LOGIN_FILL)
        fill_paint(w, c, t);
    else if (k->mode == LOGIN_PICK)
        paint_pick(w, c, t);
    else if (o)
        paint_save(w, c, t, o);
}
