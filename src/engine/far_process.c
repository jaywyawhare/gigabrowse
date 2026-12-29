#include "far.h"
#include "far_media.h"
#include "os.h"
#include <openssl/evp.h>

/**
 * Send a message to a renderer; one that does not read is over.
 * @param pr (FarProcess*)
 * @param id (u32)
 * @param number (u32) of the page, or 0
 * @param body (const void*)
 * @return (bool)
 */
bool far_send_process(FarProcess* pr, u32 id, u32 number, const void* body) {
    if (!pr->lost && !ipc_send(sandbox_channel(pr->process), id, number, body))
        pr->lost = true;
    return !pr->lost;
}

/**
 * Send a message about a page.
 * @param f (Far*)
 * @param id (u32)
 * @param body (const void*)
 * @return (bool)
 */
bool far_send(Far* f, u32 id, const void* body) {
    return far_send_process(f->pr, id, f->number, body);
}

/**
 * Find a page of a renderer.
 * @param pr (FarProcess*)
 * @param number (u32)
 * @return (Far*) or NULL
 */
Far* far_of(FarProcess* pr, u32 number) {
    for (size_t i = 0; i < pr->pages.n; i++)
        if (pr->pages.p[i]->number == number)
            return pr->pages.p[i];
    return NULL;
}

/**
 * End a renderer and free what belongs to it.
 * @param pr (FarProcess*)
 * @return (void)
 */
static void process_free(FarProcess* pr) {
    for (FarProcess** at = &pr->b->renderers; *at; at = &(*at)->next)
        if (*at == pr) {
            *at = pr->next;
            break;
        }
    far_unwatch(pr);
    far_ports_end(pr);
    far_requests_free(pr);
    far_sockets_free(pr);
    sandbox_end(pr->process);
    far_media_leave(pr->media);
    for (size_t i = 0; i < pr->guests.n; i++)
        free((char*)pr->guests.p[i].site.p);
    vec_free(&pr->guests);
    for (size_t i = 0; i < pr->tops.n; i++)
        free(pr->tops.p[i]);
    vec_free(&pr->tops);
    vec_free(&pr->pages);
    buf_free(&pr->site);
    buf_free(&pr->top_site);
    buf_free(&pr->parts);
    free(pr);
}

/**
 * Give a new renderer the decoders and speakers of the system, by way of a thread of ours.
 * @param pr (FarProcess*)
 * @return (void)
 */
static void give_media(FarProcess* pr) {
    IpcHandle ends[2];
    const u32 codecs = far_media_codecs();
    if ((!codecs && !media_platform()->sink_open) || !ipc_pair(ends))
        return;
    pr->media = far_media_serve(ends[0], net_gate(pr->b->net));
    if (pr->media)
        far_send_process(pr, FM_MEDIA, 0, &(FmMedia){codecs, {.h = ends[1], .size = 1}});
    os_sock_close((int)ends[1]);
}

/**
 * Return the process for a site: the one there is, or a new one.
 * @param b (Browser*)
 * @param site (Str) as sandbox_site has it
 * @return (FarProcess*) NULL: it could not be started
 */
FarProcess* far_process(Browser* b, Str site) {
    for (FarProcess* pr = b->renderers; pr; pr = pr->next)
        if (!pr->lost && str_eq(pr->who.site, site))
            return pr;
    SbProcess* process = sandbox_take(SB_RENDERER_JIT);
    if (!process)
        return NULL;
    ipc_set_protocol(sandbox_channel(process), &renderer_page_protocol);
    FarProcess* pr = xcalloc(1, sizeof *pr);
    pr->b          = b;
    pr->process    = process;
    buf_puts(&pr->site, site);
    buf_puts(&pr->top_site, site);
    pr->who      = (SbIdentity){.site = buf_str(&pr->site), .top_site = buf_str(&pr->top_site)};
    pr->next     = b->renderers;
    b->renderers = pr;
    u8 secret[EVP_MAX_MD_SIZE];
    Buf from = {0}, hex = {0};
    buf_put(&from, b->secret, sizeof b->secret);
    buf_puts(&from, site);
    EVP_Digest(from.p, from.n, secret, NULL, EVP_sha256(), NULL);
    for (size_t i = 0; i < sizeof b->secret; i++)
        buf_printf(&hex, "%02x", secret[i]);
    far_send_process(pr, FM_HELLO, 0,
                     &(FmHello){buf_str(&hex), str_c(net_profile_dir(b->net).n ? b->push : ""),
                                web_uses_webgpu(), web_driven(), browser_service_mask(b, site)});
    buf_free(&from);
    buf_free(&hex);
    give_media(pr);
    far_caches_give(pr);
    far_watch(pr);
    return pr;
}

/**
 * Let a page live in a process.
 * @param pr (FarProcess*)
 * @param p (Page*)
 * @param number (u32) that the renderer knows it by, 0: it is new to it
 * @return (Far*)
 */
Far* far_enter(FarProcess* pr, Page* p, u32 number) {
    static u32 last;
    Far* f = xcalloc(1, sizeof *f);
    *f     = (Far){.p           = p,
                   .pr          = pr,
                   .number      = number ? number : ++last % FAR_MADE,
                   .shared.peer = IPC_NO_HANDLE};
    vec_push(&pr->pages, f);
    p->far = f;
    if (!p->parent && !pr->tabbed) {
        pr->tabbed = true;
        far_sw_more(pr);
    }
    return f;
}

/**
 * Take a page out of its process, which ends with the last one.
 * @param f (Far*) freed
 * @return (void)
 */
void far_leave(Far* f) {
    FarProcess* pr = f->pr;
    Page* top      = root_of(f->p);
    far_ties_end(f);
    far_cancel(pr, f->number, FAR_DOCUMENT);
    far_send(f, FM_CLOSE, &(FmNothing){0});
    if (f->p->far == f)
        f->p->far = NULL;
    for (size_t i = 0; i < pr->pages.n; i++)
        if (pr->pages.p[i] == f) {
            vec_remove(&pr->pages, i);
            break;
        }
    far_unlock(f, false);
    far_record_end(f, UINT32_MAX);
    far_pip_end(f);
    if (f->records && (f->p->parent || !f->p->far))
        far_record_tell(f->p);
    far_authn_end(f);
    far_frame_left(f);
    if (f->paced)
        far_pace(top);
    if (f->plays.n && far_host(f)->media)
        far_host(f)->media(far_host(f)->ud);
    far_scene_drop(f);
    buf_free(&f->chosen);
    buf_free(&f->plays);
    drop_own(&f->title);
    free(f);
    if (!pr->pages.n && !pr->holds && !pr->depth) {
        far_flush(pr);
        process_free(pr);
    }
}

/**
 * Keep a process that may have no page, or let go of it again.
 * @param pr (FarProcess*) may be freed
 * @param on (bool)
 * @return (void)
 */
void far_hold(FarProcess* pr, bool on) {
    pr->holds += on ? 1 : -1;
    if (on && !pr->tabbed) {
        pr->tabbed = true;
        far_sw_more(pr);
    }
    if (!pr->pages.n && !pr->holds && !pr->depth) {
        far_flush(pr);
        process_free(pr);
    }
}

/**
 * Let a renderer speak for the site of a document that is in it from now on.
 * @param pr (FarProcess*)
 * @param url (Str)
 * @param top (bool) the document is that of a tab
 * @return (void)
 */
void far_guest(FarProcess* pr, Str url, bool top) {
    enum { SITES_MAX = 500 };

    Buf site = {0};
    if (sandbox_site(url, &site) && pr->guests.n < SITES_MAX &&
        !(top ? far_is_top(pr, url) : far_speaks_for(pr, url))) {
        vec_push(&pr->guests, ((FarGuest){{str_dupz(buf_str(&site)), site.n}, top}));
        far_sw_more(pr);
    }
    buf_free(&site);
}

/**
 * Receive and handle one message, waiting for it at most so long.
 * @param pr (FarProcess*) freed when it has no pages any more
 * @param timeout_ms (int)
 * @return (IpcResult) IPC_CLOSED when it is over
 */
IpcResult far_take(FarProcess* pr, int timeout_ms) {
    IpcIncoming in;
    if (pr->lost)
        return IPC_CLOSED;
    const IpcResult r = ipc_recv(sandbox_channel(pr->process), &in, timeout_ms);
    if (r == IPC_NOTHING)
        return r;
    if (r != IPC_GOT) {
        LOGW("engine", "the process of a page has ended: %s",
             ipc_why(sandbox_channel(pr->process)));
        pr->lost = true;
        return IPC_CLOSED;
    }
    if (in.id == FM_PART) {
        buf_puts(&pr->parts, ((const FmBlock*)in.body)->bytes);
        pr->lost |= pr->parts.n > FAR_PARTS_MAX;
        return IPC_GOT;
    }
    IpcIncoming* own = ipc_keep(&in);
    const Buf outer  = pr->now;
    pr->now          = pr->parts;
    pr->parts        = (Buf){0};
    pr->depth++;
    const bool ok = far_handle(pr, own);
    pr->depth--;
    buf_free(&pr->now);
    pr->now = outer;
    if (!ok) {
        const bool asks = own->id == FM_ASK || own->id == FM_TELL;
        LOGW("engine", "a page asked for what it may not have (%s %u) and was ended",
             own->type->name, asks ? ((const FmAsk*)own->body)->what : 0);
        pr->lost = true;
    }
    free(own);
    if (!pr->pages.n && !pr->holds && !pr->depth) {
        process_free(pr);
        return IPC_CLOSED;
    }
    return pr->lost ? IPC_CLOSED : IPC_GOT;
}
