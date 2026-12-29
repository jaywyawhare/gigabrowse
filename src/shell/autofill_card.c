#include "autofill.h"
#include "kit.h"
#include "mirror.h"
#include <stdio.h>

#define PAD 6.f
#define HEAD_H 28.f
#define ROW_H 48.f
#define FOOT_H 32.f
#define LIST_W 320.f
#define LIST_W_MOST 420.f
#define KEEP_W 332.f
#define KEEP_PAD 16.f
#define KEEP_HEAD 48.f
#define KEEP_ROW 26.f
#define KEEP_NOTE 24.f
#define BTN_H 28.f

/**
 * Return the question whether to keep something, in English.
 * @param card (bool) not an address
 * @param known (bool) an older one is here
 * @return (const char*)
 */
const char* keep_question(bool card, bool known) {
    if (card)
        return known ? "Update this card?" : "Save this card?";
    return known ? "Update this address?" : "Save this address?";
}

/**
 * Return the title of a button of the question.
 * @param o (const FillOffer*)
 * @param i (int) LC_SAVE or LC_LATER
 * @return (Str)
 */
static Str button_says(const FillOffer* o, int i) {
    return i == LC_LATER ? S("Not Now") : o->known ? S("Update") : S("Save");
}

/**
 * Write the lines that say what would be kept.
 * @param o (const FillOffer*)
 * @param out (Buf[3])
 * @return (int) how many
 */
static int lines(const FillOffer* o, Buf out[3]) {
    const Str* f = o->d.f;
    int n        = 0;
    if (o->card) {
        const Str d = f[SET_NUMBER];
        buf_printf(&out[n++], tr(STR_FMT " ending in " STR_FMT), STR_ARG(card_brand(d)),
                   STR_ARG(str_sub(d, d.n - 4, d.n)));
        buf_printf(&out[n++], tr("Expires " STR_FMT "/" STR_FMT), STR_ARG(f[SET_MONTH]),
                   STR_ARG(f[SET_YEAR]));
        if (f[SET_HOLDER].n)
            buf_puts(&out[n++], f[SET_HOLDER]);
        return n;
    }
    static const u8 parts[3][5] = {{SET_GIVEN, SET_FAMILY, SET_COMPANY, 0xFF},
                                   {SET_LINE1, SET_LINE2, 0xFF},
                                   {SET_ZIP, SET_CITY, SET_REGION, SET_COUNTRY, 0xFF}};
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 5 && parts[i][k] != 0xFF; k++)
            if (f[parts[i][k]].n) {
                buf_puts(&out[n], !out[n].n ? S("") : parts[i][k] == SET_LINE2 ? S(", ") : S(" "));
                if (parts[i][k] != SET_COUNTRY || !habits_country_name(f[SET_COUNTRY], &out[n]))
                    buf_puts(&out[n], f[parts[i][k]]);
            }
        n += out[n].n > 0;
    }
    return n;
}

/**
 * Place the list below its field, or above it when there is more room.
 * @param w (Win*)
 * @param c (LoginCard*)
 * @return (void)
 */
static void layout_list(Win* w, LoginCard* c) {
    const Rect page = w->g.page;
    const Rect at   = mirror_rect_in((Rect){0, 0, page.w, page.h}, c->fill.r);
    const f32 bw    = MIN(CLAMP(at.w, LIST_W, LIST_W_MOST), page.w - 12);
    const f32 top = page.y + at.y, low = top + at.h;
    if (at.y + at.h < 0 || at.y > page.h || at.x > page.w || at.x + at.w < 0)
        return;
    const f32 above = top - page.y - 10, below = page.y + page.h - low - 10;
    const f32 rest = HEAD_H + FOOT_H + PAD + 3;
    const bool up  = rest + (f32)c->n * ROW_H > below && above > below;
    const int n    = CLAMP((int)(((up ? above : below) - rest) / ROW_H), 1, c->n);
    const f32 h    = rest + (f32)n * ROW_H;
    c->box         = (Rect){roundf(CLAMP(page.x + at.x, page.x + 6, page.x + page.w - bw - 6)),
                            roundf(up ? top - h - 4 : low + 4), roundf(bw), h};
    const f32 x = c->box.x + PAD, rw = c->box.w - 2 * PAD;
    f32 y = c->box.y + HEAD_H;
    for (int i = 0; i < n; i++, y += ROW_H)
        c->item[LC_ROW + i] = (Rect){x, y, rw, ROW_H - 2};
    c->item[LC_MORE] = (Rect){x, y + 5, rw, FOOT_H - 2};
}

/**
 * Place the question at the top right of the page, below the find bar.
 * @param w (Win*)
 * @param c (LoginCard*)
 * @param o (const FillOffer*)
 * @return (void)
 */
static void layout_keep(Win* w, LoginCard* c, const FillOffer* o) {
    const Rect page = w->g.page, find = w->g.find;
    Buf b[3]    = {0};
    const int n = lines(o, b);
    for (int i = 0; i < 3; i++)
        secret_free(&b[i]);
    const f32 bw = MIN(KEEP_W, page.w - 16);
    const f32 h  = KEEP_HEAD + (f32)n * KEEP_ROW + 12 + (o->card ? KEEP_NOTE : 0) + 62;
    c->box       = (Rect){MAX(roundf(page.x + page.w - bw - 16), page.x + 8),
                          roundf(rect_empty(find) ? page.y + 12 : find.y + find.h + 8), bw, h};
    f32 x        = c->box.x + c->box.w - KEEP_PAD;
    for (int i = LC_SAVE; i <= LC_LATER; i++) {
        const f32 wide = roundf(ui_text_w(button_says(o, i), T_TAB_ON)) + 24;
        x -= wide;
        c->item[i] = (Rect){x, c->box.y + h - KEEP_PAD - BTN_H, wide, BTN_H};
        x -= 8;
    }
}

/**
 * Place the card that is open.
 * @param w (Win*)
 * @param c (LoginCard*)
 * @return (void)
 */
void fill_layout(Win* w, LoginCard* c) {
    const FillOffer* o = fill_offer(w);
    if (c->mode == LOGIN_FILL)
        layout_list(w, c);
    else if (c->mode == LOGIN_KEEP && o)
        layout_keep(w, c, o);
}

/**
 * Append what assistive technology calls a control of the card, or all that the card says.
 * @param w (const Win*)
 * @param i (int) a LoginControl
 * @param out (Buf*)
 * @return (void)
 */
void fill_name(const Win* w, int i, Buf* out) {
    const LoginCard* c = w->login;
    const FillOffer* o = c->mode == LOGIN_KEEP ? fill_offer(w) : NULL;
    if (i == LC_MORE)
        buf_puts(out, tr_text(S("Manage addresses and cards")));
    else if (i >= LC_ROW && i < LC_ROW + c->n) {
        const FillSet* s = fills_find((u32)c->ids[i - LC_ROW]);
        if (!s)
            return;
        buf_puts(out, tr_text(S("Fill ")));
        fill_title(s, out);
        buf_puts(out, S(", "));
        fill_detail(s, c->fill.kinds, FILL_NONE, out);
    } else if (o && (i == LC_SAVE || i == LC_LATER))
        buf_puts(out, button_says(o, i));
    else if (o && i == LC_NONE) {
        Buf b[3]    = {0};
        const int n = lines(o, b);
        buf_puts(out, tr_text(str_c(keep_question(o->card, o->known))));
        for (int k = 0; k < 3; k++) {
            if (k < n)
                buf_printf(out, " " STR_FMT ".", STR_ARG(buf_str(&b[k])));
            secret_free(&b[k]);
        }
        if (o->card)
            buf_puts(out, tr_text(S(" The security code is not saved.")));
    }
}

/**
 * Draw one address or card of the list.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int)
 * @return (void)
 */
static void paint_row(Win* w, Canvas* c, const Theme* t, int i) {
    const LoginCard* k = w->login;
    const Rect r       = k->item[LC_ROW + i];
    const FillSet* s   = fills_find((u32)k->ids[i]);
    if (!s || rect_empty(r))
        return;
    const bool on   = k->sel == LC_ROW + i;
    const Color ink = on ? t->on_accent : t->text, dim = on ? t->on_dim : t->dim;
    Buf title = {0}, detail = {0};
    if (on)
        ui_rrect(c, r, 7, t->fill);
    else
        paint_hot(w, c, t, r, 7, H_LOGIN, LC_ROW + i);
    fill_title(s, &title);
    fill_detail(s, k->fill.kinds, FILL_NONE, &detail);
    ui_icon(c, s->card ? IC_CARD : IC_PERSON, r.x + 18, r.y + r.h / 2, 16, dim);
    const f32 y = r.y + (detail.n ? 5 : (r.h - 18) / 2);
    ui_text(c, (Rect){r.x + 36, y, r.w - 44, 18}, buf_str(&title), T_BODY, ink, TX_FADE);
    ui_text(c, (Rect){r.x + 36, y + 18, r.w - 44, 17}, buf_str(&detail), T_SMALL, dim, TX_FADE);
    buf_free(&title);
    buf_free(&detail);
}

/**
 * Draw the list.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_list(Win* w, Canvas* c, const Theme* t) {
    const LoginCard* k = w->login;
    const Rect box = k->box, r = k->item[LC_MORE];
    Buf b = {0};
    buf_puts(&b, k->fill.card ? tr_text(S("Fill a card on ")) : tr_text(S("Fill an address on ")));
    vault_origin_shown(str_c(k->fill.origin), &b);
    ui_text(c, (Rect){box.x + PAD + 10, box.y + 3, box.w - 2 * PAD - 20, HEAD_H - 3}, buf_str(&b),
            T_SMALL, t->dim, TX_FADE);
    buf_free(&b);
    int shown = 0;
    for (int i = 0; i < k->n; i++) {
        paint_row(w, c, t, i);
        shown += !rect_empty(k->item[LC_ROW + i]);
    }
    const Paint line = paint_color(t->card_edge);
    canvas_fill_rect(c, (Rect){box.x + 1, snap(r.y - 3, w->dpr), box.w - 2, 1 / w->dpr}, &line);
    const bool on = k->sel == LC_MORE;
    if (on)
        ui_rrect(c, r, 7, t->fill);
    else
        paint_hot(w, c, t, r, 7, H_LOGIN, LC_MORE);
    const Rect in = {r.x + 10, r.y, r.w - 20, r.h};
    ui_text(c, in, S("Manage Addresses and Cards…"), T_TAB, on ? t->on_accent : t->text, TX_FADE);
    if (k->more + k->n > shown) {
        char more[64];
        snprintf(more, sizeof more, tr("%d more"), k->more + k->n - shown);
        ui_text(c, in, str_c(more), T_SMALL, on ? t->on_dim : t->dim, TX_RIGHT);
    }
}

/**
 * Draw the question whether to keep something.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param o (const FillOffer*)
 * @return (void)
 */
static void paint_keep(Win* w, Canvas* c, const Theme* t, const FillOffer* o) {
    const LoginCard* k = w->login;
    const Rect box     = k->box;
    const f32 x = box.x + KEEP_PAD, room = box.w - 2 * KEEP_PAD;
    Buf title = {0}, b[3] = {0};
    const int n = lines(o, b);
    buf_puts(&title, tr_text(str_c(keep_question(o->card, o->known))));
    ui_icon(c, o->card ? IC_CARD : IC_PERSON, x + 10, box.y + 25, 20, t->link);
    ui_text(c, (Rect){x + 32, box.y + 15, room - 32, 20}, buf_str(&title), T_BOLD, t->text,
            TX_FADE);
    buf_free(&title);
    const Rect what = {x, box.y + KEEP_HEAD, room, (f32)n * KEEP_ROW + 8};
    paint_quiet(c, t, what, 1 / w->dpr);
    for (int i = 0; i < 3; i++) {
        if (i < n)
            ui_text(c, (Rect){x + 10, what.y + 4 + (f32)i * KEEP_ROW, room - 20, KEEP_ROW},
                    buf_str(&b[i]), T_BODY, t->text, TX_FADE);
        secret_free(&b[i]);
    }
    if (o->card)
        ui_text(c, (Rect){x, what.y + what.h + 5, room, 18}, S("The security code is not saved."),
                T_SMALL, t->dim, TX_FADE);
    for (int i = LC_SAVE; i <= LC_LATER; i++) {
        const Rect r = k->item[i];
        if (i == LC_SAVE)
            ui_rrect(c, r, 7, t->fill);
        else
            paint_quiet(c, t, r, 1 / w->dpr);
        paint_hot(w, c, t, r, 7, H_LOGIN, i);
        ui_text(c, r, button_says(o, i), T_TAB_ON, i == LC_SAVE ? t->on_accent : t->text,
                TX_CENTER);
    }
}

/**
 * Draw the card that is open.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void fill_paint(Win* w, Canvas* c, const Theme* t) {
    const FillOffer* o = fill_offer(w);
    if (w->login->mode == LOGIN_FILL)
        paint_list(w, c, t);
    else if (o)
        paint_keep(w, c, t, o);
}
