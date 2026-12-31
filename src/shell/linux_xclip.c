#include "linux_app.h"
#include "linux_xlib.h"
#include "vault.h"
#include <math.h>
#include <poll.h>
#include <stdio.h>

#define PIECE (256u << 10)
#define TEXT_MAX (64u << 20)
#define WAIT_MS 1500
#define READ_MS 10000

typedef struct Sending {
    Window to;
    Atom_ property, type;
    char* text;
    size_t n, at;
    f64 since;
} Sending;

static struct {
    Buf mine[2];
    bool own[2], secret;
    bool picture;
    VEC(Sending) out;
    Window from;
    Atom_ type;
    bool uris, asked;
    char* text;
    long win;
    f32 x, y;
    Window settings;
    Buf lend;
    bool lending, lend_uris, lend_done, lend_ok;
    Window lend_from, lend_to;
} clip;

enum {
    XA_SELECTION,
    XA_AWARE,
    XA_TYPES,
    XA_ENTER,
    XA_POSITION,
    XA_STATUS,
    XA_COPY,
    XA_LEAVE,
    XA_DROP,
    XA_FINISHED
};

/**
 * Return an atom of the drag protocol.
 * @param k (int) XA_
 * @return (Atom_)
 */
static Atom_ xa(int k) {
    static const char* const names[] = {
        "XdndSelection", "XdndAware",      "XdndTypeList", "XdndEnter", "XdndPosition",
        "XdndStatus",    "XdndActionCopy", "XdndLeave",    "XdndDrop",  "XdndFinished"};
    return x_atom(names[k]);
}

/**
 * Read a whole property.
 * @param w (Window)
 * @param name (Atom_)
 * @param type (Atom_*)
 * @param out (Buf*) items of 32 bits come as longs
 * @param remove (bool) delete it, which asks for the next piece of an INCR
 * @return (bool) false when there is none
 */
bool x_property(Window w, Atom_ name, Atom_* type, Buf* out, bool remove) {
    unsigned long n = 0, left = 1;
    long at = 0;
    *type   = 0;
    while (left && out->n < TEXT_MAX) {
        unsigned char* p = NULL;
        int format       = 0;
        if (g_x.XGetWindowProperty(g_x.d, w, name, at, PIECE / 4, 0, 0, type, &format, &n, &left,
                                   &p) ||
            !*type || !p)
            return false;
        buf_put(out, p, n * (format == 32 ? sizeof(long) : (size_t)format / 8));
        g_x.XFree(p);
        at += PIECE / 4;
        if (!n)
            break;
    }
    if (remove)
        g_x.XDeleteProperty(g_x.d, w, name);
    return true;
}

/**
 * Wait for an event of our hidden window.
 * @param type (int)
 * @param e (XEvent*)
 * @return (bool) false when it does not come in time
 */
static bool await(int type, XEvent* e) {
    f64 end = now_ms() + WAIT_MS;
    while (!g_x.XCheckTypedWindowEvent(g_x.d, g_x.self, type, e)) {
        struct pollfd f = {g_x.XConnectionNumber(g_x.d), POLLIN, 0};
        f64 left        = end - now_ms();
        g_x.XFlush(g_x.d);
        if (left <= 0 || poll(&f, 1, (int)left + 1) <= 0)
            return false;
    }
    return true;
}

/**
 * Take the pieces of a long text until an empty one comes.
 * @param name (Atom_)
 * @param out (Buf*)
 * @return (bool)
 */
static bool take_pieces(Atom_ name, Buf* out) {
    XEvent e;
    Atom_ type;
    const f64 end = now_ms() + READ_MS;
    while (out->n < TEXT_MAX && now_ms() < end) {
        if (!await(PropertyNotify, &e))
            return false;
        if (e.property.atom != name || e.property.state != 0)
            continue;
        size_t had = out->n;
        if (!x_property(g_x.self, name, &type, out, true))
            return false;
        if (out->n == had)
            return true;
    }
    return false;
}

/**
 * Ask the owner of a selection for it in one type.
 * @param selection (Atom_)
 * @param target (Atom_)
 * @param when (Time)
 * @param out (Buf*)
 * @return (bool)
 */
static bool convert(Atom_ selection, Atom_ target, Time when, Buf* out) {
    XEvent e;
    Atom_ type, name = x_atom("GIGABROWSE_SELECTION");
    size_t from = out->n;
    while (g_x.XCheckTypedWindowEvent(g_x.d, g_x.self, SelectionNotify, &e) ||
           g_x.XCheckTypedWindowEvent(g_x.d, g_x.self, PropertyNotify, &e)) {
    }
    g_x.XDeleteProperty(g_x.d, g_x.self, name);
    g_x.XConvertSelection(g_x.d, selection, target, name, g_x.self, when);
    if (!await(SelectionNotify, &e) || !e.selection.property)
        return false;
    while (g_x.XCheckTypedWindowEvent(g_x.d, g_x.self, PropertyNotify, &e)) {
    }
    if (!x_property(g_x.self, name, &type, out, true))
        return false;
    if (type != x_atom("INCR"))
        return true;
    out->n = from;
    g_x.XFlush(g_x.d);
    return take_pieces(name, out);
}

/**
 * Append the text of the clipboard or of the selection.
 * @param primary (bool)
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool xclip_read(bool primary, Buf* out) {
    Atom_ selection = primary ? XA_PRIMARY : x_atom("CLIPBOARD");
    if (clip.own[primary]) {
        if (clip.picture && !primary)
            return false;
        buf_puts(out, buf_str(&clip.mine[primary]));
        return clip.mine[primary].n > 0;
    }
    if (!g_x.XGetSelectionOwner(g_x.d, selection))
        return false;
    size_t from = out->n;
    if (convert(selection, x_atom("UTF8_STRING"), g_x.now, out) && out->n > from) {
        for (size_t i = from; i < out->n; i++)
            if (!out->p[i])
                out->p[i] = ' ';
        return true;
    }
    Buf old = {0};
    bool ok = convert(selection, XA_STRING, g_x.now, &old);
    out->n  = from;
    if (ok)
        latin1_to_utf8((const u8*)old.p, old.n, out);
    buf_free(&old);
    return out->n > from;
}

/**
 * Offer a text to other programs.
 * @param primary (bool)
 * @param text (Str)
 * @param secret (bool) programs that keep what was copied are to leave it out
 * @return (void)
 */
void xclip_own(bool primary, Str text, bool secret) {
    Atom_ selection = primary ? XA_PRIMARY : x_atom("CLIPBOARD");
    char* copy      = str_dupz(text);
    secret_free(&clip.mine[primary]);
    clip.secret  = primary ? clip.secret : secret;
    clip.picture = primary && clip.picture;
    buf_puts(&clip.mine[primary], str_n(copy, text.n));
    free(copy);
    g_x.XSetSelectionOwner(g_x.d, selection, g_x.self, g_x.now);
    clip.own[primary] = g_x.XGetSelectionOwner(g_x.d, selection) == g_x.self;
}

/**
 * Offer a picture to other programs.
 * @param png (Str)
 * @param secret (bool)
 * @return (bool) false when the clipboard could not be had
 */
bool xclip_own_picture(Str png, bool secret) {
    xclip_own(false, png, secret);
    clip.picture = true;
    return clip.own[0];
}

/**
 * Empty the clipboard if it holds our text.
 * @return (void)
 */
void xclip_disown(void) {
    if (clip.own[0])
        xclip_own(false, S(""), false);
}

/**
 * Put our text into the property of a program that asked for it, or begin to send it in pieces.
 * @param r (const XSelectionRequestEvent*)
 * @param property (Atom_)
 * @param text (Str)
 * @return (void)
 */
static void give_text(const XSelectionRequestEvent* r, Atom_ property, Str text) {
    Atom_ type = r->target == x_atom("TEXT") ? x_atom("UTF8_STRING") : r->target;
    Buf latin  = {0};
    if (r->target == XA_STRING) {
        for (const char *at = text.p, *end = text.p + text.n; at < end;) {
            u32 c = utf8_next(&at, end);
            buf_putc(&latin, (char)(c < 256 ? c : '?'));
        }
        text = buf_str(&latin);
    }
    if (text.n <= PIECE)
        g_x.XChangeProperty(g_x.d, r->requestor, property, type, 8, 0, (const u8*)text.p,
                            (int)text.n);
    else {
        long n = (long)text.n;
        g_x.XSelectInput(g_x.d, r->requestor, PropertyChangeMask);
        g_x.XChangeProperty(g_x.d, r->requestor, property, x_atom("INCR"), 32, 0, (const u8*)&n, 1);
        vec_push(&clip.out,
                 (Sending){r->requestor, property, type, str_dupz(text), text.n, 0, now_ms()});
    }
    buf_free(&latin);
}

/**
 * Send the next piece of a long text once the last one was taken.
 * @param e (const XPropertyEvent*)
 * @return (bool) whether it was about one
 */
static bool give_piece(const XPropertyEvent* e) {
    for (size_t i = 0; i < clip.out.n; i++) {
        Sending* s = &clip.out.p[i];
        if (s->to != e->window || s->property != e->atom || e->state != 1)
            continue;
        size_t n = MIN(s->n - s->at, (size_t)PIECE);
        g_x.XChangeProperty(g_x.d, s->to, s->property, s->type, 8, 0, (const u8*)s->text + s->at,
                            (int)n);
        s->at += n;
        if (!n) {
            g_x.XSelectInput(g_x.d, s->to, 0);
            free(s->text);
            vec_remove(&clip.out, i);
        }
        return true;
    }
    return false;
}

/**
 * Answer a program that asks for our text.
 * @param r (const XSelectionRequestEvent*)
 * @return (void)
 */
static void give(const XSelectionRequestEvent* r) {
    int k          = r->selection == XA_PRIMARY;
    bool drag      = r->selection == xa(XA_SELECTION);
    bool picture   = !k && !drag && clip.picture;
    Atom_ property = r->property ? r->property : r->target;
    Atom_ types[8];
    XEvent e   = {0};
    size_t n   = 0;
    types[n++] = x_atom("TARGETS");
    if (picture)
        types[n++] = x_atom("image/png");
    else {
        if (drag && clip.lend_uris)
            types[n++] = x_atom("text/uri-list");
        types[n++] = x_atom("UTF8_STRING");
        types[n++] = x_atom("text/plain;charset=utf-8");
        types[n++] = x_atom("text/plain");
        types[n++] = x_atom("TEXT");
        types[n++] = XA_STRING;
    }
    types[n]   = x_atom(SECRET_MARK);
    bool known = false;
    bool hint  = !k && !drag && clip.own[k] && clip.secret;
    bool ours  = drag ? clip.lending : clip.own[k];
    for (size_t i = 1; i < n; i++)
        known |= types[i] == r->target;
    for (size_t i = clip.out.n; i-- > 0;)
        if (now_ms() - clip.out.p[i].since > 60000) {
            free(clip.out.p[i].text);
            vec_remove(&clip.out, i);
        }
    if (r->target == types[0])
        g_x.XChangeProperty(g_x.d, r->requestor, property, XA_ATOM, 32, 0, (const u8*)types,
                            (int)n + hint);
    else if (hint && r->target == types[n])
        g_x.XChangeProperty(g_x.d, r->requestor, property, r->target, 8, 0, (const u8*)"secret", 6);
    else if (known && ours)
        give_text(r, property, drag ? buf_str(&clip.lend) : buf_str(&clip.mine[k]));
    else
        property = 0;
    e.selection = (XSelectionEvent){.type      = SelectionNotify,
                                    .requestor = r->requestor,
                                    .selection = r->selection,
                                    .target    = r->target,
                                    .property  = property,
                                    .time      = r->time};
    g_x.XSendEvent(g_x.d, r->requestor, 0, 0, &e);
}

/**
 * Tell other programs that a window takes drags.
 * @param w (Window)
 * @return (void)
 */
void xclip_accept_drags(Window w) {
    Atom_ version = 5;
    g_x.XChangeProperty(g_x.d, w, xa(XA_AWARE), XA_ATOM, 32, 0, (const u8*)&version, 1);
}

/**
 * Forget the drag.
 * @return (void)
 */
static void end_drag(void) {
    free(clip.text);
    clip.text  = NULL;
    clip.from  = 0;
    clip.type  = 0;
    clip.asked = false;
}

/**
 * Tell the window where the drag is.
 * @param kind (InKind)
 * @return (void)
 */
static void tell_drag(InKind kind) {
    in_push((InEvent){.kind = kind,
                      .win  = clip.win,
                      .code = clip.uris,
                      .x    = clip.x,
                      .y    = clip.y,
                      .text = str_dupz(str_c(clip.text ? clip.text : ""))});
}

/**
 * Choose the best type of a drag that enters.
 * @param e (const XClientMessageEvent*)
 * @return (void)
 */
static void enter_drag(const XClientMessageEvent* e) {
    const struct {
        Atom_ type;
        bool uris;
    } want[] = {{x_atom("text/uri-list"), true},
                {x_atom("text/plain;charset=utf-8"), false},
                {x_atom("UTF8_STRING"), false},
                {x_atom("text/plain"), false}};

    Buf b = {0};
    Atom_ type;
    end_drag();
    clip.from = (Window)e->data.l[0];
    if (e->data.l[1] & 1)
        x_property(clip.from, xa(XA_TYPES), &type, &b, false);
    else
        buf_put(&b, &e->data.l[2], 3 * sizeof(long));
    for (size_t i = 0; i < ARRAY_LEN(want) && !clip.type; i++)
        for (size_t k = 0; k + sizeof(long) <= b.n; k += sizeof(long)) {
            Atom_ a;
            memcpy(&a, b.p + k, sizeof a);
            if (a != want[i].type)
                continue;
            clip.type = a;
            clip.uris = want[i].uris;
            break;
        }
    buf_free(&b);
}

/**
 * Follow a drag of another program.
 * @param p (PWin*)
 * @param e (const XClientMessageEvent*)
 * @return (bool) whether the message was about one
 */
static bool drag_message(PWin* p, const XClientMessageEvent* e) {
    Atom_ what  = e->message_type;
    XEvent back = {.client = {.type = ClientMessage, .window = (Window)e->data.l[0], .format = 32}};
    long* l     = back.client.data.l;
    l[0]        = (long)e->window;
    if (what == xa(XA_ENTER))
        enter_drag(e);
    else if (what == xa(XA_POSITION)) {
        int x, y;
        Window child;
        g_x.XTranslateCoordinates(g_x.d, g_x.root, e->window, (int)(e->data.l[2] >> 16 & 0xffff),
                                  (int)(e->data.l[2] & 0xffff), &x, &y, &child);
        clip.x   = (f32)x / p->w->dpr;
        clip.y   = (f32)y / p->w->dpr;
        clip.win = p->id;
        if (clip.type && !clip.asked) {
            Buf b      = {0};
            clip.asked = true;
            if (convert(xa(XA_SELECTION), clip.type, (Time)e->data.l[3], &b)) {
                buf_putc(&b, 0);
                clip.text = b.p;
            } else
                buf_free(&b);
        }
        if (clip.text)
            tell_drag(IN_DRAG);
        back.client.message_type = xa(XA_STATUS);
        l[1]                     = clip.text != NULL;
        l[4]                     = clip.text ? (long)xa(XA_COPY) : 0;
        g_x.XSendEvent(g_x.d, back.client.window, 0, 0, &back);
    } else if (what == xa(XA_LEAVE)) {
        clip.win = p->id;
        tell_drag(IN_DRAG_END);
        end_drag();
    } else if (what == xa(XA_DROP)) {
        if (clip.text)
            tell_drag(IN_DROP);
        back.client.message_type = xa(XA_FINISHED);
        l[1]                     = clip.text != NULL;
        l[2]                     = clip.text ? (long)xa(XA_COPY) : 0;
        g_x.XSendEvent(g_x.d, back.client.window, 0, 0, &back);
        end_drag();
    } else if (what == xa(XA_STATUS) && clip.lending) {
        clip.lend_ok = e->data.l[1] & 1;
    } else if (what == xa(XA_FINISHED) && clip.lending) {
        clip.lend_done = true;
        clip.lend_ok   = e->data.l[1] & 1;
    } else
        return false;
    return true;
}

/**
 * Take one setting that counts for us.
 * @param name (Str)
 * @param number (i32) its value, when it is one
 * @param text (Str) its value, when it is one
 * @return (void)
 */
static void setting(Str name, i32 number, Str text) {
    if (str_eq(name, S("Net/ThemeName"))) {
        Buf low = {0};
        for (size_t i = 0; i < text.n; i++)
            buf_putc(&low, ch_lower(text.p[i]));
        g_x.has_dark = true;
        g_x.dark     = str_find(buf_str(&low), S("dark")) >= 0;
        buf_free(&low);
    } else if (str_eq(name, S("Xft/DPI")) && number > 0 && !pwin_count())
        g_x.dpr = CLAMP(roundf((f32)number / 1024 / 96 * 20) / 20, .5f, 8);
}

/**
 * Read the settings of the desktop, as XSETTINGS writes them.
 * @return (void)
 */
void xclip_settings(void) {
    char name[32];
    Atom_ type;
    Buf b = {0};
    snprintf(name, sizeof name, "_XSETTINGS_S%d", g_x.screen);
    clip.settings = g_x.XGetSelectionOwner(g_x.d, x_atom(name));
    if (!clip.settings)
        return;
    g_x.XSelectInput(g_x.d, clip.settings, PropertyChangeMask | StructureNotifyMask);
    x_property(clip.settings, x_atom("_XSETTINGS_SETTINGS"), &type, &b, false);
    if (b.n >= 12 && b.p[0] == 0) {
        size_t at = 12;
        while (at + 4 <= b.n) {
            u16 len;
            u32 n    = 0;
            int kind = b.p[at];
            memcpy(&len, b.p + at + 2, 2);
            size_t value = at + 4 + ((len + 3u) & ~3u) + 4;
            if (value + 4 > b.n)
                break;
            memcpy(&n, b.p + value, 4);
            Str key  = str_n(b.p + at + 4, len);
            Str text = kind == 1 ? str_sub(buf_str(&b), value + 4, value + 4 + n) : S("");
            setting(key, kind == 0 ? (i32)n : 0, text);
            at = value + (kind == 0 ? 4 : kind == 1 ? 4 + (((size_t)n + 3) & ~(size_t)3) : 8);
        }
    }
    buf_free(&b);
}

/**
 * Handle an event that is about something handed over.
 * @param e (const XEvent*)
 * @return (bool) whether it was
 */
bool xclip_event(const XEvent* e) {
    if (e->type == SelectionRequest)
        give(&e->request);
    else if (e->type == SelectionClear) {
        if (e->clear.selection == xa(XA_SELECTION))
            clip.lending = false;
        else
            clip.own[e->clear.selection == XA_PRIMARY] = false;
    } else if (e->type == PropertyNotify && clip.settings && e->property.window == clip.settings) {
        xclip_settings();
        plat_apply_theme(app.prof.set.theme);
    } else if (e->type == PropertyNotify)
        return give_piece(&e->property);
    else if (e->type == ClientMessage) {
        EACH_APP(a) {
            for (size_t i = 0; i < a->wins.n; i++) {
                PWin* p = a->wins.p[i]->plat;
                if (p && p->on && *(Window*)p->on == e->client.window)
                    return drag_message(p, &e->client);
            }
        }
        if (clip.lending && clip.lend_from == e->client.window)
            return drag_message(&(PWin){0}, &e->client);
        return false;
    } else
        return e->any.window == g_x.self;
    return true;
}

/**
 * Find the window under the pointer that takes a drag, and the pointer on the root.
 * @param x (int*)
 * @param y (int*)
 * @param held (bool*) whether the first button is down
 * @return (Window) 0 when none takes it
 */
static Window drop_target(int* x, int* y, bool* held) {
    Window root = 0, child = 0, w;
    int wx, wy;
    unsigned mask = 0;
    Atom_ type;
    Buf b = {0};
    if (!g_x.XQueryPointer(g_x.d, g_x.root, &root, &child, x, y, &wx, &wy, &mask))
        return 0;
    *held = mask & Button1Mask;
    w     = child ? child : g_x.root;
    for (;;) {
        Window next = 0;
        if (!g_x.XTranslateCoordinates(g_x.d, g_x.root, w, *x, *y, &wx, &wy, &next) || !next)
            break;
        w = next;
    }
    while (w) {
        if (x_property(w, xa(XA_AWARE), &type, &b, false) && b.n) {
            buf_free(&b);
            return w;
        }
        buf_free(&b);
        b         = (Buf){0};
        Window up = 0, parent = 0, *kids = NULL;
        unsigned n = 0;
        if (w == g_x.root || !g_x.XQueryTree(g_x.d, w, &up, &parent, &kids, &n))
            break;
        if (kids)
            g_x.XFree(kids);
        w = parent;
    }
    return 0;
}

/**
 * Send one Xdnd client message to a window.
 * @param to (Window)
 * @param what (Atom_)
 * @param a (long)
 * @param b (long)
 * @param c (long)
 * @param d (long)
 * @return (void)
 */
static void xdnd(Window to, Atom_ what, long a, long b, long c, long d) {
    XEvent e              = {.client = {.type = ClientMessage, .window = to, .format = 32}};
    e.client.message_type = what;
    e.client.data.l[0]    = (long)clip.lend_from;
    e.client.data.l[1]    = a;
    e.client.data.l[2]    = b;
    e.client.data.l[3]    = c;
    e.client.data.l[4]    = d;
    g_x.XSendEvent(g_x.d, to, 0, 0, &e);
}

/**
 * Follow the pointer over other windows until the button is let go.
 * @return (void)
 */
static void follow_lend(void) {
    int x = 0, y = 0;
    bool held = true;
    g_x.XGrabPointer(g_x.d, clip.lend_from, 0, ButtonReleaseMask | PointerMotionMask, 1, 1, 0, 0,
                     g_x.now);
    while (held && clip.lending && g_screen && g_screen->pump()) {
        Window to = drop_target(&x, &y, &held);
        if (to != clip.lend_to) {
            if (clip.lend_to)
                xdnd(clip.lend_to, xa(XA_LEAVE), 0, 0, 0, 0);
            clip.lend_to = to;
            clip.lend_ok = false;
            if (to) {
                long version  = 5 << 24;
                long types[3] = {
                    (long)x_atom(clip.lend_uris ? "text/uri-list" : "text/plain;charset=utf-8"),
                    (long)x_atom("text/plain"), (long)x_atom("UTF8_STRING")};
                xdnd(to, xa(XA_ENTER), version, types[0], types[1], types[2]);
            }
        }
        if (to)
            xdnd(to, xa(XA_POSITION), 0, (long)((x & 0xffff) << 16 | (y & 0xffff)), (long)g_x.now,
                 (long)xa(XA_COPY));
        struct pollfd f = {g_x.XConnectionNumber(g_x.d), POLLIN, 0};
        g_x.XFlush(g_x.d);
        poll(&f, 1, 10);
    }
    if (clip.lend_to && clip.lend_ok)
        xdnd(clip.lend_to, xa(XA_DROP), 0, (long)g_x.now, 0, 0);
    else if (clip.lend_to)
        xdnd(clip.lend_to, xa(XA_LEAVE), 0, 0, 0, 0);
    for (f64 end = now_ms() + 1500;
         clip.lend_to && clip.lend_ok && !clip.lend_done && now_ms() < end;) {
        if (g_screen)
            g_screen->pump();
        struct pollfd f = {g_x.XConnectionNumber(g_x.d), POLLIN, 0};
        poll(&f, 1, 10);
    }
    g_x.XUngrabPointer(g_x.d, g_x.now);
}

/**
 * Offer a text to other programs as a drag that has left the window.
 * @param p (PWin*)
 * @param text (Str)
 * @param uris (bool) it is a list of addresses
 * @return (bool) false when the drag cannot start
 */
bool xclip_lend(PWin* p, Str text, bool uris) {
    Buf offer = {0};
    if (!p || !p->on || !text.n)
        return false;
    buf_puts(&offer, text);
    if (uris && (offer.n < 2 || offer.p[offer.n - 1] != '\n'))
        buf_puts(&offer, S("\r\n"));
    buf_free(&clip.lend);
    clip.lend      = offer;
    clip.lend_uris = uris;
    clip.lend_from = *(Window*)p->on;
    clip.lend_to   = 0;
    clip.lend_done = clip.lend_ok = false;
    clip.lending                  = true;
    g_x.XSetSelectionOwner(g_x.d, xa(XA_SELECTION), clip.lend_from, g_x.now);
    if (g_x.XGetSelectionOwner(g_x.d, xa(XA_SELECTION)) != clip.lend_from) {
        clip.lending = false;
        return false;
    }
    follow_lend();
    clip.lending = false;
    clip.lend_to = 0;
    return true;
}

/**
 * Free what is kept.
 * @return (void)
 */
void xclip_free(void) {
    for (size_t i = 0; i < clip.out.n; i++)
        free(clip.out.p[i].text);
    vec_free(&clip.out);
    buf_free(&clip.mine[0]);
    buf_free(&clip.mine[1]);
    buf_free(&clip.lend);
    end_drag();
}
