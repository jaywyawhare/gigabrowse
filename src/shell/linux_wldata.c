#include "linux_wayland.h"
#include "os.h"
#include "vault.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#define TEXT_MAX (64u << 20)
#define READ_MS 10000

typedef struct Offer {
    u32 id;
    bool text, plain, utf8, uris;
} Offer;

static struct {
    u32 device, primary_device, input;
    u32 source[2];
    Buf mine[2];
    bool picture;
    VEC(Offer) offers;
    u32 current[2], dragged, drag_serial;
    long drag_win;
    char* drag_text;
    bool drag_uris;
    f32 x, y;
    u32 typing_surface;
    bool on;
    Rect caret;
    char *mark, *commit;
    int mark_a, mark_b;
    u32 before, after;
    u32 lent;
    Buf lent_text;
    bool lent_done;
} data;

/**
 * Make the devices, once there is a seat.
 * @return (void)
 */
void wldata_start(void) {
    if (!g_wl.seat)
        return;
    if (g_wl.data && !data.device) {
        data.device = wire_make(WL_DATA_DEVICE, NULL);
        wire_send(g_wl.data, 1, "no", data.device, g_wl.seat);
    }
    if (g_wl.primary && !data.primary_device) {
        data.primary_device = wire_make(WL_PRIMARY_DEVICE, NULL);
        wire_send(g_wl.primary, 1, "no", data.primary_device, g_wl.seat);
    }
    if (g_wl.text_input && !data.input) {
        data.input = wire_make(WL_TEXT_INPUT, NULL);
        wire_send(g_wl.text_input, 1, "no", data.input, g_wl.seat);
    }
}

/**
 * Find an offer.
 * @param id (u32)
 * @return (Offer*) or NULL
 */
static Offer* offer_of(u32 id) {
    for (size_t i = 0; i < data.offers.n && id; i++)
        if (data.offers.p[i].id == id)
            return &data.offers.p[i];
    return NULL;
}

/**
 * Let go of an offer.
 * @param id (u32) or 0
 * @param primary (bool)
 * @return (void)
 */
static void drop_offer(u32 id, bool primary) {
    Offer* o = offer_of(id);
    if (!o)
        return;
    wire_send(id, primary ? 1 : 2, "");
    wire_forget(id);
    vec_remove(&data.offers, (size_t)(o - data.offers.p));
}

/**
 * Note a type in which an offer can be had.
 * @param o (Offer*)
 * @param mime (Str)
 * @return (void)
 */
static void offer_type(Offer* o, Str mime) {
    if (str_eq(mime, S("text/uri-list")))
        o->uris = true;
    else if (str_eq(mime, S("text/plain;charset=utf-8")))
        o->utf8 = true;
    else if (str_eq(mime, S("text/plain")))
        o->plain = true;
    else if (str_eq(mime, S("UTF8_STRING")))
        o->text = true;
}

/**
 * Return the best type of text of an offer.
 * @param o (const Offer*)
 * @return (const char*) NULL when it has none
 */
static const char* text_type(const Offer* o) {
    return o->utf8    ? "text/plain;charset=utf-8"
           : o->text  ? "UTF8_STRING"
           : o->plain ? "text/plain"
                      : NULL;
}

/**
 * Read an offer; the other program gets a second for each piece, and ten for all.
 * @param id (u32)
 * @param op (int) the request that asks for it
 * @param mime (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool receive(u32 id, int op, const char* mime, Buf* out) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC | O_NONBLOCK))
        return false;
    fcntl(fd[1], F_SETFL, 0);
    wire_send(id, op, "sh", mime, fd[1]);
    wire_flush();
    close(fd[1]);
    size_t from   = out->n;
    bool ok       = true;
    const f64 end = now_ms() + READ_MS;
    while (ok && out->n - from < TEXT_MAX) {
        struct pollfd f = {fd[0], POLLIN, 0};
        buf_reserve(out, 65536);
        ssize_t n = poll(&f, 1, 1000) > 0 ? read(fd[0], out->p + out->n, 65536) : -1;
        if (n < 0 && errno == EINTR)
            continue;
        ok = n >= 0 && now_ms() < end;
        if (n <= 0)
            break;
        out->n += (size_t)n;
    }
    close(fd[0]);
    return ok;
}

/**
 * Append the text of the clipboard or of the selection.
 * @param primary (bool)
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool wldata_read(bool primary, Buf* out) {
    if (data.source[primary]) {
        if (data.picture && !primary)
            return false;
        buf_puts(out, buf_str(&data.mine[primary]));
        return data.mine[primary].n > 0;
    }
    const Offer* o   = offer_of(data.current[primary]);
    const char* mime = o ? text_type(o) : NULL;
    size_t from      = out->n;
    if (!mime || !receive(o->id, primary ? 0 : 1, mime, out))
        return false;
    for (size_t i = from; i < out->n; i++)
        if (!out->p[i])
            out->p[i] = ' ';
    return out->n > from;
}

typedef struct Sending {
    int fd;
    size_t n;
    char* text;
} Sending;

/**
 * Write our text to another program, which may be slow or never read it all.
 * @param arg (void*) a Sending, freed here
 * @return (void*)
 */
static void* send_text(void* arg) {
    Sending* s = arg;
    fcntl(s->fd, F_SETFL, 0);
    for (size_t at = 0; at < s->n;) {
        ssize_t n = write(s->fd, s->text + at, s->n - at);
        if (n < 0 && errno != EINTR)
            break;
        at += n > 0 ? (size_t)n : 0;
    }
    close(s->fd);
    free(s->text);
    free(s);
    return NULL;
}

/**
 * Offer something to other programs.
 * @param primary (bool)
 * @param what (Str)
 * @param types (const char* const*) ends with NULL
 * @param secret (bool) programs that keep what was copied are to leave it out
 * @return (bool) false when it cannot be offered
 */
static bool offer(bool primary, Str what, const char* const* types, bool secret) {
    u32 manager = primary ? g_wl.primary : g_wl.data, old = data.source[primary];
    char* copy = str_dupz(what);
    secret_free(&data.mine[primary]);
    buf_puts(&data.mine[primary], str_n(copy, what.n));
    free(copy);
    if (!manager || !g_wl_serial)
        return false;
    u32 id = wire_make(primary ? WL_PRIMARY_SOURCE : WL_DATA_SOURCE, NULL);
    wire_send(manager, 0, "n", id);
    for (; *types; types++)
        wire_send(id, 0, "s", *types);
    if (secret)
        wire_send(id, 0, "s", SECRET_MARK);
    if (primary)
        wire_send(data.primary_device, 0, "ou", id, g_wl_serial);
    else
        wire_send(data.device, 1, "ou", id, g_wl_serial);
    if (old)
        wire_send(old, 1, "");
    data.source[primary] = id;
    return true;
}

/**
 * Offer a text to other programs.
 * @param primary (bool)
 * @param text (Str)
 * @param secret (bool) programs that keep what was copied are to leave it out
 * @return (void)
 */
void wldata_own(bool primary, Str text, bool secret) {
    static const char* const types[] = {
        "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", NULL};
    data.picture = primary && data.picture;
    offer(primary, text, types, secret);
}

/**
 * Offer a picture to other programs.
 * @param png (Str)
 * @param secret (bool)
 * @return (bool)
 */
bool wldata_own_picture(Str png, bool secret) {
    static const char* const types[] = {"image/png", NULL};
    data.picture                     = true;
    return offer(false, png, types, secret);
}

/**
 * Empty the clipboard if it holds our text.
 * @return (void)
 */
void wldata_disown(void) {
    if (data.source[0])
        wldata_own(false, S(""), false);
}

/**
 * Follow what becomes of our offers.
 * @param m (WireMsg*)
 * @param primary (bool)
 * @return (void)
 */
static void source_event(WireMsg* m, bool primary) {
    bool asked = m->op == (primary ? 0 : 1), over = m->op == (primary ? 1 : 2);
    if (!primary && m->object == data.lent) {
        if (m->op == 1) {
            Sending* s = xcalloc(1, sizeof *s);
            Str text   = buf_str(&data.lent_text);
            s->fd      = wire_take_fd();
            s->n       = text.n;
            s->text    = str_dupz(text);
            if (s->fd < 0 || !os_thread(send_text, s, 0)) {
                if (s->fd >= 0)
                    close(s->fd);
                free(s->text);
                free(s);
            }
        } else if (m->op == 2 || m->op == 4)
            data.lent_done = true;
        return;
    }
    if (asked) {
        Str text   = str_eq(wire_s(m), S(SECRET_MARK)) ? S("secret") : buf_str(&data.mine[primary]);
        Sending* s = xcalloc(1, sizeof *s);
        s->fd      = wire_take_fd();
        s->n       = text.n;
        s->text    = str_dupz(text);
        if (s->fd < 0 || !os_thread(send_text, s, 0)) {
            if (s->fd >= 0)
                close(s->fd);
            free(s->text);
            free(s);
        }
    } else if (over && data.source[primary] == m->object) {
        wire_send(m->object, 1, "");
        data.source[primary] = 0;
    }
}

/**
 * Tell the window where the drag is.
 * @param kind (InKind)
 * @return (void)
 */
static void tell_drag(InKind kind) {
    in_push((InEvent){.kind = kind,
                      .win  = data.drag_win,
                      .code = data.drag_uris,
                      .x    = data.x,
                      .y    = data.y,
                      .text = str_dupz(str_c(data.drag_text ? data.drag_text : ""))});
}

/**
 * Forget the drag that has ended.
 * @return (void)
 */
static void end_drag(void) {
    drop_offer(data.dragged, false);
    free(data.drag_text);
    data.drag_text = NULL;
    data.dragged   = 0;
    data.drag_win  = 0;
}

/**
 * Take a drag that enters one of our windows: files, addresses or text.
 * @param m (WireMsg*)
 * @return (void)
 */
static void enter_drag(WireMsg* m) {
    end_drag();
    u32 serial       = wire_u(m);
    const PWin* p    = wl_window(wire_u(m));
    data.x           = wire_f(m);
    data.y           = wire_f(m);
    data.dragged     = wire_u(m);
    data.drag_win    = p ? p->id : 0;
    const Offer* o   = offer_of(data.dragged);
    const char* mime = o ? o->uris ? "text/uri-list" : text_type(o) : NULL;
    if (!o)
        return;
    wire_send(o->id, 0, "us", serial, mime);
    if (g_wl.data_v >= 3)
        wire_send(o->id, 4, "uu", mime ? 1u : 0u, mime ? 1u : 0u);
    Buf b = {0};
    if (mime && receive(o->id, 1, mime, &b)) {
        buf_putc(&b, 0);
        data.drag_text = b.p;
        data.drag_uris = o->uris;
        tell_drag(IN_DRAG);
    } else
        buf_free(&b);
}

/**
 * Follow the clipboard and drags.
 * @param m (WireMsg*)
 * @return (void)
 */
static void device_event(WireMsg* m) {
    if (m->op == 0) {
        u32 id = wire_u(m);
        wire_adopt(id, WL_DATA_OFFER);
        vec_push(&data.offers, (Offer){.id = id});
    } else if (m->op == 1)
        enter_drag(m);
    else if (m->op == 2) {
        if (data.drag_win)
            tell_drag(IN_DRAG_END);
        end_drag();
    } else if (m->op == 3) {
        wire_u(m);
        data.x = wire_f(m);
        data.y = wire_f(m);
        if (data.drag_text)
            tell_drag(IN_DRAG);
    } else if (m->op == 4) {
        if (data.drag_text)
            tell_drag(IN_DROP);
        if (data.drag_text && g_wl.data_v >= 3)
            wire_send(data.dragged, 3, "");
        end_drag();
    } else if (m->op == 5) {
        drop_offer(data.current[0], false);
        data.current[0] = wire_u(m);
    }
}

/**
 * Switch the input method on for a field, or off, and tell it where the caret is.
 * @param p (PWin*)
 * @param r (Rect) window points; empty: there is nothing to type in
 * @param reset (bool) drop what is not final
 * @return (void)
 */
void wldata_caret(PWin* p, Rect r, bool reset) {
    const WlWin* q = p->on;
    if (!data.input || !q || q->surface != data.typing_surface)
        return;
    bool on = !rect_empty(r);
    if (on == data.on && !reset && !memcmp(&r, &data.caret, sizeof r))
        return;
    if (!on && !data.on)
        return;
    if (on != data.on || reset)
        wire_send(data.input, on ? 1 : 2, "");
    data.on    = on;
    data.caret = r;
    if (on) {
        wire_send(data.input, 5, "uu", 0u, 0u);
        wire_send(data.input, 6, "iiii", (i32)r.x, (i32)r.y, MAX(1, (i32)r.w), MAX(1, (i32)r.h));
    }
    wire_send(data.input, 7, "");
}

/**
 * Keep a text until the event that says that all of it is there.
 * @param to (char**)
 * @param s (Str)
 * @return (void)
 */
static void keep(char** to, Str s) {
    free(*to);
    *to = str_dupz(s);
}

/**
 * Hand on what the input method has made: deletions, final text, then text that is not final.
 * @return (void)
 */
static void composed(void) {
    const PWin* p = wl_window(data.typing_surface);
    long id       = p ? p->id : 0;
    for (u32 i = 0; i < MIN(data.before, 100u) + MIN(data.after, 100u); i++)
        in_push((InEvent){.kind   = IN_KEY,
                          .win    = id,
                          .script = true,
                          .down   = true,
                          .code   = i < data.before ? 51 : 117});
    if (data.commit)
        in_push((InEvent){.kind = IN_COMMIT, .win = id, .text = data.commit});
    in_push((InEvent){.kind   = IN_MARK,
                      .win    = id,
                      .text   = data.mark ? data.mark : str_dupz(S("")),
                      .code   = data.mark_a,
                      .clicks = data.mark_b});
    data.commit = data.mark = NULL;
    data.before = data.after = 0;
}

/**
 * Follow the input method.
 * @param m (WireMsg*)
 * @return (void)
 */
static void input_event(WireMsg* m) {
    if (m->op == 0) {
        data.typing_surface = wire_u(m);
        data.on             = false;
    } else if (m->op == 1) {
        if (data.on) {
            wire_send(data.input, 2, "");
            wire_send(data.input, 7, "");
        }
        data.typing_surface = 0;
        data.on             = false;
    } else if (m->op == 2) {
        keep(&data.mark, wire_s(m));
        data.mark_a = wire_i(m);
        data.mark_b = wire_i(m);
    } else if (m->op == 3)
        keep(&data.commit, wire_s(m));
    else if (m->op == 4) {
        data.before = wire_u(m);
        data.after  = wire_u(m);
    } else if (m->op == 5)
        composed();
}

/**
 * Handle an event of an object of this file.
 * @param m (WireMsg*)
 * @param kind (WlKind)
 * @return (void)
 */
void wldata_event(WireMsg* m, WlKind kind) {
    if (kind == WL_DATA_DEVICE)
        device_event(m);
    else if (kind == WL_PRIMARY_DEVICE) {
        u32 id = wire_u(m);
        if (m->op == 0) {
            wire_adopt(id, WL_PRIMARY_OFFER);
            vec_push(&data.offers, (Offer){.id = id});
        } else {
            drop_offer(data.current[1], true);
            data.current[1] = id;
        }
    } else if (kind == WL_DATA_OFFER || kind == WL_PRIMARY_OFFER) {
        Offer* o = offer_of(m->object);
        if (o && m->op == 0)
            offer_type(o, wire_s(m));
    } else if (kind == WL_DATA_SOURCE || kind == WL_PRIMARY_SOURCE)
        source_event(m, kind == WL_PRIMARY_SOURCE);
    else
        input_event(m);
}

/**
 * Offer a text to other programs as a drag that has left the window.
 * @param p (PWin*)
 * @param text (Str)
 * @param uris (bool) it is a list of addresses
 * @return (bool) false when the drag cannot start
 */
bool wldata_lend(PWin* p, Str text, bool uris) {
    static const char* const plain[] = {
        "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", NULL};
    static const char* const links[] = {"text/uri-list", "text/plain;charset=utf-8", "text/plain",
                                        "UTF8_STRING", NULL};
    const char* const* types         = uris ? links : plain;
    const WlWin* q                   = p ? p->on : NULL;
    Buf offer                        = {0};
    if (!q || !data.device || !g_wl_serial || !text.n)
        return false;
    buf_puts(&offer, text);
    if (uris && (offer.n < 2 || offer.p[offer.n - 1] != '\n'))
        buf_puts(&offer, S("\r\n"));
    buf_free(&data.lent_text);
    data.lent_text = offer;
    data.lent      = wire_make(WL_DATA_SOURCE, NULL);
    data.lent_done = false;
    for (; *types; types++)
        wire_send(data.lent, 0, "s", *types);
    if (g_wl.data_v >= 3)
        wire_send(data.lent, 2, "u", 1u);
    wire_send(data.device, 0, "ouou", data.lent, q->surface, 0u, g_wl_serial);
    wire_flush();
    for (f64 end = now_ms() + 60000; !data.lent_done && now_ms() < end;) {
        if (!g_screen || !g_screen->pump())
            break;
        struct pollfd f = {wire_fd(), POLLIN, 0};
        poll(&f, 1, 10);
    }
    wire_send(data.lent, 1, "");
    wire_forget(data.lent);
    data.lent = 0;
    return true;
}

/**
 * Free what is kept.
 * @return (void)
 */
void wldata_free(void) {
    buf_free(&data.mine[0]);
    buf_free(&data.mine[1]);
    buf_free(&data.lent_text);
    vec_free(&data.offers);
    free(data.drag_text);
    free(data.mark);
    free(data.commit);
    memset(&data, 0, sizeof data);
}
