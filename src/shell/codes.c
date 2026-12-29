#include "message.h"
#include "vault.h"
#include "window_priv.h"

/**
 * Tell that a code is not said to be for this field, and ask whether it is to go there.
 * @param w (Win*)
 * @param m (const MessageCode*)
 * @param s (const LoginSpot*)
 * @return (bool)
 */
static bool sure(Win* w, const MessageCode* m, const LoginSpot* s) {
    Buf head = {0}, msg = {0}, at = {0};
    vault_origin_shown(str_c(s->origin), &at);
    buf_printf(&head, tr("Give the code to %.*s?"), STR_ARG(buf_str(&at)));
    buf_putc(&head, 0);
    if (*m->host)
        buf_printf(&msg,
                   tr("The message says that this code is for %s. A page that asks for the code "
                      "of another site may be a fraud."),
                   m->host);
    else
        buf_puts(&msg,
                 tr_text(S("The message does not say what site this code is for, and the field is "
                           "in a frame of another site than the page.")));
    const bool yes = plat_dialog(w, DIALOG_CODE, head.p, buf_str(&msg), S(""), NULL, NULL) == 1;
    buf_free(&head);
    buf_free(&msg);
    buf_free(&at);
    return yes;
}

/**
 * Put the one-time code of the message on the clipboard into the field for one that has the focus.
 * @param w (Win*)
 * @param t (Tab*) the one with the input
 * @return (bool) false: there is no such field or no clear code, so paste all of it
 */
bool code_paste(Win* w, Tab* t) {
    bool writes, done = false;
    PG(writes = page_writes_code(t->page));
    if (!writes || t->reader || t->print)
        return false;
    const int id = t->id;
    Buf text     = {0};
    MessageCode m;
    LoginSpot s;
    if (plat_clip_read(&text) && message_code(buf_str(&text), &m) &&
        !str_eq(buf_str(&text), str_c(m.code))) {
        PG(done = page_login_at(t->page, &s) && s.code);
        if (done &&
            !((*m.host || !s.foreign) && message_code_for(&m, str_c(s.origin), str_c(t->url))) &&
            !sure(w, &m, &s)) {
            buf_free(&text);
            return true;
        }
        t = login_still(w, id);
        if (done && t)
            PG(done = page_code_paste(t->page, &s, str_c(m.code),
                                      s.foreign ? str_c(m.code) : buf_str(&text)));
    }
    buf_free(&text);
    return done;
}

/**
 * Put a code that the system typed at once into the row of fields for a character each.
 * @param t (Tab*) the one with the input
 * @param s (Str) what was typed
 * @return (bool) false: it is no code, or there is no such field
 */
bool code_typed(Tab* t, Str s) {
    bool done = false;
    LoginSpot at;
    if (s.n < 4 || s.n > 8)
        return false;
    for (size_t i = 0; i < s.n; i++)
        if (!ch_digit(s.p[i]) && !ch_alpha(s.p[i]))
            return false;
    PG(done = page_writes_code(t->page) && page_login_at(t->page, &at) && !at.barred &&
              page_code_paste(t->page, &at, s, S("")));
    return done;
}

/**
 * Offer the one link of a text that was pasted into the address field, before all else.
 * @param w (Win*)
 * @param text (Str)
 * @return (void)
 */
void link_offer(Win* w, Str text) {
    Str link;
    Buf url = {0};
    text    = str_trim(text);
    if (message_link(text, &link) && !str_eq(link, text) &&
        omni_classify(link, app.prof.set.engine, &url) == OMNI_URL) {
        omni_offer(&w->omni, SUG_URL, S(""), buf_str(&url), 0, OMNI_FIRST);
        w->omni.open = true;
        w->omni.sel  = 0;
        win_dirty(w, DIRTY_UI);
    }
    buf_free(&url);
}
