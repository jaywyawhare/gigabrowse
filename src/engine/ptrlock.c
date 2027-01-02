#include "far.h"
#include "input.h"

/**
 * Tell the script of a document that its lock began or ended, or that it got none.
 * @param v (View*)
 * @param ok (bool) false: pointerlockerror
 * @return (void)
 */
static void tell(View* v, bool ok) {
    if (live(v) && v->web)
        web_pointer_lock_event(v->web, ok);
}

/**
 * End the lock of a tab, if there is one.
 * @param top (Page*)
 * @param by_user (bool) then the page needs a click before it can lock again
 * @return (void)
 */
static void lock_end(Page* top, bool by_user) {
    Pointer* q = top->ptr;
    if (!q || !q->lock)
        return;
    View* v      = q->lock_v;
    q->lock      = NULL;
    q->lock_v    = NULL;
    v->lock_free = !by_user;
    q->moved     = true;
    if (top->h.pointer_lock)
        top->h.pointer_lock(top->h.ud, false);
    tell(v, true);
}

/**
 * Lock the pointer to an element.
 * @param p (Page*) whose document e is in
 * @param e (Element*)
 * @return (const char*) NULL when it is locked, else the name of the error, static
 */
const char* page_lock_pointer(Page* p, Element* e) {
    if (!p || p->dead || !in_view(p->v, e))
        return "WrongDocumentError";
    if (sandboxed(p, SB_POINTER_LOCK))
        return "SecurityError";
    Page* top  = root_of(p);
    Pointer* q = pointer_of(top);
    if (q->lock && q->lock_v != p->v)
        return "InvalidStateError";
    if (!top->focused || top->hidden)
        return "WrongDocumentError";
    if (!q->lock) {
        if (q->drag == DRAG_DATA || !top->h.pointer_lock || !top->h.pointer_lock(top->h.ud, true))
            return "NotSupportedError";
        popup_close(top, false);
    }
    q->lock   = e;
    q->lock_v = p->v;
    tell(p->v, true);
    return NULL;
}

/**
 * Tell whether a document may lock the pointer without a click: it has it, or gave it back itself.
 * @param p (Page*)
 * @return (bool)
 */
bool page_lock_known(Page* p) {
    const Pointer* q = p && !p->dead ? root_of(p)->ptr : NULL;
    return q && (p->v->lock_free || (q->lock && q->lock_v == p->v));
}

/**
 * Return the element of a page's own document that has the pointer, or NULL.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_pointer_locked(Page* p) {
    const Pointer* q = p && !p->dead ? root_of(p)->ptr : NULL;
    return q && q->lock && q->lock_v == p->v ? q->lock : NULL;
}

/**
 * Give the pointer back because the page wants to.
 * @param p (Page*)
 * @return (void)
 */
void page_unlock_pointer(Page* p) {
    if (page_pointer_locked(p))
        lock_end(root_of(p), false);
}

/**
 * Give the pointer back because the user or the host wants to.
 * @param p (Page*) of a tab
 * @return (bool) false when no element had it
 */
bool page_take_pointer(Page* p) {
    if (p && !p->dead && p->far) {
        return far_take_pointer(p);
    }
    if (!p || p->dead || !p->ptr || !p->ptr->lock)
        return false;
    engine_enter(p->b);
    page_consume_activation(p);
    lock_end(p, true);
    engine_leave(p->b);
    return true;
}

/**
 * Take an element of a tab out of full screen because the user or the host wants to.
 * @param p (Page*)
 * @return (void)
 */
void page_leave_fullscreen(Page* p) {
    if (p && !p->dead && p->far) {
        far_post_all(p, (FmCall){.what = FAR_UNFILL});
        return;
    }
    if (!p || p->dead || !live(p->v) || !p->v->web)
        return;
    engine_enter(p->b);
    page_consume_activation(p);
    web_fullscreen_escape(p->v->web);
    engine_leave(p->b);
}

/**
 * The element that has the pointer, or its document, goes.
 * @param top (Page*)
 * @return (void)
 */
void pointer_lock_gone(Page* top) { lock_end(top, false); }

/**
 * Return where events go while the pointer is locked: at the element, where the pointer was.
 * @param q (const Pointer*) with a lock
 * @return (Spot)
 */
Spot pointer_lock_spot(const Pointer* q) {
    Spot s = {.v = q->lock_v, .el = q->lock, .x = q->x, .y = q->y};
    view_client(s.v, &s.x, &s.y);
    return s;
}

/**
 * Tell whether a page may not see game controllers for now: another program or page has the
 * keyboard.
 * @param p (Page*)
 * @return (bool)
 */
bool page_pads_away(Page* p) {
    const Page* top = root_of(p);
    return top->dead || !top->focused || top->hidden || !top->h.pads;
}

/**
 * Read the game controllers.
 * @param p (Page*)
 * @param out (PadState*) PADS of them
 * @return (u32) a bit for each that is there
 */
u32 page_pads(Page* p, PadState* out) {
    Page* top = root_of(p);
    return page_pads_away(p) || !page_feature(p, S("gamepad")) ? 0 : top->h.pads(top->h.ud, out);
}

/**
 * Shake a game controller, or stop it.
 * @param p (Page*)
 * @param pad (int)
 * @param strong (f32) 0 to 1, of the slow motor
 * @param weak (f32) of the fast one
 * @param ms (u32) how long
 * @return (void)
 */
void page_rumble(Page* p, int pad, f32 strong, f32 weak, u32 ms) {
    Page* top = root_of(p);
    if (!page_pads_away(p) && page_feature(p, S("gamepad")) && top->h.rumble)
        top->h.rumble(top->h.ud, pad, strong, weak, ms);
}

/**
 * Let the documents of a tab that wait for game controllers look for them.
 * @param p (Page*)
 * @return (void)
 */
void page_pads_look(Page* p) {
    ViewList vs = {0};
    if (p && !p->dead && p->far)
        far_post_all(p, (FmCall){.what = FAR_PADS_LOOK});
    if (p && !p->dead)
        views_of(p, &vs);
    for (size_t i = 0; i < vs.n; i++)
        if (live(vs.p[i]) && vs.p[i]->web)
            web_pads_look(vs.p[i]->web);
    vec_free(&vs);
}
