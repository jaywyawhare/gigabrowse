#include "event.h"
#include "os.h"

WEB_EXPOSE(CustomEvent, UIEvent, FocusEvent, InputEvent, KeyboardEvent, CompositionEvent,
           MouseEvent, WheelEvent, PointerEvent, TextEvent, DragEvent, Touch, TouchList, TouchEvent)
WEB_EXPOSE(MessageEvent, ErrorEvent, PromiseRejectionEvent, PopStateEvent, HashChangeEvent,
           PageTransitionEvent, BeforeUnloadEvent, StorageEvent, ProgressEvent, CloseEvent,
           SubmitEvent)
WEB_EXPOSE(FormDataEvent, ToggleEvent, CommandEvent, AnimationEvent, TransitionEvent,
           ClipboardEvent, TrackEvent, MediaQueryListEvent, SecurityPolicyViolationEvent)
#define EV ((WebEvent*)w->self)

/**
 * Return the value of a dictionary member by name, NULL if d does not define it.
 * @param d (const WebDict*)
 * @param m (const WVal*)
 * @param name (const char*)
 * @return (const WVal*)
 */
static const WVal* member(const WebDict* d, const WVal* m, const char* name) {
    for (int i = 0; i < d->n; i++)
        if (!strcmp(d->m[i].name, name))
            return &m[i];
    return NULL;
}

static const char* const mod_names[] = {"Control",    "Shift", "Alt",    "Meta",      "AltGraph",
                                        "CapsLock",   "Fn",    "FnLock", "Hyper",     "NumLock",
                                        "ScrollLock", "Super", "Symbol", "SymbolLock"};

/**
 * Compute altitude and azimuth (radians) from the tilts (degrees), as the Pointer Events spec does.
 * @param tx (f64)
 * @param ty (f64)
 * @param alt (f64*)
 * @param azi (f64*)
 * @return (void)
 */
static void tilt_to_angles(f64 tx, f64 ty, f64* alt, f64* azi) {
    bool flat = fabs(tx) == 90 || fabs(ty) == 90;
    *alt      = flat ? 0 : M_PI / 2;
    *azi      = 0;
    if (tx == 0 && ty == 0)
        return;
    f64 x = tan(tx * M_PI / 180), y = tan(ty * M_PI / 180);
    if (tx == 0)
        *azi = ty > 0 ? M_PI / 2 : 3 * M_PI / 2;
    else if (ty == 0)
        *azi = tx < 0 ? M_PI : 0;
    else if (!flat)
        *azi = atan2(y, x);
    if (*azi < 0)
        *azi += 2 * M_PI;
    if (!flat)
        *alt = atan(1 / sqrt(x * x + y * y));
}

/**
 * Compute the tilts (degrees) from altitude and azimuth (radians), as the Pointer Events spec does.
 * @param alt (f64)
 * @param azi (f64)
 * @param tx (f64*)
 * @param ty (f64*)
 * @return (void)
 */
static void angles_to_tilt(f64 alt, f64 azi, f64* tx, f64* ty) {
    f64 c = cos(azi), s = sin(azi);
    if (alt == 0) {
        *tx = fabs(c) < 1e-9 ? 0 : c > 0 ? 90 : -90;
        *ty = fabs(s) < 1e-9 ? 0 : s > 0 ? 90 : -90;
    } else {
        *tx = round(atan(c / tan(alt)) * 180 / M_PI);
        *ty = round(atan(s / tan(alt)) * 180 / M_PI);
    }
}

/**
 * Finish a PointerEvent made by a script: its event lists, and the tilts or the angles, which
 * describe the same thing, from the other pair.
 * @param w (Web*)
 * @param e (WebEvent*)
 * @param d (const WebDict*)
 * @param m (const WVal*)
 * @return (void)
 */
static void pointer_constructed(Web* w, WebEvent* e, const WebDict* d, const WVal* m) {
    static const char* const lists[] = {"coalescedEvents", "predictedEvents"};
    for (int i = 0; i < 2; i++) {
        const WVal* v = member(d, m, lists[i]);
        if (v && v->seq.n)
            *web_same(w, e, e->o.iface, lists[i]) = web_js(w, v, NULL);
    }
    const WVal *x = member(d, m, "tiltX"), *y = member(d, m, "tiltY"),
               *l = member(d, m, "altitudeAngle"), *z = member(d, m, "azimuthAngle");
    f64 tx = x->has ? x->i : 0, ty = y->has ? y->i : 0;
    f64 alt = l->has ? l->d : M_PI / 2, azi = z->has ? z->d : 0;
    bool tilt = x->has || y->has, angle = l->has || z->has;
    if (tilt && !angle)
        tilt_to_angles(tx, ty, &alt, &azi);
    else if (angle && !tilt)
        angles_to_tilt(alt, azi, &tx, &ty);
    web_event_set(e, "tiltX", js_number(tx + 0));
    web_event_set(e, "tiltY", js_number(ty + 0));
    web_event_set(e, "altitudeAngle", js_number(alt));
    web_event_set(e, "azimuthAngle", js_number(azi));
}

/**
 * Set the parts of a UIEvent made by script that are no plain attributes.
 * @param w (Web*)
 * @param e (WebEvent*)
 * @param m (const WVal*)
 * @return (void)
 */
void web_event_constructed(Web* w, WebEvent* e, const WVal* m) {
    const WebDict* d = &web_dicts[web_ifaces[e->o.iface].ctor_sigs[0].args[1].t->ref];
    const WVal* v;
    if (!web_is_a(e->o.iface, WI_UIEvent))
        return;
    if ((v = member(d, m, "which")))
        e->which = v->u;
    if ((v = member(d, m, "relatedTarget")) && js_is_object(v->v))
        e->related = v->v;
    for (u32 i = 4; i < ARRAY_LEN(mod_names); i++) {
        char name[32];
        snprintf(name, sizeof name, "modifier%s", mod_names[i]);
        if ((v = member(d, m, name)) && v->b)
            e->mods |= 1u << i;
    }
    if (web_is_a(e->o.iface, WI_InputEvent) && (v = member(d, m, "targetRanges")) && v->seq.n)
        *web_same(w, e, e->o.iface, "targetRanges") = web_js(w, v, NULL);
    if (web_is_a(e->o.iface, WI_PointerEvent))
        pointer_constructed(w, e, d, m);
    if (e->o.iface == WI_TouchEvent)
        web_touch_constructed(w, e, member(d, m, "touches"), member(d, m, "targetTouches"),
                              member(d, m, "changedTouches"));
}

/**
 * Return an event attribute as a number, 0 if it is none.
 * @param e (WebEvent*)
 * @param a (const char*)
 * @return (f64)
 */
static f64 num(WebEvent* e, const char* a) {
    JSValue v = web_event_get(e, a);
    return js_is_number(v) ? js_as_number(v) : 0;
}

WEB_GET(UIEvent, which) {
    if (web_is_a(EV->o.iface, WI_MouseEvent))
        return js_int((i32)num(EV, "button") + 1);
    if (web_is_a(EV->o.iface, WI_KeyboardEvent) && !EV->which) {
        f64 c = num(EV, "charCode");
        return js_number(c ? c : num(EV, "keyCode"));
    }
    return js_number(EV->which);
}

/**
 * Return the relatedTarget of an event or null.
 * @param e (WebEvent*)
 * @return (JSValue)
 */
static JSValue related(WebEvent* e) { return e->related ? e->related : JS_NULL; }

WEB_GET(FocusEvent, relatedTarget) { return related(EV); }

WEB_GET(MouseEvent, relatedTarget) { return related(EV); }

/**
 * Implement getModifierState() for any modifier key name.
 * @param e (WebEvent*)
 * @param key (Str)
 * @return (JSValue)
 */
static JSValue mod_state(WebEvent* e, Str key) {
    static const char* const attr[] = {"ctrlKey", "shiftKey", "altKey", "metaKey"};
    for (u32 i = 0; i < ARRAY_LEN(mod_names); i++)
        if (str_eq(key, str_c(mod_names[i])))
            return i < 4 ? js_bool(web_event_get(e, attr[i]) == JS_TRUE)
                         : js_bool(e->mods >> i & 1);
    return JS_FALSE;
}

WEB_OP(KeyboardEvent, getModifierState) { return mod_state(EV, w->a[0].s); }

WEB_OP(MouseEvent, getModifierState) { return mod_state(EV, w->a[0].s); }

WEB_OP(TouchEvent, getModifierState) { return mod_state(EV, w->a[0].s); }

/**
 * Get the scroll position of the page of w, 0 without one.
 * @param w (Web*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
static void scroll_of(Web* w, f32* x, f32* y) {
    *x = *y = 0;
    if (w->page)
        page_scroll_pos(w->page, x, y);
}

WEB_GET(MouseEvent, pageX) {
    f32 x, y;
    scroll_of(w->w, &x, &y);
    return js_number(EV->mouse ? EV->mouse->page_x : num(EV, "clientX") + x);
}

WEB_GET(MouseEvent, pageY) {
    f32 x, y;
    scroll_of(w->w, &x, &y);
    return js_number(EV->mouse ? EV->mouse->page_y : num(EV, "clientY") + y);
}

WEB_GET(MouseEvent, x) { return web_event_get(EV, "clientX"); }

WEB_GET(MouseEvent, y) { return web_event_get(EV, "clientY"); }

WEB_GET(MouseEvent, layerX) { return wi_MouseEvent_pageX_get(w); }

WEB_GET(MouseEvent, layerY) { return wi_MouseEvent_pageY_get(w); }

/**
 * Return offsetX or offsetY: the point relative to the padding edge of the target.
 * @param w (WCall*)
 * @param vertical (bool)
 * @return (f64)
 */
static f64 offset_in_target(WCall* w, bool vertical) {
    JSValue p = vertical ? wi_MouseEvent_pageY_get(w) : wi_MouseEvent_pageX_get(w);
    f64 at    = js_as_number(p);
    Node* n   = EV->target ? web_unwrap_node(EV->target) : NULL;
    if (!n || !w->w->page || n->doc != w->w->doc)
        return at;
    page_update_rendering(w->w->page);
    Box* b = box_of(n);
    if (!b)
        return at;
    Rect r = box_page_rect(b, true);
    return vertical ? at - r.y - b->bt : at - r.x - b->bl;
}

WEB_GET(MouseEvent, offsetX) { return js_number(round(offset_in_target(w, false))); }

WEB_GET(MouseEvent, offsetY) { return js_number(round(offset_in_target(w, true))); }

#define REINIT()                                                                                   \
    do {                                                                                           \
        if (EV->dispatching)                                                                       \
            return JS_UNDEFINED;                                                                   \
        web_event_reinit(EV, w->a[0].s, w->a[1].b, w->a[2].b);                                     \
    } while (0)
#define SETS(attr, i) web_event_set(EV, attr, web_js(w->w, &w->a[i], w->m->sigs[0].args[i].t))

WEB_OP(CustomEvent, initCustomEvent) {
    REINIT();
    web_event_set(EV, "detail", w->a[3].v);
    return JS_UNDEFINED;
}

WEB_OP(UIEvent, initUIEvent) {
    REINIT();
    SETS("view", 3);
    SETS("detail", 4);
    return JS_UNDEFINED;
}

WEB_OP(MouseEvent, initMouseEvent) {
    REINIT();
    static const char* const at[] = {"view",     "detail",  "screenX", "screenY",
                                     "clientX",  "clientY", "ctrlKey", "altKey",
                                     "shiftKey", "metaKey", "button"};
    for (int i = 0; i < (int)ARRAY_LEN(at); i++)
        SETS(at[i], i + 3);
    EV->related = w->a[14].p ? w->a[14].v : 0;
    return JS_UNDEFINED;
}

WEB_OP(KeyboardEvent, initKeyboardEvent) {
    REINIT();
    static const char* const at[] = {"view",   "key",      "location", "ctrlKey",
                                     "altKey", "shiftKey", "metaKey"};
    for (int i = 0; i < (int)ARRAY_LEN(at); i++)
        SETS(at[i], i + 3);
    return JS_UNDEFINED;
}

WEB_OP(CompositionEvent, initCompositionEvent) {
    REINIT();
    SETS("view", 3);
    SETS("data", 4);
    return JS_UNDEFINED;
}

WEB_GET(TextEvent, data) {
    JSValue v = *web_same(w->w, w->self, EV->o.iface, "data");
    return v ? v : web_str(w->w, S(""));
}

WEB_OP(TextEvent, initTextEvent) {
    REINIT();
    *web_same(w->w, w->self, EV->o.iface, "data") = web_str(w->w, w->a[4].s);
    return JS_UNDEFINED;
}

WEB_OP(MessageEvent, initMessageEvent) {
    REINIT();
    static const char* const at[] = {"data", "origin", "lastEventId", "source", "ports"};
    for (int i = 0; i < (int)ARRAY_LEN(at); i++)
        SETS(at[i], i + 3);
    return JS_UNDEFINED;
}

WEB_OP(StorageEvent, initStorageEvent) {
    REINIT();
    static const char* const at[] = {"key", "oldValue", "newValue", "url", "storageArea"};
    for (int i = 0; i < (int)ARRAY_LEN(at); i++)
        SETS(at[i], i + 3);
    return JS_UNDEFINED;
}

WEB_OP(InputEvent, getTargetRanges) {
    JSValue v   = *web_same(w->w, w->self, EV->o.iface, "targetRanges"),
            out = js_array(w->cx, NULL, 0);
    for (i64 i = 0, n = v ? js_length(w->cx, v) : 0; i < n; i++)
        js_array_push(w->cx, out, js_get_index(w->cx, v, (u32)i));
    return out;
}

/**
 * Return a new array of the event list stored under dict_name, empty if there is none.
 * @param w (WCall*)
 * @param dict_name (const char*)
 * @return (JSValue)
 */
static JSValue copy_seq(WCall* w, const char* dict_name) {
    JSValue v = *web_same(w->w, w->self, EV->o.iface, dict_name), out = js_array(w->cx, NULL, 0);
    for (i64 i = 0, n = v ? js_length(w->cx, v) : 0; i < n; i++)
        js_array_push(w->cx, out, js_get_index(w->cx, v, (u32)i));
    return out;
}

static JSValue coalesced(Web* w, WebEvent* e);

WEB_OP(PointerEvent, getCoalescedEvents) {
    if (EV->mouse && str_eq(atom_str(EV->type), S("pointermove")))
        coalesced(((WebObj*)w->self)->w, EV);
    return copy_seq(w, "coalescedEvents");
}

WEB_OP(PointerEvent, getPredictedEvents) { return copy_seq(w, "predictedEvents"); }

WEB_GET(BeforeUnloadEvent, returnValue) {
    JSValue v = *web_same(w->w, w->self, EV->o.iface, "returnValue");
    return v ? v : web_str(w->w, S(""));
}

WEB_SET(BeforeUnloadEvent, returnValue) {
    *web_same(w->w, w->self, EV->o.iface, "returnValue") = web_str(w->w, w->a[0].s);
    return JS_UNDEFINED;
}

/**
 * Set the returnValue of a beforeunload event to s if it is still empty.
 * @param w (Web*)
 * @param e (WebEvent*)
 * @param s (JSValue)
 * @return (void)
 */
void web_beforeunload_value(Web* w, WebEvent* e, JSValue s) {
    JSValue* v = web_same(w, e, e->o.iface, "returnValue");
    if (!*v || !js_str_atomic(w->cx, *v).n)
        *v = s;
}

WEB_OP(Document, createEvent) {
    static const struct {
        const char* n;
        u16 id;
    } alias[] = {{"beforeunloadevent", WI_BeforeUnloadEvent},
                 {"compositionevent", WI_CompositionEvent},
                 {"customevent", WI_CustomEvent},
                 {"dragevent", WI_DragEvent},
                 {"event", WI_Event},
                 {"events", WI_Event},
                 {"focusevent", WI_FocusEvent},
                 {"hashchangeevent", WI_HashChangeEvent},
                 {"htmlevents", WI_Event},
                 {"keyboardevent", WI_KeyboardEvent},
                 {"messageevent", WI_MessageEvent},
                 {"mouseevent", WI_MouseEvent},
                 {"mouseevents", WI_MouseEvent},
                 {"storageevent", WI_StorageEvent},
                 {"svgevents", WI_Event},
                 {"textevent", WI_TextEvent},
                 {"uievent", WI_UIEvent},
                 {"uievents", WI_UIEvent}};

    for (size_t i = 0; i < ARRAY_LEN(alias); i++)
        if (str_ieq(w->a[0].s, str_c(alias[i].n))) {
            WebEvent* e = web_event_new(w->w, alias[i].id, S(""), (EventInit){0});
            e->trusted = e->initialized = false;
            return e->o.self;
        }
    return web_fail(w, "NotSupportedError", "The provided event type ('" STR_FMT "') is invalid.",
                    STR_ARG(w->a[0].s));
}

/**
 * Return the window object of w.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue window_js(Web* w) { return web_window(w); }

/**
 * Return the wrapper of n, or the window for NULL.
 * @param w (Web*)
 * @param n (Node*)
 * @return (JSValue)
 */
static JSValue target_js(Web* w, Node* n) { return n ? web_wrap_node(w, n) : window_js(w); }

static bool dispatch_simple(Web* w, Node* target, Str type, EventInit i);

/**
 * Fire an event at target (NULL: the window); false if it was canceled.
 * @param w (Web*)
 * @param target (Node*)
 * @param type (Str)
 * @param i (EventInit)
 * @return (bool)
 */
bool web_dispatch_simple(Web* w, Node* target, Str type, EventInit i) {
    if (target) {
        Web* t = web_of_node(target);
        if (t)
            w = t;
    }
    if (w->dead)
        return true;
    bool loading = (!target || target->type == NODE_DOCUMENT) &&
                   (str_eq(type, S("load")) || str_eq(type, S("DOMContentLoaded")) ||
                    str_eq(type, S("readystatechange")));
    if (loading)
        web_note_load_event(w, type, false);
    bool ok = !web_has_listener(w, type) || dispatch_simple(w, target, type, i);
    if (loading && !w->dead)
        web_note_load_event(w, type, true);
    return ok;
}

/**
 * Create an event of the interface that belongs to its type and dispatch it.
 * @param w (Web*)
 * @param target (Node*)
 * @param type (Str)
 * @param i (EventInit)
 * @return (bool)
 */
static bool dispatch_simple(Web* w, Node* target, Str type, EventInit i) {
    static const struct {
        const char* t;
        u16 id;
    } ui[] = {{"focus", WI_FocusEvent},
              {"blur", WI_FocusEvent},
              {"focusin", WI_FocusEvent},
              {"focusout", WI_FocusEvent},
              {"resize", WI_UIEvent},
              {"pageshow", WI_PageTransitionEvent},
              {"pagehide", WI_PageTransitionEvent},
              {"beforeunload", WI_BeforeUnloadEvent},
              {"submit", WI_SubmitEvent},
              {"hashchange", WI_HashChangeEvent},
              {"popstate", WI_PopStateEvent}};

    WebIfaceId id = WI_Event;
    for (size_t k = 0; k < ARRAY_LEN(ui); k++)
        if (str_eq(type, str_c(ui[k].t)))
            id = ui[k].id;
    WebEvent* e = web_event_new(w, id, type, i);
    if (web_is_a(id, WI_UIEvent))
        web_event_set(e, "view", window_js(w));
    JSValue t = target_js(w, target);

    if (!target && str_eq(type, S("load")))
        return web_dispatch_window_load(w, e);
    return web_dispatch(w, t, e);
}

/**
 * Set the coordinates, buttons and modifier keys of a mouse event.
 * @param e (WebEvent*)
 * @param m (const MouseInfo*)
 * @param exact (bool) a true pointer event: fractions stay, and detail is 0
 * @return (void)
 */
static void set_mouse_attrs(WebEvent* e, const MouseInfo* m, bool exact) {
    const struct {
        const char* n;
        f64 v;
    } n[] = {{"screenX", trunc(m->screen_x)},
             {"screenY", trunc(m->screen_y)},
             {"clientX", exact ? m->x : trunc(m->x)},
             {"clientY", exact ? m->y : trunc(m->y)},
             {"button", m->button},
             {"buttons", m->buttons},
             {"detail", exact ? 0 : m->detail}};

    for (size_t i = 0; i < ARRAY_LEN(n); i++)
        web_event_set(e, n[i].n, js_number(n[i].v + 0));
    web_event_set(e, "ctrlKey", js_bool(m->ctrl));
    web_event_set(e, "shiftKey", js_bool(m->shift));
    web_event_set(e, "altKey", js_bool(m->alt));
    web_event_set(e, "metaKey", js_bool(m->meta));
}

/**
 * Set what a PointerEvent has beyond a mouse event: the one pointer is the mouse.
 * @param w (Web*)
 * @param e (WebEvent*)
 * @param pressed (bool)
 * @return (void)
 */
static void set_pointer_attrs(Web* w, WebEvent* e, bool pressed) {
    web_event_set(e, "pointerId", js_int(1));
    web_event_set(e, "pointerType", web_str(w, S("mouse")));
    web_event_set(e, "isPrimary", JS_TRUE);
    web_event_set(e, "tiltX", js_int(0));
    web_event_set(e, "tiltY", js_int(0));
    web_event_set(e, "altitudeAngle", js_number(M_PI / 2));
    web_event_set(e, "azimuthAngle", js_int(0));
    if (pressed)
        web_event_set(e, "pressure", js_number(0.5));
}

/**
 * Set how far the mouse went since the last event.
 * @param e (WebEvent*) of a movement
 * @param m (const MouseInfo*)
 * @return (void)
 */
static void set_movement(WebEvent* e, const MouseInfo* m) {
    web_event_set(e, "movementX", js_number(m->dx));
    web_event_set(e, "movementY", js_number(m->dy));
}

/**
 * Return the list of coalesced events of a pointermove.
 * @param w (Web*)
 * @param e (WebEvent*) made here
 * @return (JSValue)
 */
static JSValue coalesced(Web* w, WebEvent* e) {
    JSValue* slot = web_same(w, e, e->o.iface, "coalescedEvents");
    if (!*slot) {
        const MouseInfo* m = e->mouse;
        WebEvent* one      = web_event_new(w, WI_PointerEvent, S("pointermove"), (EventInit){0});
        web_event_set(one, "view", window_js(w));
        set_mouse_attrs(one, m, true);
        set_pointer_attrs(w, one, m->buttons != 0);
        set_movement(one, m);
        *slot = js_array(w->cx, &one->o.self, 1);
    }
    return *slot;
}

/**
 * What a turn of the wheel was before it was measured in pixels: 120 for a step of it, away from
 * the user is positive.
 * @param w (WCall*)
 * @param axis (const char*)
 * @return (f64)
 */
static f64 old_delta(WCall* w, const char* axis) {
    return 0 - round(num(EV, axis) * 120 / os_wheel_step);
}

WEB_GET(WheelEvent, wheelDeltaX) { return js_number(old_delta(w, "deltaX")); }

WEB_GET(WheelEvent, wheelDeltaY) { return js_number(old_delta(w, "deltaY")); }

WEB_GET(WheelEvent, wheelDelta) {
    const f64 y = old_delta(w, "deltaY");
    return js_number(y != 0 ? y : old_delta(w, "deltaX"));
}

/**
 * Tell whether something listens for a mouse event, a wheel event also under its old name.
 * @param w (Web*)
 * @param type (Str)
 * @param wheel (bool)
 * @return (bool)
 */
static bool is_awaited(Web* w, Str type, bool wheel) {
    return web_has_listener(w, type) || (wheel && web_has_listener(w, S("mousewheel")));
}

/**
 * Fire a mouse, pointer, wheel or drag event at target; false if it was canceled.
 * @param w (Web*)
 * @param target (Node*)
 * @param type (Str)
 * @param m (const MouseInfo*)
 * @return (bool)
 */
bool web_dispatch_mouse(Web* w, Node* target, Str type, const MouseInfo* m) {
    if (target) {
        Web* t = web_of_node(target);
        if (t)
            w = t;
    }
    bool click = str_eq(type, S("click")), wheel = str_eq(type, S("wheel"));
    if (w->dead || (!click && !is_awaited(w, type, wheel)))
        return true;
    bool legacy  = click || str_eq(type, S("auxclick")) || str_eq(type, S("contextmenu"));
    bool capture = str_ends(type, S("pointercapture")), cancel = str_eq(type, S("pointercancel"));
    bool ptr      = legacy || capture || str_starts(type, S("pointer"));
    bool dragging = str_starts(type, S("drag"));
    bool drag     = dragging || str_eq(type, S("drop"));
    bool side     = !dragging && (str_ends(type, S("enter")) || str_ends(type, S("leave")));

    WebEvent* e = web_event_new(w,
                                ptr     ? WI_PointerEvent
                                : wheel ? WI_WheelEvent
                                : drag  ? WI_DragEvent
                                        : WI_MouseEvent,
                                type, (EventInit){!side, !side && !capture && !cancel, !side});

    e->mouse          = xmalloc(sizeof *m);
    *e->mouse         = *m;
    e->mouse->related = NULL;
    web_event_set(e, "view", window_js(w));
    set_mouse_attrs(e, m, ptr && !legacy);
    if (m->related)
        e->related = web_wrap_node(w, m->related);
    if (ptr)
        set_pointer_attrs(w, e, m->buttons && !click);
    if (str_eq(type, S("pointermove")) || str_eq(type, S("mousemove")))
        set_movement(e, m);
    if (wheel) {
        web_event_set(e, "deltaX", js_number(m->wheel_x));
        web_event_set(e, "deltaY", js_number(m->wheel_y));
    }
    return web_dispatch(w, target_js(w, target), e);
}

/**
 * Fire a keyboard event at target; false if it was canceled.
 * @param w (Web*)
 * @param target (Node*)
 * @param type (Str)
 * @param k (const KeyInfo*)
 * @return (bool)
 */
bool web_dispatch_key(Web* w, Node* target, Str type, const KeyInfo* k) {
    if (target) {
        Web* t = web_of_node(target);
        if (t)
            w = t;
    }
    if (w->dead || !web_has_listener(w, type))
        return true;
    WebEvent* e = web_event_new(w, WI_KeyboardEvent, type, (EventInit){true, true, true});
    bool press  = str_eq(type, S("keypress"));
    web_event_set(e, "view", window_js(w));
    web_event_set(e, "key", web_str(w, k->key));
    web_event_set(e, "code", web_str(w, k->code));
    int loc = str_starts(k->code, S("Numpad")) ? 3
              : str_ends(k->code, S("Left")) && !str_starts(k->code, S("Arrow")) &&
                      !str_starts(k->code, S("Bracket"))
                  ? 1
              : str_ends(k->code, S("Right")) && !str_starts(k->code, S("Arrow")) &&
                      !str_starts(k->code, S("Bracket"))
                  ? 2
                  : 0;
    web_event_set(e, "location", js_int(loc));
    web_event_set(e, "keyCode", js_int(k->keycode));
    if (press)
        web_event_set(e, "charCode", js_int(k->keycode));
    web_event_set(e, "ctrlKey", js_bool(k->ctrl));
    web_event_set(e, "shiftKey", js_bool(k->shift));
    web_event_set(e, "altKey", js_bool(k->alt));
    web_event_set(e, "metaKey", js_bool(k->meta));
    web_event_set(e, "repeat", js_bool(k->repeat));
    web_event_set(e, "isComposing", js_bool(k->composing));
    return web_dispatch(w, target_js(w, target), e);
}

/**
 * Fire an input or composition event at target; false if it was canceled.
 * @param w (Web*)
 * @param target (Node*)
 * @param type (Str)
 * @param data (Str)
 * @param input_type (Str)
 * @return (bool)
 */
bool web_dispatch_input(Web* w, Node* target, Str type, Str data, Str input_type) {
    if (target) {
        Web* t = web_of_node(target);
        if (t)
            w = t;
    }
    if (w->dead || !web_has_listener(w, type))
        return true;
    bool comp = str_starts(type, S("composition")), before = str_eq(type, S("beforeinput"));
    WebEvent* e =
        web_event_new(w, comp ? WI_CompositionEvent : WI_InputEvent, type,
                      (EventInit){true, before || str_eq(type, S("compositionstart")), true});
    web_event_set(e, "view", window_js(w));
    web_event_set(e, "data", comp ? web_str(w, data) : web_nstr(w, data));
    if (!comp) {
        web_event_set(e, "inputType", web_str(w, input_type));
        web_event_set(e, "isComposing", js_bool(str_eq(input_type, S("insertCompositionText"))));
    }
    return web_dispatch(w, target_js(w, target), e);
}

/**
 * Fire an event of the named interface with attributes from props; false if it was canceled.
 * @param w (Web*)
 * @param target (Node*)
 * @param iface (Str)
 * @param type (Str)
 * @param i (EventInit)
 * @param props (JSValue)
 * @return (bool)
 */
bool web_dispatch_custom(Web* w, Node* target, Str iface, Str type, EventInit i, JSValue props) {
    if (target) {
        Web* t = web_of_node(target);
        if (t)
            w = t;
    }
    if (w->dead || !web_has_listener(w, type))
        return true;
    WebIfaceId id = WI_Event;
    for (int k = WI_Event; k <= web_ifaces[WI_Event].last; k++)
        if (str_eq(str_c(web_ifaces[k].name), iface))
            id = (WebIfaceId)k;
    WebEvent* e = web_event_new(w, id, type, i);
    if (js_is_object(props)) {
        JSValue keys = js_own_keys(w->cx, props);
        for (i64 k = 0, n = js_is_exception(keys) ? 0 : js_length(w->cx, keys); k < n; k++) {
            JSValue key = js_get_index(w->cx, keys, (u32)k);
            char name[64];
            Str s = js_str_atomic(w->cx, key);
            snprintf(name, sizeof name, STR_FMT, STR_ARG(s));
            JSValue v = js_get_v(w->cx, props, key);
            if (js_is_exception(v))
                js_take_exception(w->cx);
            else
                web_event_set(e, name, v);
        }
    }
    return web_dispatch(w, target_js(w, target), e);
}
