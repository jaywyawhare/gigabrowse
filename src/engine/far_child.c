#include "far.h"
#include "picker.h"
#include "words.h"
#include "far_media.h"
#include "os.h"
#include <openssl/evp.h>
#include <time.h>

FarChild far_child;

enum { STEP_MS = 8, REST_MS = 1000, CALM_MS = 30000, ATTENDS_MS = 2000, SAVE_MAX = 70 << 20 };

/**
 * Find a page by its number.
 * @param number (u32)
 * @return (FarView*) or NULL
 */
FarView* far_view_of(u32 number) {
    for (size_t i = 0; i < far_child.views.n; i++)
        if (far_child.views.p[i]->number == number)
            return far_child.views.p[i];
    return NULL;
}

/**
 * Return what belongs to the tab of a page.
 * @param p (Page*) or a frame
 * @return (FarView*) or NULL
 */
FarView* far_view_at(Page* p) {
    const Page* top = p ? root_of(p) : NULL;
    for (size_t i = 0; top && i < far_child.views.n; i++)
        if (far_child.views.p[i]->p == top)
            return far_child.views.p[i];
    return NULL;
}

typedef struct Early {
    u32 number, w, h;
    IpcShm shared;
} Early;

static VEC(Early) early;

/**
 * Open memory to paint into, which has just come with a message and not after it, and keep it until
 * that message has its turn.
 * @param number (u32) of the page
 * @param m (const FmSurface*)
 * @return (void)
 */
static void take_surface(u32 number, const FmSurface* m) {
    Early e = {.number = number, .w = m->w, .h = m->h};
    if (!ipc_shm_open(&e.shared, &m->pixels, true) || e.shared.n < scene_map(m->w, m->h).all)
        return;
    vec_push(&early, e);
}

/**
 * Give a view the oldest memory that waits for it: what was said before it was sent is done then.
 * @param v (FarView*)
 * @return (void)
 */
static void use_surface(FarView* v) {
    for (size_t i = 0; i < early.n; i++)
        if (early.p[i].number == v->number) {
            far_painter_into(v, early.p[i].w, early.p[i].h, early.p[i].shared);
            vec_remove(&early, i);
            return;
        }
}

/**
 * Take over what comes with a handle, which is there with the message only, and what the answers of
 * the network behind it need.
 * @param in (const IpcIncoming*)
 * @return (bool) false: it is another message, or one that keeps its place among the others
 */
bool far_child_memory(const IpcIncoming* in) {
    if (in->id == FM_SURFACE) {
        take_surface(in->serial, in->body);
        return false;
    } else if (in->id == FM_MEDIA) {
        const IpcHandle h = ipc_claim(far_child.c);
        if (h != IPC_NO_HANDLE)
            far_media_join(h, ((const FmMedia*)in->body)->codecs);
    } else if (in->id == FM_CACHES) {
        const IpcHandle h = ipc_claim(far_child.c);
        if (h != IPC_NO_HANDLE)
            far_caches_join(h, ((const FmMedia*)in->body)->codecs != 0);
    } else if (in->id == FM_STAND_IN) {
        const FmStandIn* m = in->body;
        const FarView* v   = far_view_of(in->serial);
        if (v && v->p && far_child.host && far_child.host->stand_in)
            far_child.host->stand_in(v->p, m->url, m->name);
    } else {
        return false;
    }
    return true;
}

/**
 * PageHost.title.
 * @param ud (void*)
 * @param title (Str)
 * @return (void)
 */
static void h_title(void* ud, Str title) { far_child_tell(ud, FAR_TITLE, 0, title, S("")); }

/**
 * PageHost.status.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_status(void* ud, Str s) { far_child_tell(ud, FAR_STATUS, 0, s, S("")); }

/**
 * PageHost.tip.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void h_tip(void* ud, Str s) { far_child_tell(ud, FAR_TIP, 0, s, S("")); }

/**
 * PageHost.cursor.
 * @param ud (void*)
 * @param cursor (int)
 * @return (void)
 */
static void h_cursor(void* ud, int cursor) {
    ((FarView*)ud)->state.cursor = (u32)CLAMP(cursor, 0, 255);
}

/**
 * PageHost.loading.
 * @param ud (void*)
 * @param on (bool)
 * @param progress (f32)
 * @return (void)
 */
static void h_loading(void* ud, bool on, f32 progress) {
    ((FarView*)ud)->state.loading  = on;
    ((FarView*)ud)->state.progress = (u32)(CLAMP(progress, 0, 1) * 1000);
}

/**
 * PageHost.invalidate.
 * @param ud (void*)
 * @return (void)
 */
static void h_invalidate(void* ud) { ((FarView*)ud)->dirty = true; }

static const PageHost* host(void);

/**
 * PageHost.open.
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param foreground (bool)
 * @return (Page*) or NULL
 */
static Page* h_open(void* ud, Str url, Str target, bool foreground) {
    const FarView* from = ud;
    if (url.n) {
        far_child_tell(from, FAR_OPEN, foreground, url, target);
        return NULL;
    }
    FarView* v = xcalloc(1, sizeof *v);
    v->number  = FAR_MADE + ++far_child.made;
    PageHost h = *host();
    h.ud       = v;
    v->p       = page_new(far_child.b, &h, from->p->w, from->p->hgt, from->p->dpr);
    page_set_zoom(v->p, from->p->zoom);
    v->discreet = from->discreet;
    vec_push(&far_child.views, v);
    Buf hold = {0};
    far_child_send(from, FM_OPENED,
                   &(FmOpened){v->number, far_clean(str_sub(target, 0, 1024), &hold)});
    buf_free(&hold);
    return v->p;
}

/**
 * PageHost.close.
 * @param ud (void*)
 * @return (void)
 */
static void h_close(void* ud) { far_child_tell(ud, FAR_CLOSE, 0, S(""), S("")); }

/**
 * PageHost.console.
 * @param ud (void*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
static void h_console(void* ud, int level, Str text, Str file, int line) {
    far_child_tell(ud, FAR_CONSOLE, (u32)MAX(level, 0), str_sub(file, 0, 4096),
                   str_sub(text, 0, 32 << 10));
}

/**
 * PageHost.dialog: everything here waits for the answer, as it has to.
 * @param ud (void*)
 * @param kind (int)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @return (int)
 */
static int h_dialog(void* ud, int kind, Str msg, Str deflt, Buf* out) {
    if (((const FarView*)ud)->p->hidden)
        return 0;
    return far_child_ask(ud,
                         (FmAsk){.what = FAR_DIALOG,
                                 .n    = (u32)kind,
                                 .a    = str_sub(msg, 0, 32 << 10),
                                 .b    = str_sub(deflt, 0, 32 << 10)},
                         out);
}

/**
 * PageHost.download.
 * @param ud (void*)
 * @param url (Str)
 * @param name (Str)
 * @return (void)
 */
static void h_download(void* ud, Str url, Str name) {
    Buf body = {0}, type = {0}, data = {0};
    if (!str_starts(url, S("blob:")) && url.n < 64 << 10) {
        far_child_tell(ud, FAR_DOWNLOAD, 0, url, name);
    } else if (str_starts(url, S("data:"))) {
        far_child_tell(ud, FAR_SAVE, 0, name, url);
    } else if (net_blob(far_child.net, url, &body, &type) && body.n < SAVE_MAX) {
        buf_printf(&data, "data:" STR_FMT ";base64,",
                   STR_ARG(type.n ? buf_str(&type) : S("application/octet-stream")));
        const size_t at = data.n;
        buf_reserve(&data, body.n / 3 * 4 + 5);
        data.n = at + (size_t)EVP_EncodeBlock((u8*)data.p + at, (const u8*)body.p, (int)body.n);
        far_child_tell(ud, FAR_SAVE, 0, name.n ? name : S("download"), buf_str(&data));
    }
    buf_free(&body);
    buf_free(&type);
    buf_free(&data);
}

/**
 * PageHost.choose_file.
 * @param ud (void*)
 * @param e (Element*)
 * @return (void)
 */
static void h_choose_file(void* ud, Element* e) {
    if (far_child.host && far_child.host->choose && far_child.host->choose(((FarView*)ud)->p, e))
        return;
    Buf files = {0};
    if (far_child_ask(
            ud,
            (FmAsk){.what = FAR_FILES,
                    .n    = el_has(e, A_multiple) | (u32)el_has(e, ATOM("webkitdirectory")) << 1,
                    .a    = str_sub(el_get(e, A_accept), 0, 4096)},
            &files))
        far_files_get(buf_str(&files), ((FarView*)ud)->p, e);
    buf_free(&files);
}

/**
 * PageHost.favicon.
 * @param ud (void*)
 * @param s (const Surface*)
 * @return (void)
 */
static void h_favicon(void* ud, const Surface* s) {
    if (s->w > 1024 || s->h > 1024)
        return;
    Buf px = {0};
    for (int y = 0; y < s->h; y++)
        buf_put(&px, s->px + (size_t)y * (size_t)s->stride, (size_t)s->w * 4);
    const Str left = far_send_parts(far_child.c, buf_str(&px));
    far_child_send(ud, FM_ICON, &(FmIcon){(u32)s->w, (u32)s->h, left});
    buf_free(&px);
}

/**
 * PageHost.user_sheets.
 * @param ud (void*)
 * @param url (Str)
 * @param main (bool)
 * @param out (Sheet**)
 * @param max (int)
 * @return (int)
 */
static int h_user_sheets(void* ud, Str url, bool main, Sheet** out, int max) {
    Sheet* s = far_child.sheets[main ? FAR_SHEET_MAIN : FAR_SHEET_FRAMES];
    if (!s || !max || !str_starts(url, S("http")))
        return 0;
    out[0] = s;
    return 1;
}

/**
 * PageHost.common_sheet.
 * @param ud (void*)
 * @param url (Str)
 * @return (Sheet*) or NULL
 */
static Sheet* h_common_sheet(void* ud, Str url) {
    return str_starts(url, S("http")) ? far_child.sheets[FAR_SHEET_COMMON] : NULL;
}

/**
 * PageHost.clipboard.
 * @param ud (void*)
 * @param write (bool)
 * @param text (Buf*)
 * @return (bool)
 */
static bool h_clipboard(void* ud, bool write, Buf* text) {
    if (!write)
        return far_child_ask(ud, (FmAsk){.what = FAR_CLIPBOARD}, text);
    far_child_tell(ud, FAR_COPY, 0, S(""), buf_str(text));
    return true;
}

/**
 * PageHost.context_menu.
 * @param ud (void*)
 * @param i (const ContextInfo*)
 * @return (void)
 */
static void h_context(void* ud, const ContextInfo* i) {
    Buf hold = {0};
    far_child_send(ud, FM_CONTEXT,
                   &(FmContext){.x          = far_bits(i->x),
                                .y          = far_bits(i->y),
                                .editable   = i->editable,
                                .misspelled = i->misspelled.n > 0,
                                .table      = i->table,
                                .link       = str_sub(i->link, 0, 64 << 10),
                                .image      = str_sub(i->image, 0, 64 << 10),
                                .selection = far_clean(str_sub(i->selection, 0, 20 << 10), &hold)});
    buf_free(&hold);
}

/**
 * PageHost.discreet: the browser has said it for the page.
 * @param ud (void*)
 * @param url (Str)
 * @return (bool)
 */
static bool h_discreet(void* ud, Str url) { return ((FarView*)ud)->discreet; }

/**
 * PageHost.outside: the browser asks about it as it does for its own pages.
 * @param ud (void*)
 * @param by (Str)
 * @param url (Str)
 * @return (void)
 */
static void h_outside(void* ud, Str by, Str url) { far_child_tell(ud, FAR_OUTSIDE, 0, url, by); }

/**
 * PageHost.popup_refused.
 * @param ud (void*)
 * @param url (Str)
 * @return (void)
 */
static void h_refused(void* ud, Str url) { far_child_tell(ud, FAR_REFUSED, 0, url, S("")); }

/**
 * PageHost.print: the browser asks for the sheets while this waits.
 * @param ud (void*)
 * @param p (Page*)
 * @return (void)
 */
static void h_print(void* ud, Page* p) {
    if (p == ((const FarView*)ud)->p)
        far_child_ask(ud, (FmAsk){.what = FAR_PRINTED}, NULL);
}

/**
 * PageHost.permission.
 * @param ud (void*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
static PermState h_permission(void* ud, Str origin, Permission what) {
    Buf b = {0};
    far_child_ask(ud, (FmAsk){.what = FAR_PERMISSION, .n = what}, &b);
    const PermState is = b.n ? (PermState)(b.p[0] - '0') : PERM_BLOCK;
    buf_free(&b);
    return is;
}

/**
 * PageHost.ask.
 * @param ud (void*)
 * @param a (const PageAsk*)
 * @return (bool)
 */
static bool h_ask(void* ud, const PageAsk* a) {
    char ticket[16];
    snprintf(ticket, sizeof ticket, "%u", a->ticket);
    return far_child_ask(ud, (FmAsk){.what = FAR_REQUEST, .n = a->what, .a = str_c(ticket)}, NULL);
}

/**
 * PageHost.ask_over.
 * @param ud (void*)
 * @param ticket (u32)
 * @return (void)
 */
static void h_ask_over(void* ud, u32 ticket) {
    far_child_tell(ud, FAR_ASK_OVER, ticket, S(""), S(""));
}

/**
 * PageHost.locate.
 * @param ud (void*)
 * @param on (bool)
 * @return (void)
 */
static void h_locate(void* ud, bool on) { far_child_tell(ud, FAR_LOCATE, on, S(""), S("")); }

/**
 * PageHost.notify.
 * @param ud (void*)
 * @param n (const WebNotice*)
 * @return (bool)
 */
static bool h_notify(void* ud, const WebNotice* n) {
    Buf b = {0};
    char id[16];
    snprintf(id, sizeof id, "%u", n->id);
    buf_printf(&b, STR_FMT "\n" STR_FMT "\n" STR_FMT, STR_ARG(str_sub(n->tag, 0, 1024)),
               STR_ARG(str_sub(n->title, 0, 4096)), STR_ARG(str_sub(n->body, 0, 16384)));
    const bool shown =
        far_child_ask(ud,
                      (FmAsk){.what = FAR_NOTIFY,
                              .n    = n->silent | (u32)n->renotify << 1 | (u32)n->stay << 2,
                              .a    = str_c(id),
                              .b    = buf_str(&b)},
                      NULL);
    buf_free(&b);
    return shown;
}

/**
 * PageHost.notify_close.
 * @param ud (void*)
 * @param id (u32)
 * @return (void)
 */
static void h_notify_close(void* ud, u32 id) {
    far_child_tell(ud, FAR_NOTICE_OVER, id, S(""), S(""));
}

/**
 * PageHost.spell.
 * @param ud (void*)
 * @param ticket (u32)
 * @param text (Str)
 * @return (void)
 */
static void h_spell(void* ud, u32 ticket, Str text) {
    far_child_tell(ud, FAR_SPELL, ticket, S(""), text);
}

/**
 * PageHost.script_ran.
 * @param ud (void*)
 * @param p (Page*)
 * @param url (Str)
 * @return (void)
 */
static void h_script_ran(void* ud, Page* p, Str url) {
    if (far_child.host && far_child.host->script_ran)
        far_child.host->script_ran(p, url);
}

/**
 * Return the callbacks of pages; ud is to be a FarView.
 * @return (const PageHost*)
 */
static const PageHost* host(void) {
    static const PageHost all = {.title           = h_title,
                                 .favicon         = h_favicon,
                                 .status          = h_status,
                                 .tip             = h_tip,
                                 .cursor          = h_cursor,
                                 .loading         = h_loading,
                                 .invalidate      = h_invalidate,
                                 .open            = h_open,
                                 .close           = h_close,
                                 .console         = h_console,
                                 .dialog          = h_dialog,
                                 .choose_file     = h_choose_file,
                                 .download        = h_download,
                                 .clipboard       = h_clipboard,
                                 .context_menu    = h_context,
                                 .user_sheets     = h_user_sheets,
                                 .common_sheet    = h_common_sheet,
                                 .discreet        = h_discreet,
                                 .popup_refused   = h_refused,
                                 .print           = h_print,
                                 .login_sent      = far_login_sent,
                                 .fill_sent       = far_fill_sent,
                                 .permission      = h_permission,
                                 .ask             = h_ask,
                                 .ask_over        = h_ask_over,
                                 .locate          = h_locate,
                                 .notify          = h_notify,
                                 .notify_close    = h_notify_close,
                                 .media           = far_plays_tell,
                                 .script_ran      = h_script_ran,
                                 .spell           = h_spell,
                                 .outside         = h_outside,
                                 .pointer_lock    = far_pointer_lock,
                                 .pads            = far_pads,
                                 .rumble          = far_rumble,
                                 .storage_access  = far_storage_access,
                                 .say             = far_say,
                                 .pip             = far_pip,
                                 .devices         = far_devices,
                                 .record          = far_record,
                                 .protected_media = far_protected,
                                 .authn           = far_authn,
                                 .authn_cancel    = far_authn_cancel,
                                 .authn_signal    = far_authn_signal};
    return &all;
}

/**
 * Return the number of the document that a page has now, also in the middle of a step of it.
 * @param v (const FarView*)
 * @return (u32)
 */
u32 far_doc_now(const FarView* v) {
    return !v || !v->p ? 0 : v->p->v->id != v->view ? v->next_doc : v->doc;
}

/**
 * Tell whether another window has a hold of a page, or it of another one.
 * @param p (const Page*) a tab
 * @return (bool)
 */
static bool has_ties(const Page* p) {
    bool ties = p->opener != NULL;
    for (size_t i = 0; i < p->b->pages.n && !ties; i++)
        ties = p->b->pages.p[i]->opener && root_of(p->b->pages.p[i]->opener) == p;
    return ties;
}

/**
 * Browser.leave: have the browser take the tab to where a navigation of the page goes.
 * @param n (const Nav*)
 * @return (bool) false: it is to be done here
 */
static bool leave(const Nav* n) {
    if (str_eq(n->url, S("about:reader")) && n->p->h.build_page)
        return false;
    if (str_starts(n->url, S("about:blank")) || str_starts(n->url, S("blob:")) || n->has_html)
        return false;
    const Str body = far_send_parts(far_child.c, n->body);
    far_child_send(far_view_at(n->p), FM_GO,
                   &(FmGo){.url      = str_sub(n->url, 0, 128 << 10),
                           .method   = n->method,
                           .type     = str_sub(n->ctype, 0, 1024),
                           .referrer = str_sub(n->referrer, 0, 64 << 10),
                           .policy   = str_sub(n->policy, 0, 256),
                           .how      = n->mode == HIST_TRAVERSE ? HIST_REPLACE : n->mode,
                           .steps    = 1000,
                           .anew     = n->cache == CACHE_RELOAD,
                           .held     = has_ties(n->p),
                           .by_user  = n->by_user,
                           .doc      = far_doc_now(far_view_at(n->p)),
                           .sandbox  = n->p->sandbox,
                           .body     = body});
    return true;
}

/**
 * Browser.travel: the browser has the history of the tab.
 * @param p (Page*)
 * @param delta (int)
 * @return (void)
 */
static void travel(Page* p, int delta) {
    FarView* v = far_view_at(p);
    if (!v)
        return;
    v->go     = CLAMP(v->go + CLAMP(delta, -999, 999), -999, 999);
    v->go_doc = far_doc_now(v);
}

/**
 * Begin with the document that the browser has got for the page.
 * @param v (FarView*)
 * @param m (const FmStart*)
 * @param parts (Str)
 * @return (void)
 */
static void start(FarView* v, const FmStart* m, Str parts) {
    Page* p     = v->p;
    v->discreet = m->discreet;
    page_trail_erase(p);
    Entry* e = page_entry(p);
    if (m->name.n && !page_name(p).n)
        page_set_name(p, m->name);
    if (m->how == HIST_TRAVERSE || m->how == HIST_RELOAD) {
        e->sx = far_real(m->x);
        e->sy = far_real(m->y);
        set_own(&e->url, m->url);
        Buf forms = {0};
        buf_puts(&forms, parts);
        buf_puts(&forms, m->forms);
        set_own(&e->forms, buf_str(&forms));
        buf_free(&forms);
    }
    v->url.n = 0;
    buf_puts(&v->url, m->url);
    v->at              = 0;
    v->next_doc        = m->doc;
    v->view            = p->v->id;
    p->sandbox         = m->sandbox;
    p->mask_told       = m->mask;
    p->b->service_mask = m->services;
    nav_given(p, m->url, m->referrer, (HistMode)m->how, m->anew);
}

static void paint(FarView* v);

/**
 * Say that a page is about to be freed.
 * @param p (Page*) or NULL
 * @return (void)
 */
static void gone(Page* p) {
    if (p && far_child.host && far_child.host->gone)
        far_child.host->gone(p);
}

/**
 * Do what the browser calls for when a page goes to rest, or comes back.
 * @param v (FarView*)
 * @param q (const FmCall*)
 * @param text (Buf*)
 * @param r (FmResult*)
 * @return (bool) false: that is not what it wants
 */
static bool call_rest(FarView* v, const FmCall* q, Buf* text, FmResult* r) {
    Page* p = v->p;
    switch ((FarCall)q->what) {
    case FAR_REST:
        r->a = bfcache_lie_down(p);
        buf_puts(text, str_sub(page_name(p), 0, 4096));
        if (r->a == REST_YES)
            far_painter_drop(v);
        return true;
    case FAR_RESTED:
        r->a = bfcache_rested(p);
        return true;
    case FAR_WAKE:
        bfcache_rise(p);
        v->told  = (FmState){0};
        v->dirty = true;
        return true;
    default:
        return false;
    }
}

/**
 * Do what the browser calls for about spelling and the sheet of the user.
 * @param p (Page*)
 * @param q (const FmCall*)
 * @param all (Str)
 * @return (bool) false: that is not what it wants
 */
static bool call_spelling(Page* p, const FmCall* q, Str all) {
    switch ((FarCall)q->what) {
    case FAR_SPELLED:
        page_spelled(p, q->a, (const SpellSpan*)all.p, all.n / sizeof(SpellSpan));
        return true;
    case FAR_SPELL_AGAIN:
        page_spell_again(p);
        return true;
    case FAR_SPELL_FIX:
        page_spell_fix(p, all);
        return true;
    case FAR_RESTYLE:
        page_user_style_changed(p);
        return true;
    default:
        return false;
    }
}

/**
 * Do what the browser calls for about places, the pointer, controllers, passkeys and media.
 * @param v (FarView*)
 * @param q (const FmCall*)
 * @param all (Str)
 * @return (bool) false: that is not what it wants
 */
static bool call_powers(FarView* v, const FmCall* q, Str all) {
    Page* p = v->p;
    switch ((FarCall)q->what) {
    case FAR_PLAYER:
        page_media_do(p, (AvDo)q->a, (f64)far_real(q->b));
        return true;
    case FAR_LOCATED:
        if (all.n == sizeof(GeoFix)) {
            GeoFix fix;
            memcpy(&fix, all.p, sizeof fix);
            page_located(p, &fix);
        }
        return true;
    case FAR_UNFILL:
        page_leave_fullscreen(p);
        return true;
    case FAR_TAKE_POINTER:
        page_take_pointer(p);
        return true;
    case FAR_PADS_LOOK:
        v->pads_at = 0;
        page_pads_look(p);
        return true;
    case FAR_AUTHN_DONE:
        far_authn_answered(q->a, all);
        return true;
    case FAR_PIP_SIZE: {
        AvInfo info;
        Element* e = page_media(p, NULL);
        if (e && web_av_info(e, &info) && info.pip)
            web_av_pip_size(e, (int)MIN(q->a, 16384), (int)MIN(q->b, 16384));
        return true;
    }
    case FAR_UNRECORD:
        page_stop_capture(p, q->a);
        return true;
    default:
        return false;
    }
}

/**
 * Do what the browser calls for less often.
 * @param v (FarView*)
 * @param q (const FmCall*)
 * @param all (Str)
 * @param text (Buf*)
 * @param r (FmResult*)
 * @return (bool) false: that is not what it wants
 */
static bool call_others(FarView* v, const FmCall* q, Str all, Buf* text, FmResult* r) {
    return away_called(v, q, all, r) || call_rest(v, q, text, r) || call_spelling(v->p, q, all) ||
           call_powers(v, q, all);
}

/**
 * Do what the browser calls for: forms, printing, and what the user has said or done around the
 * page.
 * @param v (FarView*)
 * @param q (const FmCall*)
 * @param all (Str) the whole text of the call
 * @param text (Buf*) gets the text of the result
 * @param r (FmResult*)
 * @return (void)
 */
static void call_more(FarView* v, const FmCall* q, Str all, Buf* text, FmResult* r) {
    Page* p = v->p;
    switch ((FarCall)q->what) {
    case FAR_ANSWERED:
        page_answer(p, q->a, q->b);
        break;
    case FAR_PERMITS:
        page_permissions_changed(p);
        break;
    case FAR_TRAIL:
        page_trail_erase(p);
        v->at = history_at(p);
        break;
    case FAR_NOTICED:
        page_noticed(p, q->a, (NoticeEvent)q->b);
        break;
    case FAR_PICK: {
        PagePick k;
        Buf selector = {0};
        r->a         = page_pick(p, far_real(q->a), far_real(q->b), (int)q->c, &k, &selector);
        buf_put(text, &k, sizeof k);
        buf_puts(text, buf_str(&selector));
        buf_free(&selector);
        break;
    }
    case FAR_DRAG:
        r->a = far_dragged(p, q, all, &r->b, text);
        break;
    case FAR_LOGIN_AT ... FAR_FILL:
        r->a = far_fields_called(p, q, all, text);
        break;
    case FAR_PRINT:
        r->a = far_print_called(p, q, all, text);
        break;
    case FAR_READER:
        r->a = far_reader_called(v, q, all);
        break;
    case FAR_SHOT:
        r->a = far_shot_called(p, q, all, text);
        break;
    case FAR_STOP:
        page_stop(p);
        break;
    case FAR_HOST:
        if (far_child.host && far_child.host->called && q->a < HOST_TOPICS)
            far_child.host->called(p, (HostTopic)q->a, all, text);
        break;
    case FAR_TOUCH: {
        TouchInfo t;
        r->a = touch_unpack(all, &t) && page_touch(p, &t);
        break;
    }
    case FAR_SEL_ENDS: {
        Rect a, f;
        r->a = page_selection_ends(p, &a, &f);
        if (r->a) {
            buf_put(text, &a, sizeof a);
            buf_put(text, &f, sizeof f);
        }
        break;
    }
    case FAR_SELECT_TO:
        r->a = page_select_to(p, (int)q->a, far_real(q->b), far_real(q->c));
        break;
    case FAR_CURSOR:
        r->a = v->state.cursor;
        break;
    default:
        if (call_others(v, q, all, text, r))
            break;
        gone(p);
        far_painter_drop(v);
        if (!away_stays(v))
            page_free(p);
        v->p = NULL;
        break;
    }
}

/**
 * Do what the browser calls for and send back what it gives.
 * @param v (FarView*)
 * @param q (const FmCall*)
 * @param parts (Str)
 * @return (void)
 */
void far_child_call(FarView* v, const FmCall* q, Str parts) {
    Page* p    = v->p;
    FmResult r = {.number = q->number};
    Buf text = {0}, all = {0};
    buf_puts(&all, parts);
    buf_puts(&all, q->text);
    int index = 0;
    switch ((FarCall)q->what) {
    case FAR_EDIT:
        buf_putc(&all, 0);
        r.a = page_edit_command(p, all.p);
        break;
    case FAR_EVAL:
        page_eval(p, buf_str(&all), &text);
        break;
    case FAR_FIND:
        r.a = q->a & FAR_FIND_COUNT
                  ? (u32)page_find_look(p, buf_str(&all), q->a >> 1 & 1, &index)
                  : (u32)page_find(p, buf_str(&all), q->a & 1, q->a >> 1 & 1, &index);
        r.b = (u32)index;
        break;
    case FAR_FIND_CLEAR:
        page_find_clear(p);
        break;
    case FAR_TAB_OUT:
        r.a = page_tab_out(p, q->a);
        break;
    case FAR_TAB_IN:
        page_tab_in(p, q->a);
        break;
    case FAR_SCROLL_TO:
        page_scroll_to(p, far_real(q->a), far_real(q->b), q->c);
        break;
    case FAR_PLACE: {
        Rect at;
        r.a = page_spot(p, buf_str(&all), &at);
        buf_put(&text, &at, sizeof at);
        break;
    }
    case FAR_SETTLE:
        page_update_rendering(p);
        paint(v);
        r.a = !v->scene.sent && !v->dirty && !page_needs_paint(p);
        break;
    case FAR_KEY_TAKEN:
        r.a = page_key_taken(p);
        break;
    case FAR_FRAGMENT:
        nav_go(p, NULL, buf_str(&all), q->a ? HIST_REPLACE : HIST_PUSH);
        break;
    case FAR_MAY_LEAVE:
        r.a = page_may_leave(p);
        break;
    case FAR_FORMS: {
        Str forms = {0};
        f32 x, y;
        page_scroll_pos(p, &x, &y);
        r.a = far_bits(x);
        r.b = far_bits(y);
        formstate_text(p, &forms);
        buf_puts(&text, forms);
        drop_own(&forms);
        break;
    }
    default:
        call_more(v, q, buf_str(&all), &text, &r);
        break;
    }
    r.text = far_send_parts(far_child.c, buf_str(&text));
    far_child_send(v, FM_RESULT, &r);
    ipc_flush(far_child.c, 1000);
    buf_free(&text);
    buf_free(&all);
}

/**
 * Pass on what the mouse did.
 * @param p (Page*)
 * @param m (const FmMouse*)
 * @return (void)
 */
static void mouse(Page* p, const FmMouse* m) {
    far_child.event   = m->number;
    const MouseInfo i = {.x        = far_real(m->x),
                         .y        = far_real(m->y),
                         .dx       = far_real(m->dx),
                         .dy       = far_real(m->dy),
                         .wheel_x  = far_real(m->wheel_x),
                         .wheel_y  = far_real(m->wheel_y),
                         .screen_x = far_real(m->screen_x),
                         .screen_y = far_real(m->screen_y),
                         .button   = (int)m->button,
                         .buttons  = (int)m->buttons,
                         .detail   = (int)m->detail,
                         .ctrl     = m->mods & 1,
                         .shift    = m->mods >> 1 & 1,
                         .alt      = m->mods >> 2 & 1,
                         .meta     = m->mods >> 3 & 1};
    if (m->what == FAR_MOVE)
        page_mouse_move(p, &i);
    else if (m->what == FAR_WHEEL)
        page_wheel(p, &i);
    else if (m->what == FAR_LEAVE)
        page_mouse_leave(p);
    else
        page_mouse_button(p, &i, m->what == FAR_DOWN);
}

/**
 * Pass on a key.
 * @param p (Page*)
 * @param m (const FmKey*)
 * @return (void)
 */
static void key(Page* p, const FmKey* m) {
    page_key(p,
             &(KeyInfo){.key       = m->key,
                        .code      = m->code,
                        .keycode   = (int)m->keycode,
                        .ctrl      = m->mods & 1,
                        .shift     = m->mods >> 1 & 1,
                        .alt       = m->mods >> 2 & 1,
                        .meta      = m->mods >> 3 & 1,
                        .repeat    = m->mods >> 4 & 1,
                        .composing = m->mods >> 5 & 1},
             m->down);
}

/**
 * Write dates and speak as the browser does.
 * @param m (const FmView*)
 * @return (void)
 */
static void speak(const FmView* m) {
    snprintf(picker_habits.locale, sizeof picker_habits.locale, STR_FMT, STR_ARG(m->locale));
    if (str_eq(m->language, str_c(words_language()->tag)))
        return;
    words_here("en");
    words_use(m->language);
}

/**
 * Make a page look as the browser says; one with a new number is made.
 * @param number (u32)
 * @param m (const FmView*)
 * @return (void)
 */
static void look(u32 number, const FmView* m) {
    FarView* v    = far_view_of(number);
    const f32 dpr = far_real(m->dpr) > 0 ? far_real(m->dpr) : 1;
    speak(m);
    browser_set_comfort(far_child.b, m->less_motion, m->more_contrast);
    browser_spare(far_child.b, m->sparing);
    if (!v && number >= FAR_MADE)
        return;
    if (!v) {
        v          = xcalloc(1, sizeof *v);
        v->number  = number;
        PageHost h = *host();
        h.ud       = v;
        v->p       = away_back(number);
        if (v->p)
            v->p->h = h;
        else
            v->p = page_new(far_child.b, &h, (int)m->w, (int)m->h, dpr);
        vec_push(&far_child.views, v);
        away_view_made(v);
    }
    Page* p = v->p;
    page_resize(p, (int)m->w, (int)m->h, dpr);
    page_set_zoom(p, far_real(m->zoom));
    page_set_dark(p, m->dark);
    page_set_look(p, (PageLook){.text = far_real(m->text), .darken = m->darken});
    p->paced = m->paced;
    page_show(p, m->shown);
    page_focus(p, m->focused);
    if (!m->shown)
        far_painter_drop(v);
    v->dirty = true;
}

/**
 * Free a page that is over, with what belongs to it.
 * @param v (FarView*)
 * @return (void)
 */
static void forget(FarView* v) {
    gone(v->p);
    far_painter_drop(v);
    if (!away_stays(v))
        page_free(v->p);
    for (size_t i = 0; i < far_child.views.n; i++)
        if (far_child.views.p[i] == v) {
            vec_remove(&far_child.views, i);
            break;
        }
    canvas_sum_free(&v->shown);
    buf_free(&v->url);
    buf_free(&v->kin);
    free(v);
    away_view_gone();
}

/**
 * Take over a sheet for all documents that are to come.
 * @param m (const FmSheet*)
 * @param parts (Str)
 * @return (void)
 */
static void take_sheet(const FmSheet* m, Str parts) {
    Buf css    = {0};
    Sheet** at = &far_child.sheets[m->which];
    buf_puts(&css, parts);
    buf_puts(&css, m->css);
    if (*at)
        sheet_unref(*at);
    *at = css.n ? sheet_parse(buf_str(&css), S(""), ORIGIN_USER) : NULL;
    buf_free(&css);
}

/**
 * Begin: what all pages have in common.
 * @param m (const FmHello*)
 * @return (void)
 */
static void hello(const FmHello* m) {
    free(far_child.b->push);
    far_child.b->push = str_dupz(m->push);
    web_use_webgpu(m->webgpu);
    web_set_driven(m->driven);
    far_child.b->service_mask = m->mask;
    for (size_t i = 0; i < sizeof far_child.b->secret && 2 * i + 1 < m->secret.n; i++) {
        const char two[3]      = {m->secret.p[2 * i], m->secret.p[2 * i + 1], 0};
        far_child.b->secret[i] = (u8)strtoul(two, NULL, 16);
    }
}

/**
 * Do what a message says.
 * @param in (const IpcIncoming*)
 * @param parts (Str) what belongs before its block
 * @return (void)
 */
static void handle(const IpcIncoming* in, Str parts) {
    const void* m = in->body;
    if (in->id == FM_VIEW)
        look(in->serial, m);
    else if (in->id == FM_SHEET)
        take_sheet(m, parts);
    else if (in->id == FM_HELLO)
        hello(m);
    else if (in->id == FM_FORGET)
        web_site_data(far_child.b->rt, NULL, ((const FmForget*)m)->site, true);
    if (far_sw_asked(in, parts))
        return;
    if (in->id == FM_CALL && ((const FmCall*)m)->what == FAR_KIN_IS) {
        away_kin(parts, ((const FmCall*)m)->text);
        return;
    }
    if (in->id == FM_CALL && ((const FmCall*)m)->what == FAR_TIED) {
        away_tied(in->serial, m);
        return;
    }
    FarView* v = far_view_of(in->serial);
    if (!v || (!v->p && in->id != FM_CLOSE))
        return;
    switch ((FarMessage)in->id) {
    case FM_SURFACE:
        use_surface(v);
        break;
    case FM_CLOSE:
        forget(v);
        break;
    case FM_START:
        start(v, m, parts);
        break;
    case FM_HISTORY:
        history_to(v->p, (int)((const FmHistory*)m)->at);
        break;
    case FM_PAINTED:
        far_painter_waits(v);
        break;
    case FM_MOUSE:
        mouse(v->p, m);
        break;
    case FM_KEY:
        key(v->p, m);
        break;
    case FM_TEXT:
        page_insert_text(v->p, ((const FmText*)m)->text, ((const FmText*)m)->composing);
        break;
    case FM_CALL:
        far_child_call(v, m, parts);
        break;
    default:
        far_child_feed(in, parts);
        break;
    }
}

/**
 * Note where the user writes, for the window of an input method.
 * @param v (FarView*)
 * @return (void)
 */
static void note_caret(FarView* v) {
    Rect r          = {0};
    v->state.writes = page_focused(v->p) && page_caret_rect(v->p, &r);
    v->state.chosen = page_text_chosen(v->p);
    v->state.code   = v->state.writes && page_writes_code(v->p);
    v->state.types  = v->state.writes ? page_typing_kind(v->p) : PAGE_TYPES_LINES;
    v->state.x      = far_bits(r.x);
    v->state.y      = far_bits(r.y);
    v->state.w      = far_bits(r.w);
    v->state.h      = far_bits(r.h);
}

/**
 * Tell the browser what has changed about a page since it was told last.
 * @param v (FarView*)
 * @return (void)
 */
static void report(FarView* v) {
    far_dbs_send();
    away_report(v, false);
    Page* p       = v->p;
    const Str url = p->v->url.href;
    const f64 now = now_ms();
    const int at  = history_at(p);
    v->state.doc  = v->doc;
    if (str_starts(url, S("http")) && !p->v->initial &&
        (at != v->at || !str_eq(url, buf_str(&v->url)))) {
        for (int i = v->at + 1; i < at; i++) {
            const Str one = history_url(p, i);
            if (str_starts(one, S("http")))
                far_child_send(v, FM_ENTRY, &(FmEntry){.url = one, .at = (u32)i, .doc = v->doc});
        }
        v->at    = at;
        v->url.n = 0;
        buf_puts(&v->url, url);
        far_child_send(v, FM_ENTRY, &(FmEntry){.url = url, .at = (u32)at, .doc = v->doc});
    }
    if (v->go)
        far_child_send(
            v, FM_GO,
            &(FmGo){.how = HIST_TRAVERSE, .steps = (u32)(v->go + 1000), .doc = v->go_doc});
    v->go               = 0;
    v->state.typed      = page_typed(p);
    v->state.fullscreen = page_fullscreen(p);
    if (memcmp(&v->told, &v->state, sizeof v->told)) {
        v->told = v->state;
        far_child_send(v, FM_STATE, &v->told);
    }
    if (p->hidden && now >= v->attends_at) {
        const bool attends = !page_may_sleep(p);
        v->attends_at      = now + ATTENDS_MS;
        if (attends != v->attends)
            far_child_tell(v, FAR_ATTENDS, attends, S(""), S(""));
        v->attends = attends;
    }
}

/**
 * Paint what has changed, once the browser has taken the picture before.
 * @param v (FarView*)
 * @return (void)
 */
static void paint(FarView* v) {
    Page* p = v->p;
    if (!v->target.px || far_painter_waits(v) || !(v->dirty || page_needs_paint(p)) || p->hidden ||
        view_blocked(p->v))
        return;
    far_painter_paint(v);
    v->state.dark = page_is_dark(p);
    note_caret(v);
}

/**
 * Wait until a message comes, a thread of ours has something, or a page is due.
 * @return (void)
 */
static void rest(void) {
    static f64 longest = REST_MS;
    bool calm          = !far_dbs_threads();
    f64 due            = web_sw_wake(far_child.b);
    due = MIN(due,
              far_child.host && far_child.host->pump ? far_child.host->pump(now_ms()) : INFINITY);
    for (size_t i = 0; i < far_child.views.n; i++) {
        Page* p = far_child.views.p[i]->p;
        if (p && p->v->resting)
            continue;
        due = MIN(due, MIN(page_next_wake(p), far_painter_wake(far_child.views.p[i])));
        calm &= !p || p->hidden;
    }
    longest = calm && due > now_ms() + longest ? MIN(longest * 2, CALM_MS) : REST_MS;
    due     = MIN(due, now_ms() + longest);
    due -= now_ms();
    const int both[] = {(int)ipc_waits(far_child.c), net_fd(far_child.net)};
    if (due > 0 && ipc_flush(far_child.c, 0) && !far_child.waiting.n && !ipc_holds(far_child.c))
        os_bells_wait(both, 2, CLAMP(ceil(due), 1, CALM_MS));
}

/**
 * Tell whether a message ends the document that is shown, or is about to.
 * @param in (const IpcIncoming*)
 * @return (bool)
 */
bool far_child_leaving(const IpcIncoming* in) {
    const u32 call = in->id == FM_CALL ? ((const FmCall*)in->body)->what : FAR_CALLS;
    return in->id == FM_CLOSE || in->id == FM_START || call == FAR_LEAVE_PAGE ||
           call == FAR_MAY_LEAVE;
}

/**
 * BrowserConfig.waiting: what the user has done while a script keeps everything here waiting.
 * @return (int) WAITS_
 */
static int waiting(void) {
    int is = WAITS_NOT;
    far_child_pump(0);
    for (size_t i = 0; i < far_child.waiting.n; i++) {
        const IpcIncoming* in = far_child.waiting.p[i].in;
        if (far_child_leaving(in))
            return WAITS_TO_LEAVE;
        if (in->id == FM_KEY || in->id == FM_TEXT || in->id == FM_CALL ||
            (in->id == FM_MOUSE && ((const FmMouse*)in->body)->what != FAR_MOVE))
            is = WAITS;
    }
    return far_child.over ? WAITS_TO_LEAVE : is;
}

/**
 * Give every page some time.
 * @return (void)
 */
static void step_all(void) {
    for (size_t i = 0; i < far_child.views.n; i++) {
        FarView* v = far_child.views.p[i];
        if (!v->p || v->p->v->resting)
            continue;
        far_painter_beat(v);
        page_step(v->p, STEP_MS);
        if (!v->p)
            continue;
        v->doc = far_doc_now(v);
        if (!far_painter_holds(v))
            paint(v);
        report(v);
        if (far_child.host && far_child.host->turned)
            far_child.host->turned(v->p);
    }
}

/**
 * Set what else the program of this renderer does in documents.
 * @param h (const RendererHost*)
 * @return (void)
 */
void renderer_host(const RendererHost* h) { far_child.host = h; }

/**
 * Ask the browser for the rules about a document that begins.
 * @param p (Page*) a tab or a frame
 * @param url (Str)
 * @param out (Buf*)
 * @return (void)
 */
void page_rules(Page* p, Str url, Buf* out) {
    const FarView* v = far_view_at(p);
    if (v)
        far_child_ask(v, (FmAsk){.what = FAR_RULES, .n = p->parent != NULL, .a = url}, out);
}

/**
 * Be a renderer until the browser is gone.
 * @param c (IpcChannel*)
 * @return (void)
 */
void renderer_run(IpcChannel* c) {
    static NetElsewhere net;
    net         = far_net();
    far_child.c = c;
    sb_fonts_install(c, FM_FONT_ASK, FM_FONT_GIVE);
    far_child.b = browser_new(&(BrowserConfig){.gpc = true, .elsewhere = &net, .waiting = waiting});
    far_child.net = browser_net(far_child.b);
    far_dbs_install();
    web_sealed();
    far_sw_install();
    if (far_child.host) {
        DocumentHooks h = far_child.host->hooks;
        h.ud            = far_child.b;
        browser_set_document_hooks(far_child.b, &h);
    }
    far_child.b->leave  = leave;
    far_child.b->travel = travel;
    away_install();
    while (far_child_pump(0)) {
        while (far_child.waiting.n && !far_child.over) {
            FarWaiting w = far_child.waiting.p[0];
            vec_remove(&far_child.waiting, 0);
            handle(w.in, buf_str(&w.parts));
            buf_free(&w.parts);
            free(w.in);
        }
        if (far_child.over)
            break;
        far_dbs_send();
        browser_service_step(far_child.b);
        web_wires_turn();
        step_all();
        rest();
    }
}

/**
 * Read outside the sandbox what the engine asks the system for at its first use.
 * @return (void)
 */
void renderer_before(void) {
    pdffile_before();
    os_cpus();
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    js_eval(cx, S("new Date(0).getHours() + new Date(0).toLocaleString()"), S("before"), 1,
            JS_EVAL_SCRIPT);
    js_context_free(cx);
    js_runtime_free(rt);
    struct tm t;
    char text[32];
    gmtime_r(&(time_t){0}, &t);
    strftime(text, sizeof text, "%a %b", &t);
    js_zones_elsewhere(far_zone_file);
}
