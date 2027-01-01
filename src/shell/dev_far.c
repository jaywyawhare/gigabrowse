#include "dev_far.h"
#include <stdio.h>

enum { VALUES_MAX = 8000000, NAME_MAX_ = 64, FRAMES_MAX = 4096, TOOL_MS = 1500, LINE_MS = 250 };

typedef struct Pending {
    int tab, session, echo;
    f64 id;
    bool early;
} Pending;

typedef struct FarFrame {
    int tab;
    u32 frame;
    u64 loader;
} FarFrame;

static VEC(Pending) g_pending;
static VEC(FarFrame) g_frames;
static VEC(int) g_touched;
static VEC(int) g_far;
static int g_paused, g_echoes;
static bool g_acts;

/**
 * Take a number out of a list.
 * @param l (int*)
 * @param n (size_t*)
 * @param x (int)
 * @return (bool) it was there
 */
static bool take_out(int* l, size_t* n, int x) {
    size_t kept = 0;
    for (size_t i = 0; i < *n; i++)
        if (l[i] != x)
            l[kept++] = l[i];
    const bool was = kept < *n;
    *n             = kept;
    return was;
}

/**
 * Append all sessions about a tab for its renderer.
 * @param t (const Tab*)
 * @param loader (u64)
 * @param out (Pack*)
 * @return (void)
 */
static void put_state(const Tab* t, u64 loader, Pack* out) {
    enum { FIRSTS = 2039, ROOM = 1 << 20 };

    VEC(DevPart) parts = {0};
    const u32 place    = (u32)page_process(t->page);
    EACH_SESSION(s)
    if (s->kind == DEV_TARGET && s->tab == t->id && !s->client->gone)
        vec_push(&parts, (DevPart){s->serial, s->on, s->client->ours, s});
    DevState x = {.tab    = t->id,
                  .first  = (int)(place % FIRSTS + 1) * ROOM,
                  .place  = place,
                  .loader = loader,
                  .n      = (u32)parts.n,
                  .p      = parts.p};
    dev_pack_state(out, &x);
    page_join_frames(t->page, parts.n > 0);
    vec_free(&parts);
}

/**
 * Send bytes to the renderer of a tab.
 * @param t (Tab*)
 * @param b (Buf*) freed
 * @param ms (int) how long to wait until it has seen to them, 0: not at all
 * @return (void)
 */
static void post(Tab* t, Buf* b, int ms) {
    Buf none = {0};
    PG(page_host_wait(t->page, HOST_DEV, buf_str(b), g_acts, ms, ms ? &none : NULL));
    buf_free(&none);
    buf_free(b);
}

/**
 * Note that the renderer of a tab does not know its sessions as they are.
 * @param tab (int)
 * @return (void)
 */
void dev_far_touch(int tab) {
    take_out(g_touched.p, &g_touched.n, tab);
    vec_push(&g_touched, tab);
}

/**
 * Tell the renderers about sessions that are not as they know them.
 * @return (void)
 */
void dev_far_pump(void) {
    while (g_touched.n) {
        Tab* t = dev_tab(vec_pop(&g_touched));
        if (!t || !page_is_far(t->page))
            continue;
        Buf b  = {0};
        Pack p = {.out = &b};
        pack_u32(&p, DEV_STATE, UINT32_MAX);
        put_state(t, 0, &p);
        post(t, &b, 0);
    }
}

/**
 * Tell whether a call is about documents.
 * @param c (const DevCall*)
 * @param method (Str)
 * @return (bool)
 */
static bool is_theirs(const DevCall* c, Str method) {
    static const char* const domains[] = {"Runtime.",   "DOM.",          "CSS.",
                                          "Debugger.",  "DOMDebugger.",  "DOMStorage.",
                                          "IndexedDB.", "CacheStorage.", "ServiceWorker.",
                                          "Profiler.",  "Accessibility."};
    static const char* const pages[]   = {
        "Page.getFrameTree",       "Page.getResourceTree",           "Page.createIsolatedWorld",
        "Page.setDocumentContent", "Page.setLifecycleEventsEnabled", "Page.getLayoutMetrics",
        "Performance.getMetrics",  "HeapProfiler.collectGarbage",    "HeapProfiler.getClassCounts",
        "Overlay.highlightNode",   "Overlay.hideHighlight"};
    if (str_eq(method, S("Runtime.runIfWaitingForDebugger")))
        return false;
    for (size_t i = 0; i < ARRAY_LEN(domains); i++)
        if (str_starts(method, str_c(domains[i])))
            return true;
    for (size_t i = 0; i < ARRAY_LEN(pages); i++)
        if (str_eq(method, str_c(pages[i])))
            return true;
    const Str frame = json_text(c->p, "frameId");
    Buf own         = {0};
    dev_target_id(DEV_TARGET, c->t->id, &own);
    const bool inner =
        str_eq(method, S("Page.navigate")) && frame.n && !str_eq(frame, buf_str(&own));
    buf_free(&own);
    return inner;
}

/**
 * Keep up with what a call changes about its session, for the next renderer.
 * @param c (DevCall*)
 * @param method (Str)
 * @return (void)
 */
static void follow(DevCall* c, Str method) {
    static const struct {
        const char* domain;
        u32 bit;
    } domains[] = {{"Runtime.", DEV_RUNTIME},
                   {"DOM.", DEV_DOM},
                   {"CSS.", DEV_CSS},
                   {"Debugger.", DEV_DEBUG},
                   {"DOMStorage.", DEV_STORE}};

    DevSession* s = c->s;
    for (size_t i = 0; i < ARRAY_LEN(domains); i++) {
        const Str name = str_c(domains[i].domain);
        if (!str_starts(method, name))
            continue;
        const Str what = str_sub(method, name.n, method.n);
        if (str_eq(what, S("enable")) || str_eq(what, S("getDocument")))
            s->on |= domains[i].bit;
        else if (str_eq(what, S("disable")))
            s->on &= ~domains[i].bit;
    }
    if (str_eq(method, S("Page.setLifecycleEventsEnabled")))
        s->on = json_true(c->p, "enabled") ? s->on | DEV_LIFE : s->on & ~(u32)DEV_LIFE;
    const Str name = json_text(c->p, "name");
    if (str_eq(method, S("Runtime.addBinding")))
        vec_push(&s->bindings, str_dupz(name));
    else if (str_eq(method, S("Runtime.removeBinding")))
        for (size_t i = s->bindings.n; i-- > 0;)
            if (str_eq(str_c(s->bindings.p[i]), name)) {
                free(s->bindings.p[i]);
                vec_remove(&s->bindings, i);
            }
}

/**
 * Tell whether a call is done here and in the renderer.
 * @param method (Str)
 * @return (bool)
 */
static bool is_both(Str method) {
    for (const DevMethod* m = dev_emulate_methods; m->name; m++)
        if (str_eq(method, str_c(m->name)))
            return true;
    return false;
}

/**
 * Read the files that a tool gives a page: a renderer cannot open any.
 * @param c (const DevCall*)
 * @param out (Buf*)
 * @return (void)
 */
static void read_files(const DevCall* c, Buf* out) {
    const Json* l  = json_get(c->p, "files");
    VEC(Str) paths = {0};
    for (const Json* f = l ? l->child : NULL; f; f = f->next)
        vec_push(&paths, f->text);
    page_files_pack(paths.p, (int)paths.n, out);
    vec_free(&paths);
}

/**
 * Send a message of a tool on to the renderer of its tab.
 * @param c (const DevCall*)
 * @param method (Str)
 * @param ms (int) as in post
 * @return (void)
 */
static void hand_on(const DevCall* c, Str method, int ms) {
    Buf b      = {0};
    Pack p     = {.out = &b};
    int serial = c->s->serial;
    Str text   = c->text;
    Buf files  = {0};
    pack_u32(&p, DEV_CALL, UINT32_MAX);
    dev_pack_call(&p, &serial, &text);
    if (str_eq(method, S("DOM.setFileInputFiles")))
        read_files(c, &files);
    Str all = buf_str(&files);
    pack_bytes(&p, &all);
    g_acts = json_true(c->p, "userGesture");
    post(c->t, &b, ms);
    g_acts = false;
    buf_free(&files);
}

/**
 * Have the renderer of a tab point out the element at a place.
 * @param t (Tab*)
 * @param at (const Point*) in CSS px of the view; NULL: nothing is pointed out any more
 * @return (void)
 */
void dev_far_pick(Tab* t, const Point* at) {
    Buf b  = {0};
    Pack p = {.out = &b};
    pack_u32(&p, DEV_PICK, UINT32_MAX);
    pack_u32(&p, at != NULL, 1);
    pack_f32(&p, at ? at->x : 0);
    pack_f32(&p, at ? at->y : 0);
    post(t, &b, 0);
}

/**
 * Have the renderer of a tab say where the stops of the Tab key are, or no more.
 * @param t (Tab*)
 * @param on (bool)
 * @return (void)
 */
void dev_far_stops(Tab* t, bool on) {
    Buf b  = {0};
    Pack p = {.out = &b};
    pack_u32(&p, DEV_STOPS, UINT32_MAX);
    pack_u32(&p, on, 1);
    post(t, &b, 0);
}

/**
 * DevSide.elsewhere: what is about the document of a page that is in a renderer is done there. Our
 * own inspector waits for the answer, for a moment; a later one reaches it all the same.
 * @param c (DevCall*)
 * @param method (Str)
 * @return (bool) false: it is to be done here
 */
bool dev_far_call(DevCall* c, Str method) {
    if (!c->t || !page_is_far(c->t->page))
        return false;
    if (!is_theirs(c, method))
        return false;
    if (str_eq(method, S("Page.getFrameTree")) && dev_net_holds(c->t->id))
        return false;
    const int ms = !c->s->client->ours ? 0 : json_true(c->p, "replMode") ? LINE_MS : TOOL_MS;
    if (str_starts(method, S("Overlay.")))
        dev_overlay_take(c, str_eq(method, S("Overlay.highlightNode")));
    dev_far_pump();
    vec_push(&g_pending,
             (Pending){.tab     = c->t->id,
                       .session = c->s->serial,
                       .id      = c->id,
                       .early = str_eq(method, S("Runtime.enable")) && !(c->s->on & DEV_RUNTIME)});
    follow(c, method);
    c->later = true;
    hand_on(c, method, ms);
    return true;
}

/**
 * Tell whether a call counts for documents to come, in whatever process they are.
 * @param method (Str)
 * @return (bool)
 */
static bool is_sticky(Str method) {
    if (is_both(method))
        return true;
    static const char* const all[] = {"Debugger.enable",
                                      "Debugger.setBreakpointByUrl",
                                      "Debugger.setPauseOnExceptions",
                                      "Debugger.setBreakpointsActive",
                                      "Debugger.setSkipAllPauses",
                                      "Profiler.start"};
    for (size_t i = 0; i < ARRAY_LEN(all); i++)
        if (str_eq(method, str_c(all[i])))
            return true;
    return false;
}

/**
 * Forget sticky calls of a session: those of a method, or all of the debugger.
 * @param s (DevSession*)
 * @param what (Str) a part of the message
 * @return (void)
 */
static void unstick(DevSession* s, Str what) {
    for (size_t i = s->sticky.n; i-- > 0;)
        if (str_find(str_c(s->sticky.p[i]), what) >= 0) {
            free(s->sticky.p[i]);
            vec_remove(&s->sticky, i);
        }
}

/**
 * DevSide.after: a call went well, or is on its way to a renderer.
 * @param c (DevCall*)
 * @param method (Str)
 * @return (void)
 */
void dev_far_after(DevCall* c, Str method) {
    DevSession* s = c->s;
    if (is_sticky(method)) {
        Buf name = {0};
        dev_put(&name, "%s", method);
        if (!str_eq(method, S("Debugger.setBreakpointByUrl")))
            unstick(s, buf_str(&name));
        vec_push(&s->sticky, str_dupz(c->text));
        buf_free(&name);
    } else if (str_eq(method, S("Debugger.disable"))) {
        unstick(s, S("\"Debugger."));
    } else if (str_eq(method, S("Profiler.stop"))) {
        unstick(s, S("\"Profiler."));
    } else if (str_eq(method, S("Debugger.removeBreakpoint"))) {
        dev_break_unstick(s, json_text(c->p, "breakpointId"));
    }
    if (!c->t || !page_is_far(c->t->page))
        return;
    if (is_both(method) || (str_eq(method, S("Page.addScriptToEvaluateOnNewDocument")) &&
                            json_true(c->p, "runImmediately"))) {
        dev_far_pump();
        hand_on(c, method, 0);
    }
    if (!c->later && (str_starts(method, S("Page.")) || str_starts(method, S("Log.")) ||
                      str_starts(method, S("Network."))))
        dev_far_touch(c->t->id);
    if (!str_starts(method, S("Input.")) || c->later || is_both(method))
        return;
    g_echoes = g_echoes % INT32_MAX + 1;
    vec_push(&g_pending,
             (Pending){.tab = c->t->id, .session = s->serial, .id = c->id, .echo = g_echoes});
    c->later = true;
    Buf b    = {0};
    Pack p   = {.out = &b};
    pack_u32(&p, DEV_ECHO, UINT32_MAX);
    pack_u32(&p, (u32)g_echoes, INT32_MAX);
    post(c->t, &b, 0);
}

/**
 * Tell a session what its page wrote to the console before, and which context that was.
 * @param s (DevSession*)
 * @param t (const Tab*)
 * @return (void)
 */
void dev_far_early(DevSession* s, const Tab* t) {
    if (s->main)
        dev_early(s, t, s->main);
}

/**
 * Give a tool the answer of a renderer, if it was asked.
 * @param s (DevSession*)
 * @param t (const Tab*)
 * @param m (const Json*)
 * @return (void)
 */
static void answered(DevSession* s, const Tab* t, const Json* m) {
    const f64 id = json_num(m, "id", -1);
    for (size_t i = 0; i < g_pending.n; i++) {
        const Pending x = g_pending.p[i];
        if (x.session != s->serial || x.id != id || x.echo)
            continue;
        vec_remove(&g_pending, i);
        const Json *result = json_get(m, "result"), *error = json_get(m, "error");
        if (x.early)
            dev_far_early(s, t);
        if (result && result->type == JSON_OBJECT)
            dev_answer(s, id, result->raw, S(""), 0);
        else
            dev_answer(s, id, S(""),
                       json_text(error, "message").n ? json_text(error, "message")
                                                     : S("Internal error"),
                       (int)CLAMP(json_num(error, "code", -32000), -32999, -1));
        return;
    }
}

/**
 * Tell whether an event is one that a renderer may send.
 * @param method (Str)
 * @return (bool)
 */
static bool may_say(Str method) {
    static const char* const known[] = {
        "Runtime.",
        "DOM.",
        "CSS.",
        "Debugger.",
        "DOMStorage.storageChanged",
        "Network.webSocket",
        "Input.dragIntercepted",
        "Page.frame",
        "Page.lifecycleEvent",
        "Page.domContentEventFired",
        "Page.loadEventFired",
        "Page.fileChooserOpened",
        "Page.navigatedWithinDocument",
    };
    for (size_t i = 0; i < method.n; i++)
        if (!ch_alpha(method.p[i]) && method.p[i] != '.')
            return false;
    for (size_t i = 0; method.n < NAME_MAX_ && i < ARRAY_LEN(known); i++)
        if (str_starts(method, str_c(known[i])))
            return true;
    return false;
}

/**
 * Pass an event of a renderer on.
 * @param s (DevSession*)
 * @param t (Tab*)
 * @param method (Str)
 * @param p (const Json*) its params
 * @return (void)
 */
static void event(DevSession* s, Tab* t, Str method, const Json* p) {
    char name[NAME_MAX_];
    if (!may_say(method) || !p || p->type != JSON_OBJECT)
        return;
    snprintf(name, sizeof name, STR_FMT, STR_ARG(method));
    if (str_eq(method, S("Runtime.executionContextCreated"))) {
        const Json *c = json_get(p, "context"), *aux = json_get(c, "auxData");
        Buf own = {0};
        dev_target_id(DEV_TARGET, t->id, &own);
        if (json_true(aux, "isDefault") && str_eq(json_text(aux, "frameId"), buf_str(&own)))
            s->main = (int)CLAMP(json_num(c, "id", 0), 0, INT32_MAX);
        buf_free(&own);
    } else if (str_eq(method, S("Debugger.paused"))) {
        g_paused = t->id;
        if (!s->client->ours)
            dev_say_stopped(t);
    } else if (str_eq(method, S("Debugger.resumed")) && g_paused == t->id) {
        g_paused = 0;
    }
    dev_emit_to(s, name, p->raw);
}

/**
 * Take a message for a tool.
 * @param t (Tab*) the one that the renderer speaks for
 * @param serial (int) of a session
 * @param json (Str)
 * @return (void)
 */
static void says(Tab* t, int serial, Str json) {
    DevSession* s = dev_session_by(serial);
    if (!s || s->kind != DEV_TARGET || s->tab != t->id || !utf8_valid(json))
        return;
    Arena a       = {0};
    const Json* m = json_parse_most(&a, json, VALUES_MAX);
    if (m && m->type == JSON_OBJECT) {
        dev.depth++;
        const Str method = json_text(m, "method");
        if (method.n)
            event(s, t, method, json_get(m, "params"));
        else
            answered(s, t, m);
        dev.depth--;
    }
    arena_free(&a);
}

/**
 * A renderer has done all that was sent before an echo: answer the input before it.
 * @param t (const Tab*)
 * @param echo (int)
 * @return (void)
 */
static void echoed(const Tab* t, int echo) {
    for (size_t i = 0; echo && i < g_pending.n; i++) {
        const Pending x = g_pending.p[i];
        if (x.echo != echo || x.tab != t->id)
            continue;
        vec_remove(&g_pending, i);
        DevSession* s = dev_session_by(x.session);
        if (s)
            dev_answer(s, x.id, S(""), S(""), 0);
        return;
    }
}

/**
 * Give the document of a tab its number and answer who waits for it; its renderer gets the
 * sessions.
 * @param t (Tab*)
 * @param out (Buf*)
 * @return (void)
 */
static void begins(Tab* t, Buf* out) {
    Page* p = t->page;
    dev_far_over(t);
    vec_push(&g_far, t->id);
    for (size_t i = dev.docs.n; i-- > 0;)
        if (dev.docs.p[i].page == page_serial(p) && dev.docs.p[i].doc != page_document_id(p))
            vec_remove(&dev.docs, i);
    DevDoc* d        = dev_doc(p);
    const u64 loader = dev_coming(p, 0);
    d->loader        = loader ? loader : d->loader;
    const u64 number = d->loader;
    dev_arrived(p);
    take_out(g_touched.p, &g_touched.n, t->id);
    put_state(t, number, &(Pack){.out = out});
}

/**
 * Return the number of the document in a frame of a page that is in a renderer.
 * @param t (Tab*)
 * @param frame (u32) its page_serial there, 0: the page itself
 * @param anew (bool) it has just begun
 * @return (u64)
 */
u64 dev_far_loader(Tab* t, u32 frame, bool anew) {
    if (!frame)
        return dev_doc(t->page)->loader;
    FarFrame* f = NULL;
    for (size_t i = 0; i < g_frames.n && !f; i++)
        f = g_frames.p[i].tab == t->id && g_frames.p[i].frame == frame ? &g_frames.p[i] : NULL;
    if (f && !anew)
        return f->loader;
    const u64 loader = dev_coming(t->page, frame), number = loader ? loader : ++dev.loaders;
    if (!f) {
        if (g_frames.n >= FRAMES_MAX)
            vec_remove(&g_frames, 0);
        vec_push(&g_frames, (FarFrame){t->id, frame, number});
    } else
        f->loader = number;
    return number;
}

/**
 * PageHost.of_renderer with HOST_DEV.
 * @param from (Page*) the page that the renderer speaks for
 * @param bytes (Str)
 * @param out (Buf*) or NULL
 * @return (void)
 */
void dev_far_said(Page* from, Str bytes, Buf* out) {
    Arena a       = {0};
    Pack p        = {.in = bytes, .mem = &a};
    Tab* t        = dev.on ? dev_tab_of(from) : NULL;
    const u32 say = pack_u32(&p, 0, DEV_TOLDS - 1);
    int serial    = 0;
    Str json      = {0};
    if (p.bad || !t || !page_is_far(t->page)) {
        arena_free(&a);
        return;
    }
    if (say == DEV_BEGINS && out) {
        begins(t, out);
    } else if (say == DEV_LOADER && out) {
        const u32 frame = pack_u32(&p, 0, UINT32_MAX);
        const bool anew = pack_u32(&p, 0, 1) != 0;
        const u64 n     = p.bad ? 0 : dev_far_loader(t, frame, anew);
        pack_raw(&(Pack){.out = out}, (void*)&n, sizeof n);
    } else if (say == DEV_SAYS) {
        dev_pack_call(&p, &serial, &json);
        if (!p.bad)
            says(t, serial, json);
    } else if (say == DEV_ECHO) {
        serial = (int)pack_u32(&p, 0, INT32_MAX);
        if (!p.bad)
            echoed(t, serial);
    } else if (say == DEV_LIT) {
        DevLit l = {0};
        dev_pack_lit(&p, &l);
        if (!p.bad)
            dev_overlay_told(t, &l);
    } else if (say == DEV_ASKS) {
        Str who = {0};
        pack_bytes(&p, &json);
        pack_bytes(&p, &who);
        const Json* w = !p.bad && utf8_valid(who) ? json_parse_most(&a, who, VALUES_MAX) : NULL;
        if (w && w->type == JSON_OBJECT)
            dev_net_asker(t, json, w->raw);
    } else if (say == DEV_SAID)
        dev.said = true;
    arena_free(&a);
}

/**
 * The document of a tab that was in a renderer is another one: what was asked of it gets no answer
 * any more, and its contexts are gone.
 * @param t (Tab*)
 * @return (void)
 */
void dev_far_over(Tab* t) {
    if (!take_out(g_far.p, &g_far.n, t->id))
        return;
    if (g_paused == t->id)
        g_paused = 0;
    for (size_t i = g_frames.n; i-- > 0;)
        if (g_frames.p[i].tab == t->id)
            vec_remove(&g_frames, i);
    for (size_t i = g_pending.n; i-- > 0;) {
        const Pending x = g_pending.p[i];
        if (x.tab != t->id)
            continue;
        vec_remove(&g_pending, i);
        DevSession* s = dev_session_by(x.session);
        if (s)
            dev_answer(s, x.id, S(""), x.echo ? S("") : S("Inspected target navigated or closed"),
                       -32000);
    }
    dev_emit(t->id, DEV_RUNTIME, "Runtime.executionContextsCleared", S("{}"));
}

/**
 * A session ends: nobody waits for its answers, and the renderer is told.
 * @param s (const DevSession*)
 * @return (void)
 */
void dev_far_forget(const DevSession* s) {
    for (size_t i = g_pending.n; i-- > 0;)
        if (g_pending.p[i].session == s->serial)
            vec_remove(&g_pending, i);
    if (s->kind == DEV_TARGET && s->tab)
        dev_far_touch(s->tab);
}

/**
 * Tell in which tab a script stands still in its renderer.
 * @return (int) 0: in none
 */
int dev_far_paused(void) { return g_paused; }

/**
 * The user does not want to wait for a tool any more: let the script go on.
 * @return (bool) false: none stands still in a renderer
 */
bool dev_far_give_up(void) {
    Tab* t = g_paused ? dev_tab(g_paused) : NULL;
    if (!t || !page_is_far(t->page))
        return false;
    if (dev_theirs(t->id, DEV_DEBUG)) {
        dev_serve_stop();
        dev_far_pump();
        return true;
    }
    EACH_SESSION(s)
    if (s->tab == t->id) {
        Buf b      = {0};
        Pack p     = {.out = &b};
        int serial = s->serial;
        Str json   = S("{\"id\":0,\"method\":\"Debugger.resume\"}");
        Str none   = S("");
        pack_u32(&p, DEV_CALL, UINT32_MAX);
        dev_pack_call(&p, &serial, &json);
        pack_bytes(&p, &none);
        post(t, &b, 0);
        break;
    }
    return true;
}

/**
 * Forget everything, as the last tool has gone.
 * @return (void)
 */
void dev_far_end(void) {
    dev_far_pump();
    vec_free(&g_pending);
    vec_free(&g_frames);
    vec_free(&g_touched);
    vec_free(&g_far);
    g_paused = 0;
}
