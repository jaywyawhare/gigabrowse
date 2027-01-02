#include "far.h"
#include "input.h"

enum { DEVICES_MOST = 32, PADS_MS = 6 };

/**
 * PageHost.pointer_lock in a renderer.
 * @param ud (void*) FarView
 * @param on (bool)
 * @return (bool)
 */
bool far_pointer_lock(void* ud, bool on) {
    if (on)
        return far_child_ask(ud, (FmAsk){.what = FAR_LOCK}, NULL);
    far_child_tell(ud, FAR_UNLOCK, 0, S(""), S(""));
    return true;
}

/**
 * PageHost.pads in a renderer.
 * @param ud (void*) FarView
 * @param out (PadState*) PADS of them
 * @return (u32)
 */
u32 far_pads(void* ud, PadState* out) {
    FarView* v = ud;
    if (now_ms() - v->pads_at > PADS_MS) {
        Buf b    = {0};
        v->there = 0;
        if (far_child_ask(v, (FmAsk){.what = FAR_PADS}, &b) &&
            b.n == sizeof v->pads + sizeof(u32)) {
            memcpy(&v->there, b.p, sizeof v->there);
            memcpy(v->pads, b.p + sizeof v->there, sizeof v->pads);
        }
        v->pads_at = now_ms();
        buf_free(&b);
    }
    memcpy(out, v->pads, sizeof v->pads);
    return v->there;
}

/**
 * PageHost.rumble in a renderer.
 * @param ud (void*) FarView
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
void far_rumble(void* ud, int pad, f32 strong, f32 weak, u32 ms) {
    const FarRumble r = {pad, strong, weak, ms};
    far_child_ask(ud, (FmAsk){.what = FAR_RUMBLE, .b = str_n((const char*)&r, sizeof r)}, NULL);
}

/**
 * PageHost.storage_access in a renderer.
 * @param ud (void*) FarView
 * @param embedded (Str)
 * @param top (Str)
 * @return (bool)
 */
bool far_storage_access(void* ud, Str embedded, Str top) {
    return far_child_ask(ud, (FmAsk){.what = FAR_COOKIE_ACCESS, .a = embedded}, NULL);
}

/**
 * PageHost.say in a renderer.
 * @param ud (void*) FarView
 * @param text (Str)
 * @return (void)
 */
void far_say(void* ud, Str text) { far_child_tell(ud, FAR_SAY, 0, text, S("")); }

/**
 * PageHost.protected_media in a renderer.
 * @param ud (void*) FarView
 * @return (void)
 */
void far_protected(void* ud) { far_child_tell(ud, FAR_PROTECTED, 0, S(""), S("")); }

/**
 * Lend the pointer.
 * @param f (Far*)
 * @return (bool)
 */
static bool lend_pointer(Far* f) {
    PageHost* h = far_host(f);
    if (f->locked)
        return true;
    if (sandboxed(f->p, SB_POINTER_LOCK) || !f->p->focused || f->p->hidden ||
        !(far_acted(f) || f->lock_free) || !h->pointer_lock)
        return false;
    f->locked    = h->pointer_lock(h->ud, true);
    f->lock_free = false;
    return f->locked;
}

/**
 * Take the pointer from a page.
 * @param f (Far*)
 * @param by_page (bool) it gives it back, and may have it again without a click
 * @return (bool) false: it did not have it
 */
bool far_unlock(Far* f, bool by_page) {
    PageHost* h = far_host(f);
    if (!f->locked)
        return false;
    f->locked    = false;
    f->lock_free = by_page;
    if (!by_page)
        f->acted = 0;
    if (h->pointer_lock)
        h->pointer_lock(h->ud, false);
    return true;
}

/**
 * Ask the user about the cookies of a frame, unless he has answered not long ago.
 * @param f (Far*)
 * @param embedded (Str) an address of the site of the frame
 * @return (bool)
 */
static bool lend_cookies(Far* f, Str embedded) {
    PageHost* h = far_host(f);
    Net* net    = f->p->b->net;
    Url u;
    if (!far_speaks_for(f->pr, embedded) || !page_may_ask_storage(f->p) ||
        !url_parse(embedded, NULL, &u))
        return false;
    Site* top              = site_ref(page_top(f->p)->v->site);
    const StorageAccess is = net_storage_access(net, top->ser, &u);
    bool yes               = is == ACCESS_GRANTED;
    if (is == ACCESS_ASK && !top->opaque && far_acted(f) && h->storage_access) {
        f->acted = 0;
        yes      = h->storage_access(h->ud, u.href, top->ser);
        net_set_storage_access(net, top->ser, &u, yes);
    }
    site_unref(top);
    url_free(&u);
    return yes;
}

/**
 * Shake a controller for a page that is in front: the renderer may say anything.
 * @param f (Far*)
 * @param bytes (Str) a FarRumble
 * @return (bool)
 */
static bool rumble_asked(Far* f, Str bytes) {
    PageHost* h = far_host(f);
    FarRumble r;
    if (bytes.n != sizeof r || !h->rumble || !f->p->focused || f->p->hidden ||
        !page_feature(f->p, S("gamepad")))
        return false;
    memcpy(&r, bytes.p, sizeof r);
    if (r.pad >= 0 && r.pad < PADS && r.strong >= 0 && r.strong <= 1 && r.weak >= 0 && r.weak <= 1)
        h->rumble(h->ud, r.pad, r.strong, r.weak, MIN(r.ms, 5000));
    return true;
}

/**
 * Answer a page that wants one of these.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param out (Buf*)
 * @param ok (bool*) the answer
 * @return (bool) false: it asks for something else
 */
bool far_powers_ask(Far* f, const FmAsk* m, Buf* out, bool* ok) {
    PageHost* h = far_host(f);
    PadState pads[PADS];
    switch (m->what) {
    case FAR_LOCK:
        *ok = lend_pointer(f);
        return true;
    case FAR_COOKIE_ACCESS:
        *ok = lend_cookies(f, m->a);
        return true;
    case FAR_RECORD:
        *ok = far_record_asked(f, m->b, out);
        return true;
    case FAR_DEVICES:
        far_devices_give(f, out);
        *ok = true;
        return true;
    case FAR_AUTHN:
        buf_puts(&f->pr->now, m->b);
        *ok = far_authn_asked(f, buf_str(&f->pr->now));
        return true;
    case FAR_RUMBLE:
        *ok = rumble_asked(f, m->b);
        return true;
    case FAR_PADS:
        if (h->pads && f->p->focused && !f->p->hidden && page_feature(f->p, S("gamepad"))) {
            memset(pads, 0, sizeof pads);
            const u32 there = h->pads(h->ud, pads);
            buf_put(out, &there, sizeof there);
            buf_put(out, pads, sizeof pads);
            *ok = true;
        }
        return true;
    default:
        return false;
    }
}

/**
 * Do what a page says about them.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @return (bool) false: it says something else
 */
bool far_powers_told(Far* f, const FmAsk* m) {
    PageHost* h = far_host(f);
    switch (m->what) {
    case FAR_UNLOCK:
        far_unlock(f, true);
        return true;
    case FAR_SAY:
        if (h->say)
            h->say(h->ud, m->a);
        return true;
    case FAR_PROTECTED:
        if (h->protected_media)
            h->protected_media(h->ud);
        return true;
    case FAR_AUTHN_OVER:
    case FAR_AUTHN_SIGNAL:
        buf_puts(&f->pr->now, m->b);
        far_authn_said(f, m, buf_str(&f->pr->now));
        return true;
    default:
        return false;
    }
}
