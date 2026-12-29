#include "far.h"
#include "input.h"
#include <openssl/crypto.h>

/**
 * Free bytes that nobody is to find in memory again.
 * @param b (Buf*)
 * @return (void)
 */
static void wipe(Buf* b) {
    if (b->n)
        OPENSSL_cleanse(b->p, b->n);
    buf_free(b);
}

/**
 * Append strings, each with its length before it.
 * @param s (const Str*)
 * @param n (int)
 * @param out (Buf*)
 * @return (void)
 */
static void put_all(const Str* s, int n, Buf* out) {
    for (int i = 0; i < n; i++) {
        const u32 len = (u32)s[i].n;
        buf_put(out, &len, sizeof len);
        buf_puts(out, s[i]);
    }
}

/**
 * Read strings as put_all has them; those that are missing are empty.
 * @param from (Str)
 * @param out (Str*) pointing into from
 * @param n (int)
 * @return (void)
 */
static void get_all(Str from, Str* out, int n) {
    for (int i = 0; i < n; i++) {
        u32 len = 0;
        if (from.n >= sizeof len)
            memcpy(&len, from.p, sizeof len);
        from   = str_sub(from, sizeof len, from.n);
        out[i] = str_sub(from, 0, len);
        from   = str_sub(from, out[i].n, from.n);
    }
}

/**
 * Call a function of the page that gives a struct.
 * @param p (Page*)
 * @param what (FarCall)
 * @param into (void*)
 * @param n (size_t)
 * @param flags (const size_t*) places of the bools in it
 * @param nflags (int)
 * @return (bool) false: it gives none
 */
static bool get_struct(Page* p, FarCall what, void* into, size_t n, const size_t* flags,
                       int nflags) {
    Buf b         = {0};
    FmResult r    = {0};
    const bool ok = far_call(p, (FmCall){.what = what}, &r, &b, 0) && r.a && b.n == n;
    for (int i = 0; ok && i < nflags; i++)
        b.p[flags[i]] = b.p[flags[i]] != 0;
    if (ok)
        memcpy(into, b.p, n);
    buf_free(&b);
    return ok;
}

/**
 * Tell whether a rectangle that a page has given is one.
 * @param r (Rect)
 * @return (bool)
 */
static bool is_rect(Rect r) {
    return isfinite(r.x) && isfinite(r.y) && isfinite(r.w) && isfinite(r.h);
}

/**
 * page_login_at of a page that is far.
 * @param p (Page*)
 * @param out (LoginSpot*)
 * @return (bool)
 */
bool far_login_at(Page* p, LoginSpot* out) {
    static const size_t flags[] = {offsetof(LoginSpot, fresh), offsetof(LoginSpot, barred),
                                   offsetof(LoginSpot, code), offsetof(LoginSpot, foreign)};
    LoginSpot s;
    Page* at        = far_typing(p);
    const bool away = at != p;
    Browser* b      = p->b;
    engine_enter(b);
    bool ok = at->far->state.writes &&
              get_struct(at, FAR_LOGIN_AT, &s, sizeof s, flags, ARRAY_LEN(flags)) && is_rect(s.r);
    if (ok) {
        s.origin[sizeof s.origin - 1] = s.rules[sizeof s.rules - 1] = s.name[sizeof s.name - 1] = 0;
        ok = at->far && far_speaks_for(at->far->pr, str_c(s.origin)) && utf8_valid(str_c(s.name)) &&
             (!away || s.code) && far_place_seen(at->far, &s.r);
    }
    if (ok) {
        s.barred |= away;
        s.foreign |= away;
        *out = s;
    }
    engine_leave(b);
    return ok;
}

/**
 * page_fill_at of a page that is far.
 * @param p (Page*)
 * @param out (FillSpot*)
 * @return (bool)
 */
bool far_fill_at(Page* p, FillSpot* out) {
    static const size_t flags[] = {offsetof(FillSpot, card), offsetof(FillSpot, barred),
                                   offsetof(FillSpot, foreign)};
    FillSpot s;
    Page* at        = far_typing(p);
    const bool away = at != p;
    Browser* b      = p->b;
    engine_enter(b);
    bool ok = at->far->state.writes &&
              get_struct(at, FAR_FILL_AT, &s, sizeof s, flags, ARRAY_LEN(flags)) && is_rect(s.r);
    if (ok) {
        s.origin[sizeof s.origin - 1] = s.typed[sizeof s.typed - 1] = 0;
        ok = at->far && (u32)s.kind < FILL__N && far_speaks_for(at->far->pr, str_c(s.origin)) &&
             utf8_valid(str_c(s.typed)) && far_place_seen(at->far, &s.r);
    }
    if (ok) {
        if (away)
            fill_judge(at->v, &s);
        *out = s;
    }
    engine_leave(b);
    return ok;
}

/**
 * Tell whether secrets for a field may be sent to the process of the page of a tab: the keys are
 * there and not in a frame elsewhere, and the field is of a site of that process.
 * @param p (Page*) of the tab
 * @param s (const LoginSpot*)
 * @return (bool)
 */
static bool own_field(Page* p, const LoginSpot* s) {
    return far_typing(p) == p && memchr(s->origin, 0, sizeof s->origin) &&
           far_speaks_for(p->far->pr, str_c(s->origin));
}

/**
 * page_login_fill of a page that is far.
 * @param p (Page*)
 * @param s (const LoginSpot*)
 * @param user (Str)
 * @param pass (Str)
 * @param fresh (bool)
 * @return (LoginFilled)
 */
LoginFilled far_login_fill(Page* p, const LoginSpot* s, Str user, Str pass, bool fresh) {
    Buf b      = {0};
    FmResult r = {0};
    if (!own_field(p, s))
        return FILLED_NOTHING;
    put_all((const Str[]){str_n((const char*)s, sizeof *s), user, pass}, 3, &b);
    far_call(p, (FmCall){.what = FAR_LOGIN_FILL, .a = fresh, .text = buf_str(&b)}, &r, NULL, 0);
    wipe(&b);
    return r.a <= FILLED_TOO_LONG ? (LoginFilled)r.a : FILLED_NOTHING;
}

/**
 * page_code_fill of a page that is far.
 * @param p (Page*)
 * @param s (const LoginSpot*)
 * @param code (Str)
 * @return (LoginFilled)
 */
LoginFilled far_code_fill(Page* p, const LoginSpot* s, Str code) {
    Buf b      = {0};
    FmResult r = {0};
    if (!own_field(p, s))
        return FILLED_NOTHING;
    put_all((const Str[]){str_n((const char*)s, sizeof *s), code}, 2, &b);
    far_call(p, (FmCall){.what = FAR_CODE_FILL, .text = buf_str(&b)}, &r, NULL, 0);
    wipe(&b);
    return r.a <= FILLED_TOO_LONG ? (LoginFilled)r.a : FILLED_NOTHING;
}

/**
 * page_code_paste of a page that is far.
 * @param p (Page*)
 * @param s (const LoginSpot*)
 * @param code (Str)
 * @param whole (Str)
 * @return (bool)
 */
bool far_code_paste(Page* p, const LoginSpot* s, Str code, Str whole) {
    Buf b      = {0};
    FmResult r = {0};
    p          = far_typing(p);
    if (!memchr(s->origin, 0, sizeof s->origin) || !far_speaks_for(p->far->pr, str_c(s->origin)))
        return false;
    put_all((const Str[]){str_n((const char*)s, sizeof *s), code, whole}, 3, &b);
    const bool answered =
        far_call(p, (FmCall){.what = FAR_CODE_PASTE, .text = buf_str(&b)}, &r, NULL, 0);
    wipe(&b);
    return !answered || r.a;
}

/**
 * page_fill of a page that is far.
 * @param p (Page*)
 * @param s (const FillSpot*)
 * @param values (const Str[FILL__N])
 * @return (int)
 */
int far_fill(Page* p, const FillSpot* s, const Str values[FILL__N]) {
    Buf b      = {0};
    FmResult r = {0};
    p          = far_typing(p);
    if (s->barred || !memchr(s->origin, 0, sizeof s->origin) ||
        !far_speaks_for(p->far->pr, str_c(s->origin)))
        return 0;
    put_all(&(Str){(const char*)s, sizeof *s}, 1, &b);
    for (int i = 0; i < FILL__N; i++)
        put_all(s->foreign && i < FILL_CARD_NUMBER ? &(Str){0} : &values[i], 1, &b);
    far_call(p, (FmCall){.what = FAR_FILL, .text = buf_str(&b)}, &r, NULL, 0);
    wipe(&b);
    return (int)MIN(r.a, 1000);
}

/**
 * page_login_result of a page that is far.
 * @param p (Page*)
 * @param s (const LoginSent*)
 * @return (LoginResult)
 */
LoginResult far_login_result(Page* p, const LoginSent* s) {
    Buf b      = {0};
    FmResult r = {0};
    put_all((const Str[]){str_n((const char*)s, sizeof *s), s->user, s->pass}, 3, &b);
    far_call(p, (FmCall){.what = FAR_LOGIN_RESULT, .text = buf_str(&b)}, &r, NULL, 0);
    wipe(&b);
    return r.a <= LOGIN_GONE ? (LoginResult)r.a : LOGIN_WAITING;
}

/**
 * Do for the browser what a function above asks for.
 * @param p (Page*)
 * @param q (const FmCall*)
 * @param bytes (Str)
 * @param out (Buf*)
 * @return (u32)
 */
u32 far_fields_called(Page* p, const FmCall* q, Str bytes, Buf* out) {
    Str part[1 + FILL__N];
    if (q->what == FAR_LOGIN_AT) {
        LoginSpot s   = {0};
        const bool is = page_login_at(p, &s);
        buf_put(out, &s, sizeof s);
        return is;
    }
    if (q->what == FAR_FILL_AT) {
        FillSpot s    = {0};
        const bool is = page_fill_at(p, &s);
        buf_put(out, &s, sizeof s);
        return is;
    }
    if (q->what == FAR_LOGIN_SEEK)
        return page_login_seek(p);
    get_all(bytes, part, ARRAY_LEN(part));
    if (q->what <= FAR_CODE_PASTE && part[0].n == sizeof(LoginSpot)) {
        LoginSpot s;
        memcpy(&s, part[0].p, sizeof s);
        if (q->what == FAR_CODE_PASTE)
            return page_code_paste(p, &s, part[1], part[2]);
        return q->what == FAR_CODE_FILL ? page_code_fill(p, &s, part[1])
                                        : page_login_fill(p, &s, part[1], part[2], q->a);
    }
    if (q->what == FAR_LOGIN_RESULT && part[0].n == sizeof(LoginSent)) {
        LoginSent s;
        memcpy(&s, part[0].p, sizeof s);
        s.user = part[1];
        s.pass = part[2];
        return page_login_result(p, &s);
    }
    if (q->what == FAR_FILL && part[0].n == sizeof(FillSpot)) {
        FillSpot s;
        memcpy(&s, part[0].p, sizeof s);
        return (u32)page_fill(p, &s, part + 1);
    }
    return 0;
}

/**
 * PageHost.login_sent in a renderer.
 * @param ud (void*)
 * @param s (const LoginSent*)
 * @return (void)
 */
void far_login_sent(void* ud, const LoginSent* s) {
    Buf b = {0};
    put_all((const Str[]){str_n((const char*)&s->doc, sizeof s->doc),
                          str_n((const char*)&s->sends, sizeof s->sends), s->user, s->pass},
            4, &b);
    far_child_tell(ud, FAR_LOGIN_SENT, s->fresh | (u32)s->entered << 1, str_c(s->origin),
                   buf_str(&b));
    wipe(&b);
}

/**
 * PageHost.fill_sent in a renderer.
 * @param ud (void*)
 * @param s (const FillSent*)
 * @return (void)
 */
void far_fill_sent(void* ud, const FillSent* s) {
    Buf b = {0};
    put_all(s->values, FILL__N, &b);
    far_child_tell(ud, FAR_FILL_SENT, s->card, str_c(s->origin), buf_str(&b));
    wipe(&b);
}

/**
 * Tell the host what a page has sent of a form, if that is of a site in its process.
 * @param f (Far*)
 * @param m (const FmAsk*) whose block is in the `now` of the process
 * @return (void)
 */
void far_fields_sent(Far* f, const FmAsk* m) {
    enum { SIDE_MAX = 4096 };

    PageHost* h = far_host(f);
    Str part[FILL__N];
    get_all(buf_str(&f->pr->now), part, ARRAY_LEN(part));
    if (f->p->parent || m->a.n >= LOGIN_ORIGIN || !far_speaks_for(f->pr, m->a) || !far_acted(f))
        return;
    const bool login = m->what == FAR_LOGIN_SENT;
    for (int i = login ? 2 : 0; i < (login ? 4 : FILL__N); i++)
        if (part[i].n > SIDE_MAX || !utf8_valid(part[i]))
            return;
    if (login && h->login_sent && part[0].n == sizeof(u32) && part[1].n == sizeof(u32)) {
        LoginSent s = {
            .user = part[2], .pass = part[3], .fresh = m->n & 1, .entered = m->n >> 1 & 1};
        memcpy(&s.doc, part[0].p, sizeof s.doc);
        memcpy(&s.sends, part[1].p, sizeof s.sends);
        memcpy(s.origin, m->a.p, m->a.n);
        h->login_sent(h->ud, &s);
    } else if (!login && h->fill_sent) {
        FillSent s = {.card = m->n & 1};
        memcpy(s.values, part, sizeof s.values);
        memcpy(s.origin, m->a.p, m->a.n);
        h->fill_sent(h->ud, &s);
    }
}
