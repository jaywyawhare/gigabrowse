#include "linux_app.h"
#include <stdio.h>
#include "linux_xlib.h"
#include <locale.h>

typedef struct Ic {
    void* ic;
    long id;
    VEC(u32) mark;
    XIMCallback call[4];
    XPoint spot;
} Ic;

static struct {
    void* im;
    bool inlined;
} xim;

/**
 * Connect to the input method that the environment names, or to the one within Xlib.
 * @return (void)
 */
void xim_start(void) {
    XIMStyles* styles = NULL;
    setlocale(LC_CTYPE, "");
    g_x.XSetLocaleModifiers("");
    xim.im = g_x.XOpenIM(g_x.d, NULL, NULL, NULL);
    if (!xim.im) {
        g_x.XSetLocaleModifiers("@im=none");
        xim.im = g_x.XOpenIM(g_x.d, NULL, NULL, NULL);
    }
    if (!xim.im || g_x.XGetIMValues(xim.im, "queryInputStyle", &styles, NULL) || !styles)
        return;
    for (int i = 0; i < styles->count; i++)
        xim.inlined |= styles->styles[i] == (XIMPreeditCallbacks | XIMStatusNothing);
    g_x.XFree(styles);
}

/**
 * Show the text that is not final in the window.
 * @param q (Ic*)
 * @param caret (int) in characters
 * @return (void)
 */
static void show_mark(Ic* q, int caret) {
    Buf b  = {0};
    int at = 0;
    for (size_t i = 0; i < q->mark.n; i++) {
        buf_put_cp(&b, q->mark.p[i]);
        at = (int)i + 1 == caret ? (int)b.n : at;
    }
    buf_putc(&b, 0);
    in_push((InEvent){.kind = IN_MARK, .win = q->id, .text = b.p, .code = at, .clicks = at});
}

/**
 * XIM callback: the text that is not final begins.
 * @param ic (void*)
 * @param client (void*)
 * @param data (void*)
 * @return (int) how long it may be: no limit
 */
static int mark_start(void* ic, void* client, void* data) { return -1; }

/**
 * XIM callback: the text that is not final has ended.
 * @param ic (void*)
 * @param client (void*) an Ic
 * @param data (void*)
 * @return (void)
 */
static void mark_done(void* ic, void* client, void* data) {
    Ic* q     = client;
    q->mark.n = 0;
    show_mark(q, 0);
}

/**
 * XIM callback: a part of the text that is not final has another text now.
 * @param ic (void*)
 * @param client (void*) an Ic
 * @param data (void*) an XIMDraw
 * @return (void)
 */
static void mark_draw(void* ic, void* client, void* data) {
    Ic* q            = client;
    const XIMDraw* d = data;
    size_t first     = MIN((size_t)MAX(d->first, 0), q->mark.n),
           gone      = MIN((size_t)MAX(d->length, 0), q->mark.n - first);
    for (size_t i = 0; i < gone; i++)
        vec_remove(&q->mark, first);
    if (d->text && d->text->s.bytes && d->text->is_wide)
        for (int i = 0; i < d->text->length && d->text->s.wide[i]; i++, first++)
            vec_insert(&q->mark, first, (u32)d->text->s.wide[i]);
    else if (d->text && d->text->s.bytes) {
        const char *at = d->text->s.bytes, *end = at + strlen(at);
        for (; at < end; first++)
            vec_insert(&q->mark, first, utf8_next(&at, end));
    }
    show_mark(q, d->caret);
}

/**
 * XIM callback: the caret in the text that is not final moves; only its place is known then.
 * @param ic (void*)
 * @param client (void*)
 * @param data (void*)
 * @return (void)
 */
static void mark_caret(void* ic, void* client, void* data) {}

/**
 * Connect a window with the input method.
 * @param w (Window)
 * @param id (long) PWin.id
 * @return (void*)
 */
void* xim_open(Window w, long id) {
    Ic* q = xcalloc(1, sizeof *q);
    q->id = id;
    if (!xim.im)
        return q;
    if (xim.inlined) {
        q->call[0] = (XIMCallback){q, (void (*)(void*, void*, void*))(uintptr_t)mark_start};
        q->call[1] = (XIMCallback){q, mark_done};
        q->call[2] = (XIMCallback){q, mark_draw};
        q->call[3] = (XIMCallback){q, mark_caret};
        void* list = g_x.XVaCreateNestedList(0, "spotLocation", &q->spot, "preeditStartCallback",
                                             &q->call[0], "preeditDoneCallback", &q->call[1],
                                             "preeditDrawCallback", &q->call[2],
                                             "preeditCaretCallback", &q->call[3], NULL);
        q->ic = g_x.XCreateIC(xim.im, "inputStyle",
                              (unsigned long)(XIMPreeditCallbacks | XIMStatusNothing),
                              "clientWindow", w, "focusWindow", w, "preeditAttributes", list, NULL);
        g_x.XFree(list);
    }
    if (!q->ic)
        q->ic = g_x.XCreateIC(xim.im, "inputStyle",
                              (unsigned long)(XIMPreeditNothing | XIMStatusNothing), "clientWindow",
                              w, "focusWindow", w, NULL);
    return q;
}

/**
 * Cut a window off from the input method.
 * @param ic (void*) from xim_open
 * @return (void)
 */
void xim_close(void* ic) {
    Ic* q = ic;
    if (q->ic)
        g_x.XDestroyIC(q->ic);
    vec_free(&q->mark);
    free(q);
}

/**
 * Tell the input method whether a window has the keyboard.
 * @param ic (void*) from xim_open
 * @param on (bool)
 * @return (void)
 */
void xim_focus(void* ic, bool on) {
    const Ic* q = ic;
    if (q->ic)
        (on ? g_x.XSetICFocus : g_x.XUnsetICFocus)(q->ic);
}

/**
 * Tell the input method where the caret is.
 * @param ic (void*) from xim_open
 * @param r (Rect) device pixels in the window
 * @param reset (bool) drop the text that is not final
 * @return (void)
 */
void xim_caret(void* ic, Rect r, bool reset) {
    Ic* q = ic;
    if (!q->ic)
        return;
    XPoint at = {(short)r.x, (short)(r.y + r.h)};
    if (reset && q->mark.n) {
        char* left = g_x.Xutf8ResetIC(q->ic);
        if (left)
            g_x.XFree(left);
        q->mark.n = 0;
    }
    if (at.x == q->spot.x && at.y == q->spot.y)
        return;
    q->spot    = at;
    void* list = g_x.XVaCreateNestedList(0, "spotLocation", &q->spot, NULL);
    g_x.XSetICValues(q->ic, "preeditAttributes", list, NULL);
    g_x.XFree(list);
}

/**
 * Append what XLookupString wrote: UTF-8 in a locale that has it, else Latin-1.
 * @param s (const char*)
 * @param n (int)
 * @param out (Buf*)
 * @return (void)
 */
void xim_looked(const char* s, int n, Buf* out) {
    const char *at = s, *end = s + MAX(n, 0);
    while (at < end)
        if (utf8_next(&at, end) == 0xFFFD) {
            latin1_to_utf8((const u8*)s, (size_t)n, out);
            return;
        }
    buf_put(out, s, (size_t)(end - s));
}

/**
 * Tell what a key types.
 * @param ic (void*) from xim_open
 * @param e (XPlaceEvent*) of the key
 * @param text (Buf*) gets the text, NUL-terminated
 * @param plain (char[16]) gets what it types without Control, Alt and Super
 * @return (unsigned long) the keysym of the key without those modifiers
 */
unsigned long xim_type(void* ic, XPlaceEvent* e, Buf* text, char plain[16]) {
    const Ic* q = ic;
    char s[512];
    unsigned long sym = 0;
    int status        = 0, n;
    XPlaceEvent bare  = *e;
    if (q->ic && e->type == KeyDown) {
        n = g_x.Xutf8LookupString(q->ic, e, s, sizeof s, &sym, &status);
        if (status != 2 && status != 4)
            n = 0;
        buf_put(text, s, (size_t)CLAMP(n, 0, (int)sizeof s));
    } else {
        n = g_x.XLookupString(e, s, sizeof s, &sym, NULL);
        xim_looked(s, MIN(n, (int)sizeof s), text);
    }
    buf_putc(text, 0);
    bare.state &= ~(unsigned)(ControlMask | Mod1Mask | Mod4Mask);
    n     = g_x.XLookupString(&bare, s, sizeof s, &sym, NULL);
    Buf b = {0};
    xim_looked(s, MIN(n, 8), &b);
    if (!b.n && sym >= 0x01000100 && sym < 0x01110000)
        buf_put_cp(&b, (u32)(sym - 0x01000000));
    snprintf(plain, 16, "%.*s", (int)MIN(b.n, (size_t)15), b.n ? b.p : "");
    buf_free(&b);
    return sym;
}

/**
 * Leave the input method.
 * @return (void)
 */
void xim_stop(void) {
    if (xim.im)
        g_x.XCloseIM(xim.im);
    xim.im      = NULL;
    xim.inlined = false;
}
