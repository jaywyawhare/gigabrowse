#include "permissions.h"

/**
 * Return what a realm keeps about permissions, made on demand.
 * @param w (Web*)
 * @return (WebGrants*)
 */
WebGrants* web_grants(Web* w) {
    if (!w->grants)
        w->grants = xcalloc(1, sizeof *w->grants);
    return w->grants;
}

/**
 * Mark the values that wait for the user.
 * @param t (JSTracer*)
 * @param w (Web*)
 * @return (void)
 */
void web_grants_trace(JSTracer* t, Web* w) {
    const WebGrants* g = w->grants;
    if (!g)
        return;
    for (size_t i = 0; i < g->asks.n; i++)
        js_trace(t, g->asks.p[i].data);
    for (size_t i = 0; i < g->waits.n; i++) {
        js_trace(t, g->waits.p[i].ok);
        js_trace(t, g->waits.p[i].fail);
    }
}

/**
 * Forget all of it: the document goes.
 * @param w (Web*)
 * @return (void)
 */
void web_grants_free(Web* w) {
    WebGrants* g = w->grants;
    if (!g)
        return;
    web_notes_free(w);
    w->grants = NULL;
    vec_free(&g->asks);
    vec_free(&g->statuses);
    vec_free(&g->notes);
    vec_free(&g->waits);
    vec_free(&g->tracks);
    vec_free(&g->peers);
    free(g);
}

/**
 * Tell what the user said about a permission.
 * @param w (Web*)
 * @param what (Permission)
 * @return (PermState)
 */
PermState web_permission(Web* w, Permission what) {
    return w->page && w->secure ? page_permission(w->page, what) : PERM_BLOCK;
}

/**
 * Task: tell those whose question needed no user.
 * @param w (Web*)
 * @param data (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void asks_settle(Web* w, JSValue data, void* ud) {
    WebGrants* g = web_grants(w);
    for (size_t i = 0; i < g->asks.n; i++) {
        if (g->asks.p[i].ticket)
            continue;
        WebAsk a = g->asks.p[i];
        vec_remove(&g->asks, i);
        a.fn(w, a.data, a.have);
        HOLD(a.data);
        return;
    }
}

/**
 * Ask the user for permissions that are not decided yet, and call fn with those that are given.
 * @param w (Web*)
 * @param what (u32) bits of Permission
 * @param fn (WebAskFn)
 * @param data (JSValue) kept until then
 * @return (void)
 */
void web_ask(Web* w, u32 what, WebAskFn fn, JSValue data) {
    u32 have = 0, open = 0;
    for (int i = 0; i < PERM__N; i++) {
        PermState s = what & PERM_BIT(i) ? web_permission(w, (Permission)i) : PERM_BLOCK;
        have |= s == PERM_ALLOW ? PERM_BIT(i) : 0;
        open |= s == PERM_ASK ? PERM_BIT(i) : 0;
    }
    u32 ticket = open && (have | open) == what ? page_request(w->page, open) : 0;
    WebAsk a   = {ticket, what, have, fn, data};
    vec_push(&web_grants(w)->asks, a);
    if (!ticket)
        web_post_task(w, asks_settle, JS_UNDEFINED, NULL, 0);
}

/**
 * Take a question back.
 * @param w (Web*)
 * @param data (JSValue) that web_ask was called with
 * @return (void)
 */
void web_unask(Web* w, JSValue data) {
    WebGrants* g = web_grants(w);
    for (size_t i = g->asks.n; i-- > 0;) {
        const u32 ticket = g->asks.p[i].ticket;
        if (g->asks.p[i].data != data)
            continue;
        vec_remove(&g->asks, i);
        if (ticket && w->page)
            page_unrequest(w->page, ticket);
    }
}

/**
 * The user answered.
 * @param w (Web*)
 * @param ticket (u32)
 * @param granted (u32) bits of Permission
 * @return (void)
 */
void web_answered(Web* w, u32 ticket, u32 granted) {
    WebGrants* g = web_grants(w);
    for (size_t i = 0; i < g->asks.n; i++) {
        if (g->asks.p[i].ticket != ticket)
            continue;
        WebAsk a = g->asks.p[i];
        vec_remove(&g->asks, i);
        web_enter(w);
        a.fn(w, a.data, (a.have | granted) & a.what);
        web_leave(w);
        HOLD(a.data);
        return;
    }
}

/**
 * Return a promise rejected with a NotAllowedError.
 * @param w (WCall*)
 * @param msg (const char*)
 * @return (JSValue)
 */
JSValue web_denied(WCall* w, const char* msg) {
    return web_rejected(w->w, web_dom_exception(w->w, S("NotAllowedError"), str_c(msg)));
}

typedef struct Status {
    WebTarget t;
    JSValue name;
    i8 what;
    bool cookies;
    bool given, open;
    u8 state;
} Status;

/**
 * Tracer of PermissionStatus: the name.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void status_trace(JSTracer* t, void* p) { js_trace(t, ((Status*)p)->name); }

/**
 * Finalizer of PermissionStatus: take it off the list.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void status_free(JSRuntime* rt, void* p) {
    WebRT* all = web_rt(rt);
    for (size_t i = 0; all && i < all->webs.n; i++) {
        WebGrants* g = all->webs.p[i]->grants;
        for (size_t k = g ? g->statuses.n : 0; k-- > 0;)
            if (g->statuses.p[k] == p)
                vec_remove(&g->statuses, k);
    }
}

WEB_CLASS(Permissions, .trace = NULL);
WEB_CLASS(PermissionStatus, .trace = status_trace, .finalize = status_free);

/**
 * Make the Permissions object of a window or a worker.
 * @param w (WCall*)
 * @return (JSValue)
 */
static JSValue permissions(WCall* w) {
    return ((WebObj*)web_obj_new(w->w, WI_Permissions, sizeof(WebObj)))->self;
}

WEB_GET(Navigator, permissions) { return permissions(w); }

/**
 * Tell what the user said about push messages: they come with notifications.
 * @param w (Web*)
 * @return (PermState)
 */
static PermState push_permission(Web* w) {
    PermState a = web_permission(w, PERM_NOTIFY), b = web_permission(w, PERM_PUSH);
    return a == PERM_BLOCK || b == PERM_BLOCK   ? PERM_BLOCK
           : a == PERM_ALLOW && b == PERM_ALLOW ? PERM_ALLOW
                                                : PERM_ASK;
}

/**
 * Tell what a status is now.
 * @param w (Web*)
 * @param s (const Status*)
 * @return (PermState)
 */
static PermState status_now(Web* w, const Status* s) {
    if (s->what == PERM_PUSH)
        return push_permission(w);
    if (s->what >= 0)
        return web_permission(w, (Permission)s->what);
    if (s->given)
        return w->page && page_feature(w->page, S("clipboard-write")) ? PERM_ALLOW : PERM_BLOCK;
    if (s->open)
        return w->secure ? PERM_ALLOW : PERM_BLOCK;
    if (s->cookies && w->page && page_browser(w->page))
        return web_storage_barred(w->page)    ? PERM_BLOCK
               : web_cookies_refused(w->page) ? PERM_ASK
                                              : PERM_ALLOW;
    return PERM_BLOCK;
}

/**
 * The user changed what sites may do: fire change where that makes a difference to script, and end
 * what is not allowed any more.
 * @param w (Web*)
 * @return (void)
 */
void web_permissions_changed(Web* w) {
    WebGrants* g = w->grants;
    if (!g)
        return;
    web_enter(w);
    JSValue told = js_array(w->cx, NULL, 0);
    for (size_t i = 0; i < g->statuses.n; i++) {
        Status* s     = g->statuses.p[i];
        PermState now = status_now(w, s);
        if (now != (PermState)s->state && js_is_live(w->rt->rt, s->t.o.self))
            js_array_push(w->cx, told, s->t.o.self);
        s->state = (u8)now;
    }
    for (u32 i = 0, n = (u32)js_length(w->cx, told); i < n && !w->dead; i++)
        web_fire(w, js_get_index(w->cx, told, i), S("change"), (EventInit){0});
    if (!w->dead)
        web_geo_changed(w);
    static const u8 records[] = {PERM_CAMERA, PERM_MICROPHONE, PERM_SCREEN};
    for (size_t k = 0; k < ARRAY_LEN(records) && !w->dead; k++)
        if (web_permission(w, records[k]) == PERM_BLOCK)
            web_stop_capture(w, PERM_BIT(records[k]));
    if (!w->dead)
        web_rtc_permitted(w);
    web_leave(w);
}

/**
 * Tell which Permission a name stands for.
 * @param s (Str)
 * @return (int) -1: one that nobody gets here, -2: no permission at all
 */
static int permission_named(Str s) {
    static const struct {
        const char* name;
        int what;
    } known[] = {{"geolocation", PERM_LOCATION},
                 {"notifications", PERM_NOTIFY},
                 {"camera", PERM_CAMERA},
                 {"microphone", PERM_MICROPHONE},
                 {"clipboard-read", PERM_CLIPBOARD},
                 {"persistent-storage", PERM_STORAGE},
                 {"clipboard-write", -1},
                 {"storage-access", -1},
                 {"push", PERM_PUSH},
                 {"local-network", PERM_DEVICES},
                 {"loopback-network", PERM_PROGRAMS},
                 {"local-network-access", PERM_DEVICES},
                 {"midi", -1},
                 {"background-fetch", -1},
                 {"background-sync", -1},
                 {"accelerometer", -1},
                 {"gyroscope", -1},
                 {"magnetometer", -1},
                 {"ambient-light-sensor", -1},
                 {"payment-handler", -1},
                 {"idle-detection", -1},
                 {"periodic-background-sync", -1},
                 {"screen-wake-lock", -1},
                 {"window-management", -1},
                 {"local-fonts", -1},
                 {"display-capture", -1}};

    for (size_t i = 0; i < ARRAY_LEN(known); i++)
        if (str_eq(s, str_c(known[i].name)))
            return known[i].what;
    return -2;
}

WEB_OP(Permissions, query) {
    JSValue n = js_get(w->cx, w->a[0].v, S("name"));
    if (js_is_exception(n))
        return JS_EXCEPTION;
    if (js_is_undefined(n))
        return web_type_error(w, "Failed to read the 'name' property from 'PermissionDescriptor': "
                                 "Required member is undefined.");
    Str s = js_to_str(w->cx, n, &w->ar);
    if (!s.p)
        return JS_EXCEPTION;
    int what = permission_named(s);
    if (what == -2)
        return web_type_error(w,
                              "Failed to read the 'name' property from 'PermissionDescriptor': The "
                              "provided value '" STR_FMT
                              "' is not a valid enum value of type PermissionName.",
                              STR_ARG(s));
    if (!w->w->worker && !web_active(w->w))
        return web_fail(w, "InvalidStateError", "The document is not active.");
    Status* st  = web_obj_new(w->w, WI_PermissionStatus, sizeof *st);
    st->name    = web_str(w->w, s);
    st->what    = (i8)what;
    st->given   = str_eq(s, S("clipboard-write"));
    st->cookies = str_eq(s, S("storage-access"));
    st->open    = str_eq(s, S("background-sync"));
    st->state   = (u8)status_now(w->w, st);
    vec_push(&web_grants(w->w)->statuses, st);
    return web_resolved(w->w, st->t.o.self);
}

WEB_GET(PermissionStatus, name) { return ((Status*)w->self)->name; }

static const char* const state_names[] = {
    [PERM_ASK] = "prompt", [PERM_ALLOW] = "granted", [PERM_BLOCK] = "denied"};

WEB_GET(PermissionStatus, state) {
    return web_str(w->w, str_c(state_names[((Status*)w->self)->state]));
}

/**
 * Return what the user said about push messages as script names it.
 * @param w (Web*)
 * @return (Str)
 */
Str web_push_state(Web* w) { return str_c(state_names[push_permission(w)]); }

WEB_CLASS(Clipboard, .trace = NULL);

WEB_GET(Navigator, clipboard) {
    return ((WebObj*)web_obj_new(w->w, WI_Clipboard, sizeof(WebTarget)))->self;
}

/**
 * WebAskFn of readText(): give the promise the text, if the page may have it.
 * @param w (Web*)
 * @param promise (JSValue)
 * @param granted (u32)
 * @return (void)
 */
static void clipboard_answer(Web* w, JSValue promise, u32 granted) {
    Buf b = {0};
    if (granted && page_clipboard_read(w->page, &b)) {
        web_usv(&b);
        js_resolve(w->cx, promise, web_str(w, buf_str(&b)));
    } else
        js_reject(w->cx, promise,
                  web_dom_exception(w, S("NotAllowedError"),
                                    S("Failed to execute 'readText' on 'Clipboard': Read "
                                      "permission denied.")));
    buf_free(&b);
}

WEB_OP(Clipboard, readText) {
    PermState s = web_permission(w->w, PERM_CLIPBOARD);
    if (s == PERM_BLOCK || (s == PERM_ASK && !web_recent_activation(w->w)))
        return web_denied(w,
                          "Failed to execute 'readText' on 'Clipboard': Read permission denied.");
    JSValue p = js_promise_new(w->cx);
    web_ask(w->w, PERM_BIT(PERM_CLIPBOARD), clipboard_answer, p);
    return p;
}

WEB_OP(Clipboard, read) {
    return web_denied(w, "Failed to execute 'read' on 'Clipboard': Only readText is supported.");
}

WEB_OP(Clipboard, writeText) {
    if (!web_recent_activation(w->w) || !page_feature(w->w->page, S("clipboard-write")))
        return web_denied(w,
                          "Failed to execute 'writeText' on 'Clipboard': Write permission denied.");
    page_clipboard_write(w->w->page, w->a[0].s);
    return web_resolved(w->w, JS_UNDEFINED);
}

/**
 * WebAskFn of persist(): resolve the promise with whether it was granted.
 * @param w (Web*)
 * @param promise (JSValue)
 * @param granted (u32)
 * @return (void)
 */
static void persist_answer(Web* w, JSValue promise, u32 granted) {
    js_resolve(w->cx, promise, js_bool(granted != 0));
}

WEB_OP(StorageManager, persisted) {
    return web_resolved(w->w, js_bool(web_permission(w->w, PERM_STORAGE) == PERM_ALLOW));
}

WEB_OP(StorageManager, persist) {
    if (web_permission(w->w, PERM_STORAGE) == PERM_ASK && !web_recent_activation(w->w))
        return web_resolved(w->w, JS_FALSE);
    JSValue p = js_promise_new(w->cx);
    web_ask(w->w, PERM_BIT(PERM_STORAGE), persist_answer, p);
    return p;
}
