#include "far.h"
#include "picker.h"
#include "words.h"

enum {
    CALL_MS      = 300,
    REST_MS      = 200,
    LEAVE_MS     = 100,
    ASK_MS       = 1500,
    FIRST_MS     = 60,
    CLIPBOARD_MS = 2000,
    STEP_MS      = 8,
    URL_MOST     = 128 << 10
};

/**
 * Tell whether the document of a navigation goes to a process of its own.
 * @param p (const Page*)
 * @param url (const Url*)
 * @param kind (int) DocKind
 * @return (bool)
 */
bool far_wants(const Page* p, const Url* url, int kind) {
    return p->b->processes && !p->parent && !p->opener &&
           (kind == DOC_HTML || kind == DOC_XML || kind == DOC_TEXT || kind == DOC_IMAGE) &&
           (str_starts(url->scheme, S("http")) || str_eq(url->scheme, S("file")) ||
            str_eq(url->scheme, S("data"))) &&
           url->href.n < URL_MOST;
}

/**
 * Tell whether the document of a page lives in another process.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_is_far(const Page* p) { return p && p->far; }

/**
 * Return the number of the process that has the document of a page.
 * @param p (const Page*)
 * @return (i64) 0: this one
 */
i64 page_process(const Page* p) { return page_is_far(p) ? sandbox_pid(p->far->pr->process) : 0; }

/**
 * Return the processes of the frames in a tab whose documents are not in that of its page.
 * @param p (const Page*)
 * @param out (i64*) gets one for each frame, those around others first
 * @param max (int)
 * @return (int) how many frames there are
 */
int page_frame_processes(const Page* p, i64* out, int max) {
    int n = 0;
    for (size_t i = 0; i < p->frames.n; i++) {
        const Page* c = p->frames.p[i];
        if (!page_is_far(c))
            continue;
        if (n < max)
            out[n] = page_process(c);
        n++;
        n += page_frame_processes(c, out + MIN(n, max), MAX(max - n, 0));
    }
    return n;
}

/**
 * Return the page in a frame that has a process of its own.
 * @param p (const Page*) around it
 * @param frame (u32) as the renderer of p calls it
 * @return (Page*) or NULL
 */
Page* page_in_frame(const Page* p, u32 frame) {
    const Far* f = p->far ? far_in(p->far, frame) : NULL;
    return f ? f->p : NULL;
}

/**
 * Turn a place in a frame that has a process of its own into one in the view of its tab.
 * @param p (const Page*) in the frame, or the tab
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
void page_place_in_tab(const Page* p, f32* x, f32* y) {
    if (p->far)
        far_place(p->far, x, y);
}

/**
 * Return the page of a tab that gets what is typed: it, or that of a frame with its own process.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_with_keys(Page* p) { return page_is_far(p) ? far_typing(p) : p; }

/**
 * Keep the pages of websites in processes of their own from now on, if a confined renderer can
 * start.
 * @param b (Browser*)
 * @param on (bool)
 * @return (void)
 */
void browser_use_processes(Browser* b, bool on) {
    b->processes = on && sandbox_can_confine(SB_RENDERER_JIT);
    if (on && !b->processes)
        LOGW("engine", "no browser-child-jit, or no way to confine it: pages stay in this process");
}

/**
 * Keep the documents of frames in processes of their own too when they are of another site than the
 * page around them.
 * @param b (Browser*) that uses processes
 * @param on (bool)
 * @return (void)
 */
void browser_split_frames(Browser* b, bool on) { b->apart = on && b->processes; }

/**
 * Have what the frames of a tab load from now on stay in the process of the page, or no more.
 * @param p (Page*) of a tab
 * @param on (bool)
 * @return (void)
 */
void page_join_frames(Page* p, bool on) { p->joins = on; }

/**
 * Tell the renderer of a page that a file of ours takes the place of a script.
 * @param p (Page*) one that is far
 * @param url (Str)
 * @param name (Str) of the file
 * @return (void)
 */
void page_stand_in(Page* p, Str url, Str name) {
    if (page_is_far(p) && url.n < URL_MOST)
        far_send(p->far, FM_STAND_IN, &(FmStandIn){url, str_sub(name, 0, 255)});
}

/**
 * Leave the document of a page: its scripts are told, and it goes from its process.
 * @param p (Page*)
 * @return (void)
 */
void far_drop(Page* p) {
    Far* f = p->far;
    if (f && f->spent)
        far_leave(f);
    if (!f || f->spent || f->leaving)
        return;
    f->leaving = true;
    if (p->parent && f->pr->pages.n > 1)
        far_post(f, (FmCall){.what = FAR_LEAVE_PAGE});
    else if (p->parent)
        far_call(p, (FmCall){.what = FAR_LEAVE_PAGE}, NULL, NULL, LEAVE_MS);
    else if (p->h.invalidate)
        far_call(p, (FmCall){.what = FAR_LEAVE_PAGE}, NULL, NULL, LEAVE_MS);
    far_leave(f);
}

/**
 * Wake the frames of a page that rested, or were about to.
 * @param p (Page*)
 * @return (void)
 */
static void wake_frames(Page* p) {
    for (size_t i = 0; i < p->frames.n; i++)
        if (p->frames.p[i]->far)
            far_wake(p->frames.p[i], false);
}

/**
 * Have the frames of a page rest in their processes: all of them, or the page cannot.
 * @param p (Page*)
 * @return (bool) false: some may rest already
 */
static bool rest_frames(Page* p) {
    for (size_t i = 0; i < p->frames.n; i++) {
        const Page* c = p->frames.p[i];
        if (!c->far || !c->far->landed || !far_rest(p->frames.p[i]))
            return false;
    }
    return !p->dead;
}

/**
 * Have the document of a page rest in its process, to be shown again with Back.
 * @param p (Page*)
 * @return (bool) false: it goes, by far_drop or by the next document
 */
bool far_rest(Page* p) {
    Far* f     = p->far;
    FmResult r = {0};
    Buf name   = {0};
    if (f->pr->lost || f->reads || f->busy || f->leaving)
        return false;
    if (!rest_frames(p) || p->far != f) {
        wake_frames(p);
        return false;
    }
    far_unlock(f, false);
    f->leaving     = true;
    const bool got = far_call(p, (FmCall){.what = FAR_REST}, &r, &name, REST_MS);
    f->leaving     = got && r.a == REST_YES;
    f->spent       = !got || r.a == REST_SPENT;
    if (got && utf8_valid(buf_str(&name)))
        page_set_name(p, buf_str(&name));
    buf_free(&name);
    if (f->leaving) {
        far_record_end(f, UINT32_MAX);
        far_record_look(f);
        far_authn_end(f);
        far_pip_end(f);
        far_scene_drop(f);
        f->plays.n = 0;
    } else
        wake_frames(p);
    return f->leaving;
}

/**
 * Ask whether a document that rests can be shown again.
 * @param p (Page*) that shows another one
 * @param f (Far*)
 * @return (bool)
 */
bool far_rested(Page* p, Far* f) {
    Far* now      = p->far;
    FmResult r    = {0};
    p->far        = f;
    const bool ok = !f->pr->lost && far_call(p, (FmCall){.what = FAR_RESTED}, &r, NULL, REST_MS);
    p->far        = now;
    return ok && r.a;
}

/**
 * Ask whether all frames of a document that rests can be shown again.
 * @param frames (Page* const*)
 * @param n (size_t)
 * @return (bool)
 */
bool far_frames_rested(Page* const* frames, size_t n) {
    for (size_t i = 0; i < n; i++) {
        Page* c = frames[i];
        if (!c->far || !far_rested(c, c->far) || !far_frames_rested(c->frames.p, c->frames.n))
            return false;
    }
    return true;
}

/**
 * Wake the document of a page that rested, or was about to.
 * @param p (Page*)
 * @param shown (bool) it takes the place of another one
 * @return (void)
 */
void far_wake(Page* p, bool shown) {
    Far* f = p->far;
    if (!f->leaving && !f->spent)
        return;
    f->leaving = f->spent = false;
    far_post(f, (FmCall){.what = FAR_WAKE});
    far_view(p);
    far_sheets(p, true);
    wake_frames(p);
    if (shown)
        far_travel(p, p->cur);
    if (shown && p->h.title)
        p->h.title(p->h.ud, f->title);
}

/**
 * Take in what a renderer says whose page rests.
 * @param f (Far*)
 * @return (bool) false: its process has ended
 */
bool far_sleeps(Far* f) {
    FarProcess* pr = f->pr;
    far_flush(pr);
    for (size_t i = 0; i < pr->pages.n; i++)
        if (!pr->pages.p[i]->leaving)
            return !pr->lost;
    while (!pr->lost && far_take(pr, 0) == IPC_GOT)
        ;
    return !pr->lost;
}

/**
 * Show that the process of a page is gone.
 * @param p (Page*)
 * @return (void)
 */
static void show_crash(Page* p) {
    far_drop(p);
    if (!p->nav)
        nav_crashed(p);
}

/**
 * Let a page live in the process that an address belongs to.
 * @param p (Page*)
 * @param url (Str)
 * @param held (bool) another window has a hold of it: it stays where it is, or, where frames have
 * processes of their own, the two still know each other
 * @return (Far*) NULL: there is no such process
 */
static Far* settle(Page* p, Str url, bool held) {
    Buf site       = {0};
    FarProcess* pr = p->far && !p->far->pr->lost && held && !p->b->apart ? p->far->pr : NULL;
    if (pr)
        far_guest(pr, url, true);
    else if (sandbox_site(url, &site))
        pr = far_process(p->b, buf_str(&site));
    else if (str_starts(url, S("data:")))
        pr = far_process(p->b, S("data:"));
    buf_free(&site);
    if (p->far && p->far->pr != pr) {
        Far* old = p->far;
        p->far   = NULL;
        if (pr)
            far_enter(pr, p, 0);
        Far* now = p->far;
        if (now && held)
            far_tie_moves(old, now);
        p->far = old;
        far_drop(p);
        p->far = now;
        return now;
    }
    return pr && !p->far ? far_enter(pr, p, 0) : p->far;
}

/**
 * Give the document that a navigation has brought to a process of its site.
 * @param p (Page*) whose View is the new one already
 * @param n (Nav*) keeps its request
 * @return (void)
 */
void far_commit(Page* p, Nav* n) {
    View* v = p->v;
    Far* f  = settle(p, v->url.href, n->held);
    if (!f) {
        nav_crashed(p);
        return;
    }
    const Entry* e = page_entry(p);
    f->state.typed = f->state.writes = f->state.fullscreen = f->any = f->attends = false;
    f->busy                                                                      = true;
    p->sum.w                                                                     = 0;
    set_own(&f->title, S(""));
    far_unlock(f, false);
    far_record_end(f, UINT32_MAX);
    far_record_look(f);
    far_pip_end(f);
    far_tab_free(f);
    far_print_drop(f);
    f->holes.n = 0;
    f->kin.n   = 0;
    f->plays.n = 0;
    if (p->h.media)
        p->h.media(p->h.ud);
    far_view(p);
    far_sheets(p, false);
    far_send(f, FM_START,
             &(FmStart){.url      = v->url.href,
                        .name     = str_sub(page_name(p), 0, 4096),
                        .referrer = str_sub(v->referrer, 0, URL_MOST),
                        .doc      = ++f->doc,
                        .how      = n->mode,
                        .sandbox  = p->sandbox,
                        .x        = far_bits(e->sx),
                        .y        = far_bits(e->sy),
                        .discreet = page_discreet(p, v->url.href),
                        .anew     = n->cache == CACHE_RELOAD,
                        .mask     = p->mask,
                        .services = browser_service_mask(p->b, f->pr->who.site),
                        .forms    = far_send_parts(sandbox_channel(f->pr->process), e->forms)});
    far_give_document(f, n->r, buf_str(&n->head), buf_str(&n->raw), n->done, n->err);
    n->r = NULL;
}

/**
 * Tell a renderer how its page is to look, and give it memory of that size to paint into.
 * @param p (Page*)
 * @return (void)
 */
static void view(Page* p) {
    Far* f = p->far;
    if (!f || f->pr->lost)
        return;
    const u32 w = (u32)MAX(1, lroundf((f32)p->w * p->dpr)),
              h = (u32)MAX(1, lroundf((f32)p->hgt * p->dpr));
    far_send(f, FM_VIEW,
             &(FmView){.w             = (u32)CLAMP(p->w, 1, 32767),
                       .h             = (u32)CLAMP(p->hgt, 1, 32767),
                       .dpr           = far_bits(p->dpr),
                       .zoom          = far_bits(p->zoom),
                       .text          = far_bits(p->look.text),
                       .darken        = p->look.darken,
                       .dark          = p->dark,
                       .shown         = !p->hidden,
                       .focused       = p->focused,
                       .less_motion   = p->b->less_motion,
                       .more_contrast = p->b->more_contrast,
                       .sparing       = p->b->sparing,
                       .paced         = root_of(p)->paced,
                       .locale        = picker_locale(),
                       .language      = str_c(words_language()->tag)});
    if (p->hidden) {
        far_scene_drop(f);
        return;
    }
    if ((f->w == w && f->h == h) || w > 16384 || h > 16384)
        return;
    if (!far_scene_new(f, w, h)) {
        f->pr->lost = true;
        return;
    }
    far_send(f, FM_SURFACE, &(FmSurface){w, h, ipc_shm_share(&f->shared)});
}

/**
 * Tell the renderers of a page and of the frames in it how that is to look.
 * @param p (Page*)
 * @return (void)
 */
void far_view(Page* p) {
    view(p);
    if (p->far && p->frames.n)
        far_frames_view(p);
}

/**
 * Send a sheet to a renderer, as text.
 * @param f (Far*)
 * @param which (FarSheet)
 * @param all (Sheet* const*)
 * @param n (int) how many make it up
 * @return (void)
 */
static void send_sheets(Far* f, FarSheet which, Sheet* const* all, int n) {
    Buf css = {0};
    for (int i = 0; i < n; i++)
        for (int k = 0; k < sheet_nrules(all[i]); k++) {
            rule_text(sheet_rule(all[i], k), &css);
            buf_putc(&css, '\n');
        }
    const Str left = far_send_parts(sandbox_channel(f->pr->process), buf_str(&css));
    far_send(f, FM_SHEET, &(FmSheet){which, left});
    buf_free(&css);
}

/**
 * Give a renderer the sheets of the user and of the filter lists for a page, where it does not
 * have them yet.
 * @param p (Page*)
 * @param changed (bool) they are others for the document that is shown
 * @return (void)
 */
void far_sheets(Page* p, bool changed) {
    enum { MOST = 8 };

    Far* f = p->far;
    if (!f || f->pr->lost)
        return;
    const Str url     = page_top(p)->v->url.href;
    const PageHost* h = far_host(f);
    for (int main = 1; main >= 0 && h->user_sheets; main--) {
        Sheet* user[MOST];
        const FarSheet which = main ? FAR_SHEET_MAIN : FAR_SHEET_FRAMES;
        send_sheets(f, which, user, h->user_sheets(h->ud, url, main, user, MOST));
    }
    Sheet* common = h->common_sheet ? h->common_sheet(h->ud, url) : NULL;
    if (common != f->pr->common) {
        f->pr->common = common;
        send_sheets(f, FAR_SHEET_COMMON, &common, common ? 1 : 0);
    }
    if (changed)
        far_call(p, (FmCall){.what = FAR_RESTYLE}, NULL, NULL, 0);
}

/**
 * Go to another entry of the document that is shown.
 * @param p (Page*)
 * @param at (int) index in the history of the page
 * @return (void)
 */
void far_travel(Page* p, int at) {
    int first = at;
    while (first > 0 && p->hist.p[first - 1].doc == p->v->id)
        first--;
    far_send(p->far, FM_HISTORY, &(FmHistory){(u32)(at - first)});
}

/**
 * Handle what the renderer of a page has said, for some time. page_step of a page that is far.
 * @param p (Page*)
 * @param max_ms (f64)
 * @return (bool) true: nothing is left to do now
 */
bool far_step(Page* p, f64 max_ms) {
    const f64 end  = now_ms() + MIN(max_ms, STEP_MS);
    FarProcess* pr = p->far->pr;
    IpcResult r    = IPC_NOTHING;
    far_flush(pr);
    do
        r = far_take(pr, 0);
    while (r == IPC_GOT && !p->dead && !p->go_set && p->far && p->far->pr == pr && now_ms() < end);
    if (p->dead || !p->far || p->far->pr != pr)
        return false;
    if (pr->lost) {
        show_crash(p);
        return false;
    }
    if (r != IPC_NOTHING)
        net_nudge(p->b->net);
    far_record_look(p->far);
    const bool all = far_frames_step(p, end);
    return all && r == IPC_NOTHING && p->far && !p->far->busy;
}

/**
 * Tell when far_step has something to do, beside what a renderer says: far_watch sees to that.
 * @param p (Page*)
 * @return (f64)
 */
f64 far_next_wake(Page* p) {
    const FarProcess* pr = p->far->pr;
    const f64 frames     = p->parent ? INFINITY : far_frames_wake(p);
    if (frames <= now_ms())
        return frames;
    if (!pr->lost && !ipc_unsent(sandbox_channel(pr->process)))
        return far_owes(pr) || ipc_holds(sandbox_channel(pr->process)) ? 0 : frames;
    return MIN(frames, now_ms() + 2);
}

/**
 * Tell whether a page has anything to show: one in another process has nothing at first.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_has_picture(const Page* p) { return !page_is_far(p) || p->far->any; }

/**
 * Copy the picture of a page.
 * @param p (Page*)
 * @param target (Surface*)
 * @param whole (bool) with what moves on it
 * @return (void)
 */
void far_paint(Page* p, Surface* target, bool whole) {
    Far* f         = p->far;
    const f64 end  = now_ms() + (f->busy ? 0 : FIRST_MS);
    p->needs_paint = false;
    far_scene_look(f);
    while (!f->any && !f->pr->lost && f->w && now_ms() < end) {
        IpcIncoming in;
        if (ipc_await(sandbox_channel(f->pr->process), FM_FRAME, &in, (int)(end - now_ms())) !=
            IPC_GOT)
            break;
        far_handle(f->pr, &in);
    }
    const int w = MIN(target->w, (int)f->w), h = MIN(target->h, (int)f->h);
    if (!f->any || w < target->w || h < target->h)
        for (int y = 0; y < target->h; y++) {
            const u32 blank = p->dark ? 0xff121212 : 0xffffffff;
            u32* row        = target->px + (size_t)y * (size_t)target->stride;
            for (int x = 0; x < target->w; x++)
                row[x] = blank;
        }
    if (f->any && !far_scene_copy(f, target, (Rect){0, 0, (f32)w, (f32)h}))
        p->needs_paint = true;
    if (f->any)
        far_frames_drawn(f, target);
    if (whole)
        far_scene_draw_parts(f, target);
    far_scene_taken(f);
}

/**
 * Return the keys that are held, as the messages have them.
 * @param ctrl (bool)
 * @param shift (bool)
 * @param alt (bool)
 * @param meta (bool)
 * @return (u32)
 */
static u32 mods(bool ctrl, bool shift, bool alt, bool meta) {
    return ctrl | shift << 1 | alt << 2 | meta << 3;
}

/**
 * Pass on what the mouse does.
 * @param p (Page*)
 * @param what (FarMouse)
 * @param m (const MouseInfo*) or NULL when it has left
 * @return (void)
 */
void far_mouse(Page* p, FarMouse what, const MouseInfo* m) {
    static const MouseInfo none;
    const MouseInfo* i = m ? m : &none;
    if (what == FAR_DOWN && far_has_frames(p) && far_scene_news(p->far)) {
        far_scene_look(p->far);
        p->needs_paint = true;
        far_scene_taken(p->far);
        far_call(p, (FmCall){.what = FAR_SETTLE}, NULL, NULL, 0);
        if (!p->far)
            return;
    }
    if (what == FAR_DOWN || what == FAR_UP)
        p->far->acted = now_ms();
    far_mouse_send(p->far, (FmMouse){.what     = what,
                                     .x        = far_bits(i->x),
                                     .y        = far_bits(i->y),
                                     .dx       = far_bits(i->dx),
                                     .dy       = far_bits(i->dy),
                                     .wheel_x  = far_bits(i->wheel_x),
                                     .wheel_y  = far_bits(i->wheel_y),
                                     .screen_x = far_bits(i->screen_x),
                                     .screen_y = far_bits(i->screen_y),
                                     .button   = (u32)CLAMP(i->button, 0, 32),
                                     .buttons  = (u32)i->buttons,
                                     .detail   = (u32)i->detail,
                                     .mods     = mods(i->ctrl, i->shift, i->alt, i->meta)});
}

/**
 * Pass on a key.
 * @param p (Page*)
 * @param k (const KeyInfo*)
 * @param down (bool)
 * @return (void)
 */
void far_key(Page* p, const KeyInfo* k, bool down) {
    p->far->acted = now_ms();
    far_keys_wait(p);
    if (!p->far)
        return;
    p             = far_typing(p);
    p->far->acted = now_ms();
    far_send(p->far, FM_KEY,
             &(FmKey){.key     = str_sub(k->key, 0, 256),
                      .code    = str_sub(k->code, 0, 256),
                      .keycode = (u32)CLAMP(k->keycode, 0, 65535),
                      .mods    = mods(k->ctrl, k->shift, k->alt, k->meta) | (u32)k->repeat << 4 |
                                 (u32)k->composing << 5,
                      .down    = down});
}

/**
 * Pass on text that was typed.
 * @param p (Page*)
 * @param text (Str)
 * @param composing (bool)
 * @return (void)
 */
void far_text(Page* p, Str text, bool composing) {
    far_keys_wait(p);
    if (!p->far)
        return;
    p->far->acted       = now_ms();
    p                   = far_typing(p);
    p->far->acted       = now_ms();
    p->far->state.typed = true;
    for (; text.n > FAR_BLOCK_MAX; text = str_sub(text, FAR_BLOCK_MAX, text.n))
        far_send(p->far, FM_TEXT, &(FmText){str_sub(text, 0, FAR_BLOCK_MAX), composing});
    far_send(p->far, FM_TEXT, &(FmText){text, composing});
}

/**
 * Call a function of the page and wait a little for what it gives, while its messages are handled.
 * @param p (Page*)
 * @param q (FmCall)
 * @param r (FmResult*) or NULL
 * @param text (Buf*) or NULL
 * @param timeout_ms (int) 0: CALL_MS. What the user takes for an answer does not count
 * @return (bool)
 */
bool far_call(Page* p, FmCall q, FmResult* r, Buf* text, int timeout_ms) {
    Far* f         = p->far;
    FarProcess* pr = f->pr;
    const f64 end = now_ms() + (timeout_ms ? timeout_ms : CALL_MS), held = f->held;
    FarWait w = {.before = f->waits, .number = ++f->calls};
    if (q.what == FAR_EDIT) {
        f->acted           = now_ms();
        f->clipboard_until = str_starts(q.text, S("paste")) ? now_ms() + CLIPBOARD_MS : 0;
    }
    q.number = w.number;
    f->waits = &w;
    q.text   = far_send_parts(sandbox_channel(pr->process), q.text);
    engine_enter(p->b);
    far_send(f, FM_CALL, &q);
    while (!w.done && !pr->lost) {
        const int left = (int)(end + f->held - held - now_ms());
        far_flush(pr);
        if (left <= 0 || far_take(pr, MIN(left, 20)) == IPC_CLOSED || p->far != f)
            break;
        net_poll(p->b->net);
        if (p->far != f)
            break;
    }
    if (w.done && r)
        *r = w.result;
    if (w.done && text)
        buf_puts(text, buf_str(&w.text));
    buf_free(&w.text);
    if (p->far == f) {
        f->waits = w.before;
        if (!f->leaving)
            net_nudge(p->b->net);
    }
    engine_leave(p->b);
    return w.done;
}

/**
 * Call a function of the page and go on at once.
 * @param f (Far*)
 * @param q (FmCall)
 * @return (void)
 */
void far_post(Far* f, FmCall q) {
    q.number = ++f->calls;
    q.text   = far_send_parts(sandbox_channel(f->pr->process), q.text);
    far_send(f, FM_CALL, &q);
}

/**
 * Ask a page whether it may be left.
 * @param p (Page*)
 * @return (bool)
 */
bool far_may_leave(Page* p) {
    Far* f = p->far;
    FmResult r;
    const bool asked = f->asked;
    f->asked         = false;
    bool may = asked || !far_call(p, (FmCall){.what = FAR_MAY_LEAVE}, &r, NULL, ASK_MS) || r.a;
    for (size_t i = 0; may && !asked && !p->dead && i < p->frames.n; i++)
        may = !p->frames.p[i]->far || far_may_leave(p->frames.p[i]);
    p->go_set = false;
    p->go     = 0;
    return may;
}

/**
 * Rect callback: keep the first rectangle that is reported.
 * @param ud (void*)
 * @param r (Rect)
 * @return (void)
 */
static void first_rect(void* ud, Rect r) {
    Rect* o = ud;
    if (!o->w)
        *o = r;
}

/**
 * Find where the first element that matches a selector is shown.
 * @param p (Page*)
 * @param selector (Str)
 * @param out (Rect*) in points of the view
 * @return (bool)
 */
bool page_spot(Page* p, Str selector, Rect* out) {
    *out = (Rect){0};
    if (p->far) {
        Buf b = {0};
        FmResult r;
        const bool ok = far_call(p, (FmCall){.what = FAR_PLACE, .text = selector}, &r, &b, 20000) &&
                        r.a && b.n == sizeof *out;
        if (ok)
            memcpy(out, b.p, sizeof *out);
        buf_free(&b);
        return ok;
    }
    page_update_rendering(p);
    Selector* q = selector_parse(selector, false, false);
    Element* e  = q ? selector_query(q, &p->v->doc->n) : NULL;
    f32 sx, sy;
    if (e)
        node_client_rects(p->v->l, &e->n, first_rect, out);
    if (q)
        selector_free(q);
    page_scroll_pos(p, &sx, &sy);
    *out = (Rect){(out->x - sx) * p->zoom, (out->y - sy) * p->zoom, out->w * p->zoom,
                  out->h * p->zoom};
    return out->w > 0;
}

/**
 * Forget what renderers know that the user has erased, here and in them.
 * @param b (Browser*)
 * @param site (Str) empty: all
 * @return (void)
 */
void browser_erased(Browser* b, Str site) {
    browser_mask_anew(b);
    far_forget(b, site);
}

/**
 * Tell whether an element fills the page of a tab.
 * @param p (Page*)
 * @return (bool)
 */
bool page_filled(Page* p) { return p && p->far ? p->far->state.fullscreen : page_fullscreen(p); }

/**
 * Wait until the picture of a page shows what has changed so far, for pictures of a window.
 * @param p (Page*)
 * @return (void)
 */
void page_settle(Page* p) {
    enum { TRIES = 20 };

    FmResult r = {0};
    for (int i = 0; i < TRIES && p && !p->dead && p->far && !p->hidden && !r.a; i++) {
        far_scene_look(p->far);
        p->needs_paint |= p->far->scene.pending;
        far_scene_taken(p->far);
        if (!far_call(p, (FmCall){.what = FAR_SETTLE}, &r, NULL, 2000))
            break;
    }
    for (size_t i = 0; p && !p->dead && p->far && i < p->frames.n; i++)
        page_settle(p->frames.p[i]);
}
