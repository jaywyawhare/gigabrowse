#include "dress.h"
#include "translate.h"
#include "reader_page.h"
#include "scriptlets.h"
#include "standins.h"
#include "shell.h"
#include "webax_far.h"
#include "ext_far.h"
#include "dev_far.h"
#include "export.h"
#include "keep_far.h"
#include <math.h>

static Browser* g_browser;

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
    const Str of = phase == DOC_STARTED && !page_failed(p) ? dress_address(p) : S("");
    bool wanted = false, tools = false;
    if (of.n) {
        Buf text = {0};
        DressRules r;
        page_rules(p, of, &text);
        dress_rules_get(buf_str(&text), &r);
        wanted = r.scripts;
        tools  = r.tools;
        dress_begin(NULL, ud, p, doc, &r);
        if (r.sheet)
            sheet_unref(r.sheet);
        dress_rules_free(&r);
        buf_free(&text);
    }
    dress_phase(ud, p, phase, doc);
    reader_far_phase(ud, p, phase, doc);
    g_browser = ud;
    dev_there_phase(p, phase, doc, url, tools);
    ext_there_phase(p, phase, doc, wanted);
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
 * DocumentHooks: tell whether an extension works in a document, so that it cannot rest.
 * @param ud (void*) Browser
 * @param p (Page*)
 * @return (bool)
 */
static bool in_use(void* ud, Page* p) {
    UNUSED(ud);
    return ext_there_in_use(p) || dev_there_in_use(p);
}

/**
 * RendererHost.pump.
 * @param now (f64)
 * @return (f64)
 */
static f64 pump(f64 now) {
    const f64 due = dress_pump(NULL, now);
    const f64 ext = g_browser ? ext_there_pump(g_browser, now) : INFINITY;
    return MIN(MIN(due, ext), MIN(reader_far_pump(now), dev_there_pump(now)));
}

/**
 * RendererHost.gone.
 * @param p (Page*)
 * @return (void)
 */
static void gone(Page* p) {
    reader_far_gone(p);
    webax_gone(p);
    dev_there_gone(p);
}

/**
 * RendererHost.called: the browser wants something done.
 * @param p (Page*)
 * @param what (HostTopic)
 * @param bytes (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void called(Page* p, HostTopic what, Str bytes, Buf* out) {
    if (what == HOST_AX)
        webax_answer(p, bytes, out);
    else if (what == HOST_EXT)
        ext_there_called(p, bytes);
    else if (what == HOST_DEV)
        dev_there_called(p, bytes);
    else if (what == HOST_EXPORT)
        export_asked(p, bytes);
    else if (what == HOST_KEEP)
        keep_far_asked(p, bytes);
    else if (what == HOST_TRANSLATE)
        translate_page(p, bytes, out);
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
    if (page_parent(p))
        dev_nav_over(p, saved);
}

/**
 * RendererHost.turned.
 * @param p (Page*)
 * @return (void)
 */
static void turned(Page* p) {
    webax_news(p);
    dev_there_turned(p);
}

const RendererHost dress_host = {.hooks         = {.phase  = on_phase,
                                                   .script = on_script,
                                                   .in_use = in_use,
                                                   .frame  = dev_frame_is,
                                                   .over   = on_over},
                                 .script_ran    = standin_ran,
                                 .stand_in      = standin_note,
                                 .pump          = pump,
                                 .reader        = reader_far_do,
                                 .reader_build  = reader_far_build,
                                 .reader_follow = reader_far_follow,
                                 .gone          = gone,
                                 .called        = called,
                                 .turned        = turned,
                                 .choose        = dev_choose};
