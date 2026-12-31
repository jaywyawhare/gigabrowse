#include "cosmetic.h"
#include "dev.h"
#include "edits.h"
#include "ext.h"
#include "scriptlets.h"
#include "standins.h"
#include "trouble.h"
#include "window_priv.h"

static struct {
    Browser* b;
    void (*tap)(void* ud, NetTap* q);
    DocumentHooks hooks;
} g_exts;

/**
 * Policy callback: add one to the head of the answer.
 * @param ud (void*) NetTap
 * @param csp (bool)
 * @param value (Str)
 * @return (void)
 */
static void policy_add(void* ud, bool csp, Str value) {
    NetTap* q = ud;
    header_edit(&q->answer, HEADER_APPEND,
                csp ? S("content-security-policy") : S("permissions-policy"), value);
}

/**
 * Tell whether a tab was opened by a page, has shown nothing yet, and is on its way to an ad.
 * @param t (const Tab*) or NULL
 * @param url (Str)
 * @return (bool)
 */
static bool is_popup_ad(const Tab* t, Str url) {
    const Str opener = t && t->opener ? str_c(t->opener) : S("");
    return opener.n && block_on(opener) && lists_ask(opener, url, S("popup")) > 0;
}

/**
 * Count a request that was refused, or that something stands in for.
 * @param p (Page*)
 * @param url (Str)
 * @return (void)
 */
static void note(Page* p, Str url) {
    Tab* t = tab_of_page(p);
    if (!t)
        return;
    block_note(t, url);
    if (t->win)
        win_dirty(t->win, DIRTY(L_CHROME));
}

/**
 * Let the lists decide about a request that is about to go out.
 * @param p (Page*) who asks, or the page that a document is for
 * @param q (NetTap*)
 * @return (void)
 */
static void lists_decide(Page* p, NetTap* q) {
    const bool main = str_eq(q->dest, S("document")) && !page_parent(p);
    const Str url   = q->url->href;
    const Str top   = main ? url : page_url(page_top(p))->href;
    Buf to          = {0};
    if (main && is_popup_ad(tab_of_page(p), url)) {
        q->cancel = true;
        trouble_blocked(tab_of_page(p), url);
        tab_unwanted(tab_of_page(p));
        return;
    }
    if (!block_on(top))
        return;
    q->sieve = edits_for(top, url, q->dest);
    if (!main && block_wants(top, url, q->dest)) {
        const Str name = lists_standin(top, url, q->dest);
        note(p, url);
        if (standin_file(name, &q->to))
            page_is_far(p) ? page_stand_in(p, url, name) : standin_note(p, url, name);
        else
            q->cancel = true;
        return;
    }
    if (str_eq(q->method, S("GET")) && lists_params(top, url, q->dest, &to)) {
        q->to = to;
        return;
    }
    buf_free(&to);
    if (main || str_eq(q->dest, S("iframe")))
        lists_policies(top, url, q->dest, policy_add, q);
}

/**
 * Let the lists decide about a request that is of a site but of no page: those of service workers,
 * beacons on their way to another address.
 * @param q (NetTap*)
 * @return (void)
 */
static void lists_decide_alone(NetTap* q) {
    const Str url = q->url->href;
    if (!str_starts(q->top, S("http")) || !block_on(q->top))
        return;
    q->sieve = edits_for(q->top, url, q->dest);
    if (q->mode == MODE_NAVIGATE || !block_wants(q->top, url, q->dest))
        return;
    q->cancel = !standin_file(lists_standin(q->top, url, q->dest), &q->to);
}

/**
 * NetTap: a request is on its way.
 * @param ud (void*) Browser
 * @param q (NetTap*)
 * @return (void)
 */
static void on_request(void* ud, NetTap* q) {
    Browser* b = ud;
    Page* p    = browser_page(b, q->from);
    if (q->stage == TAP_SEND && p && !page_parent(p) && str_eq(q->dest, S("document")))
        trouble_hop(tab_of_page(p), q->url->href);
    if (q->stage == TAP_SEND && p && page_url(page_top(p)))
        lists_decide(p, q);
    else if (q->stage == TAP_SEND && !p)
        lists_decide_alone(q);
    if (g_exts.tap && g_exts.b == b && !q->cancel && !q->to.n)
        g_exts.tap(NULL, q);
    dev_tap(b, q);
}

/**
 * DocumentHooks: something happened to a document.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @param phase (DocPhase)
 * @param doc (u32)
 * @param url (Str)
 * @return (void)
 */
static void on_phase(void* ud, Page* p, DocPhase phase, u32 doc, Str url) {
    dev_watch(ud, p, phase, doc, url);
    if (phase == DOC_BACK)
        return;
    cosmetic_phase(ud, p, phase, doc);
    if (g_exts.b == ud && g_exts.hooks.phase)
        g_exts.hooks.phase(NULL, p, phase, doc, url);
}

/**
 * DocumentHooks: a page wants to open a socket or send a beacon.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @param url (Str)
 * @param dest (Str)
 * @return (bool) true: it may not
 */
static bool on_socket(void* ud, Page* p, Str url, Str dest) {
    return g_exts.b == ud && g_exts.hooks.socket && g_exts.hooks.socket(NULL, p, url, dest);
}

/**
 * DocumentHooks: a page wants a connection in advance.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @param url (Str)
 * @return (bool) true: none is made
 */
static bool on_connect(void* ud, Page* p, Str url) {
    return g_exts.b == ud && g_exts.hooks.connect && g_exts.hooks.connect(NULL, p, url);
}

/**
 * DocumentHooks: tell whether an extension works in a document.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @return (bool)
 */
static bool in_use(void* ud, Page* p) {
    return dev_wanted(page_top(p)) ||
           (g_exts.b == ud && g_exts.hooks.in_use && g_exts.hooks.in_use(NULL, p));
}

/**
 * DocumentHooks: a script in the text of a page is about to run.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @param text (Str)
 * @return (bool) true: it does not
 */
static bool on_script(void* ud, Page* p, Str text) {
    UNUSED(ud);
    return scriptlets_refuse(page_document_id(p), text);
}

/**
 * DocumentHooks: what a page was to load does not come.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @param saved (bool)
 * @return (void)
 */
static void on_over(void* ud, Page* p, bool saved) {
    UNUSED(ud);
    dev_nav_over(p, saved);
}

/**
 * DocumentHooks: a renderer wants the rules for a document of a tab.
 * @param ud (void*) Browser
 * @param p (Page*) the tab
 * @param url (Str)
 * @param frame (bool)
 * @param out (Buf*)
 * @return (void)
 */
static void on_rules(void* ud, Page* p, Str url, bool frame, Buf* out) {
    if (g_exts.b == ud && g_exts.hooks.phase)
        buf_puts(out, S("x\n"));
    if (!frame && dev_wanted(p))
        buf_puts(out, S("t\n"));
    cosmetic_rules(p, url, frame, out);
}

/**
 * Listen to the requests and documents of a browser that was just made.
 * @param b (Browser*)
 * @return (void)
 */
void block_watch(Browser* b) {
    const DocumentHooks h = {.ud      = b,
                             .phase   = on_phase,
                             .socket  = on_socket,
                             .connect = on_connect,
                             .in_use  = in_use,
                             .script  = on_script,
                             .rules   = on_rules,
                             .frame   = dev_frame_is,
                             .over    = on_over};
    browser_set_document_hooks(b, &h);
    if (browser_net(b))
        net_set_tap(browser_net(b), on_request, b);
}

/**
 * Set what the extensions want to hear of the requests of the App at work.
 * @param tap (void (*)(void* ud, NetTap* q)) or NULL
 * @return (void)
 */
void block_ext_tap(void (*tap)(void* ud, NetTap* q)) {
    g_exts.b   = app.b;
    g_exts.tap = tap;
}

/**
 * Set what the extensions want to hear of the documents of the App at work.
 * @param h (const DocumentHooks*)
 * @return (void)
 */
void block_ext_hooks(const DocumentHooks* h) {
    g_exts.b     = app.b;
    g_exts.hooks = *h;
}
