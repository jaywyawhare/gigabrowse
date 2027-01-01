#include "far.h"

enum { ANSWER_MS = 1500, NEST_MS = 200 };

u32 far_asking;

/**
 * In the browser: have the renderer of a page do something of the host, and wait so long for it.
 * @param p (Page*)
 * @param what (HostTopic)
 * @param bytes (Str)
 * @param acted (bool) the user does it
 * @param ms (int) how long one waits for the answer
 * @param out (Buf*) gets the answer; NULL: there is none, and nobody waits
 * @return (bool) false: the page is not far, or gives no answer in this time
 */
bool page_host_wait(Page* p, HostTopic what, Str bytes, bool acted, int ms, Buf* out) {
    if (!page_is_far(p) || p->far->pr->lost || p->far->leaving)
        return false;
    const FmCall q = {.what = FAR_HOST, .a = what, .text = bytes};
    if (acted)
        p->far->acted = now_ms();
    if (out)
        return far_call(p, q, NULL, out, ms);
    far_post(p->far, q);
    return true;
}

/**
 * In the browser: have the renderer of a page do something of the host.
 * @param p (Page*)
 * @param what (HostTopic)
 * @param bytes (Str)
 * @param acted (bool) the user does it
 * @param out (Buf*) gets the answer; NULL: there is none, and nobody waits
 * @return (bool) false: the page is not far, or gives no answer
 */
bool page_host_call(Page* p, HostTopic what, Str bytes, bool acted, Buf* out) {
    return page_host_wait(p, what, bytes, acted, ANSWER_MS, out);
}

/**
 * Tell whether the renderer of a page may speak for an address.
 * @param p (const Page*)
 * @param url (Str)
 * @return (bool)
 */
bool page_host_speaks_for(const Page* p, Str url) {
    return page_is_far(p) && far_speaks_for(p->far->pr, url);
}

/**
 * In the browser: a renderer has something for the host.
 * @param f (Far*)
 * @param m (const FmAsk*)
 * @param out (Buf*) or NULL
 * @return (void)
 */
void far_host_said(Far* f, const FmAsk* m, Buf* out) {
    PageHost* h = far_host(f);
    Buf all     = {0};
    buf_puts(&all, buf_str(&f->pr->now));
    buf_puts(&all, m->b);
    if (h->of_renderer && m->n < HOST_TOPICS)
        h->of_renderer(h->ud, f->p, (HostTopic)m->n, buf_str(&all), out);
    buf_free(&all);
}

/**
 * In a renderer: ask or tell the host in the browser something about a tab.
 * @param p (Page*) it, or a frame in it
 * @param what (HostTopic)
 * @param bytes (Str)
 * @param out (Buf*) gets the answer; NULL: nobody waits for one
 * @return (bool)
 */
bool page_host_ask(Page* p, HostTopic what, Str bytes, Buf* out) {
    const FarView* v = far_view_at(p);
    if (!v)
        return false;
    if (out)
        return far_child_ask(v, (FmAsk){.what = FAR_HOST_ASK, .n = what, .b = bytes}, out);
    far_child_tell(v, FAR_HOST_TELL, what, S(""), bytes);
    return true;
}

/**
 * Tell which frame of a renderer the request is for that is being made.
 * @return (u32) its page_serial there; 0: that of the tab, or this is no request of a renderer
 */
u32 page_asking_frame(void) { return far_asking; }

/**
 * In a renderer: wait while a script stands still, and see to what the host in the browser says.
 * @param what (HostTopic)
 * @param more (bool (*)(void))
 * @return (void)
 */
void renderer_nest(HostTopic what, bool (*more)(void)) {
    while (more() && far_child_pump(far_child.waiting.n ? 0 : NEST_MS)) {
        size_t i = 0;
        while (i < far_child.waiting.n && more()) {
            const IpcIncoming* in = far_child.waiting.p[i].in;
            const FmCall* q       = in->id == FM_CALL ? in->body : NULL;
            if (far_child_leaving(in))
                return;
            if (!q || q->what != FAR_HOST || q->a != what) {
                i++;
                continue;
            }
            FarWaiting w = far_child.waiting.p[i];
            FarView* v   = far_view_of(in->serial);
            vec_remove(&far_child.waiting, i);
            if (v && v->p)
                far_child_call(v, w.in->body, buf_str(&w.parts));
            buf_free(&w.parts);
            free(w.in);
        }
        if (more())
            far_child_pump(NEST_MS);
    }
}
