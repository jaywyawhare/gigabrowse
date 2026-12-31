#include "event.h"

typedef struct Finger {
    WebObj o;
    i32 id;
    JSValue target;
    f64 client_x, client_y, screen_x, screen_y, page_x, page_y;
    f32 radius_x, radius_y, rotation, force, altitude, azimuth;
} Finger;

typedef struct FingerList {
    WebObj o;
    VEC(JSValue) v;
} FingerList;

#define EV ((WebEvent*)w->self)
#define TOUCH ((Finger*)w->self)
#define LIST ((FingerList*)w->self)

/**
 * Mark the target of a Touch.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void finger_trace(JSTracer* t, void* p) { js_trace(t, ((Finger*)p)->target); }

/**
 * Mark the Touch objects of a TouchList.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void list_trace(JSTracer* t, void* p) {
    FingerList* l = p;
    for (size_t i = 0; i < l->v.n; i++)
        js_trace(t, l->v.p[i]);
}

/**
 * Free the array of a collected TouchList.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void list_free(JSRuntime* rt, void* p) { vec_free(&((FingerList*)p)->v); }

/**
 * Return the number of touches, for indexed access.
 * @param w (Web*)
 * @param p (void*)
 * @return (u32)
 */
static u32 list_n(Web* w, void* p) { return (u32)((FingerList*)p)->v.n; }

/**
 * Return touch i, or JS_EMPTY past the end.
 * @param w (Web*)
 * @param p (void*)
 * @param i (u32)
 * @return (JSValue)
 */
static JSValue list_at(Web* w, void* p, u32 i) {
    FingerList* l = p;
    return i < l->v.n ? l->v.p[i] : JS_EMPTY;
}

static const WebLegacy list_legacy = {.length = list_n, .item = list_at};
WEB_CLASS(Touch, .trace = finger_trace);
WEB_CLASS(TouchList, .trace = list_trace, .finalize = list_free, .legacy = &list_legacy);

/**
 * Make a TouchList of n Touch objects.
 * @param w (Web*)
 * @param items (const JSValue*)
 * @param n (u32)
 * @return (JSValue)
 */
static JSValue list_new(Web* w, const JSValue* items, u32 n) {
    FingerList* l = web_obj_new(w, WI_TouchList, sizeof *l);
    for (u32 i = 0; i < n; i++)
        vec_push(&l->v, items[i]);
    return l->o.self;
}

/**
 * Make a Touch from the parts a page or the host gives.
 * @param w (Web*)
 * @param id (i32)
 * @param target (JSValue)
 * @param client_x (f64)
 * @param client_y (f64)
 * @param screen_x (f64)
 * @param screen_y (f64)
 * @param page_x (f64)
 * @param page_y (f64)
 * @return (JSValue)
 */
static JSValue finger_new(Web* w, i32 id, JSValue target, f64 client_x, f64 client_y, f64 screen_x,
                          f64 screen_y, f64 page_x, f64 page_y) {
    Finger* f     = web_obj_new(w, WI_Touch, sizeof *f);
    f->id         = id;
    f->target     = js_is_object(target) ? target : JS_NULL;
    f->client_x   = client_x;
    f->client_y   = client_y;
    f->screen_x   = screen_x;
    f->screen_y   = screen_y;
    f->page_x     = page_x;
    f->page_y     = page_y;
    f->altitude   = (f32)(M_PI / 2);
    return f->o.self;
}

WEB_CTOR(Touch) {
    const WVal* d = w->a[0].dict;
    JSValue v     = finger_new(w->w, (i32)d[WD_TouchInit_identifier].i, d[WD_TouchInit_target].v,
                               d[WD_TouchInit_clientX].d, d[WD_TouchInit_clientY].d,
                               d[WD_TouchInit_screenX].d, d[WD_TouchInit_screenY].d,
                               d[WD_TouchInit_pageX].d, d[WD_TouchInit_pageY].d);
    Finger* f     = web_unwrap(v, WI_Touch);
    if (f) {
        f->radius_x = (f32)d[WD_TouchInit_radiusX].d;
        f->radius_y = (f32)d[WD_TouchInit_radiusY].d;
        f->rotation = (f32)d[WD_TouchInit_rotationAngle].d;
        f->force    = (f32)d[WD_TouchInit_force].d;
        if (d[WD_TouchInit_altitudeAngle].has)
            f->altitude = (f32)d[WD_TouchInit_altitudeAngle].d;
        f->azimuth = (f32)d[WD_TouchInit_azimuthAngle].d;
    }
    return v;
}

WEB_GET(Touch, identifier) { return js_int(TOUCH->id); }

WEB_GET(Touch, target) { return TOUCH->target ? TOUCH->target : JS_NULL; }

WEB_GET(Touch, screenX) { return js_number(TOUCH->screen_x); }

WEB_GET(Touch, screenY) { return js_number(TOUCH->screen_y); }

WEB_GET(Touch, clientX) { return js_number(TOUCH->client_x); }

WEB_GET(Touch, clientY) { return js_number(TOUCH->client_y); }

WEB_GET(Touch, pageX) { return js_number(TOUCH->page_x); }

WEB_GET(Touch, pageY) { return js_number(TOUCH->page_y); }

WEB_GET(Touch, radiusX) { return js_number(TOUCH->radius_x); }

WEB_GET(Touch, radiusY) { return js_number(TOUCH->radius_y); }

WEB_GET(Touch, rotationAngle) { return js_number(TOUCH->rotation); }

WEB_GET(Touch, force) { return js_number(TOUCH->force); }

WEB_GET(Touch, altitudeAngle) { return js_number(TOUCH->altitude); }

WEB_GET(Touch, azimuthAngle) { return js_number(TOUCH->azimuth); }

WEB_GET(Touch, touchType) { return web_str(w->w, S("direct")); }

WEB_GET(TouchList, length) { return js_int((i32)LIST->v.n); }

WEB_OP(TouchList, item) {
    JSValue v = list_at(w->w, w->self, w->a[0].u);
    return v ? v : JS_NULL;
}

/**
 * Return a TouchList for an event slot that may still be an array from a constructor.
 * @param w (WCall*)
 * @param name (const char*)
 * @return (JSValue)
 */
static JSValue event_list(WCall* w, const char* name) {
    JSValue* slot = web_same(w->w, w->self, EV->o.iface, name);
    if (*slot && web_unwrap(*slot, WI_TouchList))
        return *slot;
    JSValue src = web_event_get(EV, name);
    JSValue items[16];
    u32 n = 0;
    if (js_is_object(src) && !web_unwrap(src, WI_TouchList)) {
        for (i64 i = 0, m = js_length(w->cx, src); i < m && n < ARRAY_LEN(items); i++)
            items[n++] = js_get_index(w->cx, src, (u32)i);
    }
    *slot = list_new(w->w, items, n);
    return *slot;
}

WEB_GET(TouchEvent, touches) { return event_list(w, "touches"); }

WEB_GET(TouchEvent, targetTouches) { return event_list(w, "targetTouches"); }

WEB_GET(TouchEvent, changedTouches) { return event_list(w, "changedTouches"); }

/**
 * Make a TouchList from a converted sequence of Touch objects.
 * @param w (Web*)
 * @param seq (const WVal*)
 * @return (JSValue)
 */
JSValue web_touch_list(Web* w, const WVal* seq) {
    JSValue items[TOUCH_MAX];
    u32 n = 0;
    if (seq && seq->seq.n)
        for (u32 i = 0; i < seq->seq.n && n < ARRAY_LEN(items); i++)
            items[n++] = seq->seq.v[i].v;
    return list_new(w, items, n);
}

/**
 * Fill the Touch lists of a TouchEvent made by a script.
 * @param w (Web*)
 * @param e (WebEvent*)
 * @param touches (const WVal*)
 * @param target (const WVal*)
 * @param changed (const WVal*)
 * @return (void)
 */
void web_touch_constructed(Web* w, WebEvent* e, const WVal* touches, const WVal* target,
                           const WVal* changed) {
    *web_same(w, e, WI_TouchEvent, "touches")        = web_touch_list(w, touches);
    *web_same(w, e, WI_TouchEvent, "targetTouches")  = web_touch_list(w, target);
    *web_same(w, e, WI_TouchEvent, "changedTouches") = web_touch_list(w, changed);
}

/**
 * Make a Touch for one finger of a trusted event.
 * @param w (Web*)
 * @param p (const TouchPoint*)
 * @return (JSValue)
 */
static JSValue point_touch(Web* w, const TouchPoint* p) {
    return finger_new(w, p->id, p->target ? web_wrap_node(w, p->target) : JS_NULL, p->x, p->y,
                      p->screen_x, p->screen_y, p->page_x, p->page_y);
}

/**
 * Fill the three Touch lists of a trusted TouchEvent.
 * @param w (Web*)
 * @param e (WebEvent*)
 * @param target (Node*)
 * @param t (const TouchInfo*)
 * @return (void)
 */
static void set_lists(Web* w, WebEvent* e, Node* target, const TouchInfo* t) {
    JSValue all[TOUCH_MAX], mine[TOUCH_MAX], now[TOUCH_MAX];
    u32 na = 0, nm = 0, nn = 0;
    for (int i = 0; i < t->n && i < TOUCH_MAX; i++) {
        JSValue v = point_touch(w, &t->p[i]);
        bool gone = t->phase == TOUCH_END && t->p[i].id == t->changed;
        if (!gone && t->phase != TOUCH_CANCEL)
            all[na++] = v;
        if (!gone && t->phase != TOUCH_CANCEL && t->p[i].target == target)
            mine[nm++] = v;
        if (t->p[i].id == t->changed || t->phase == TOUCH_CANCEL)
            now[nn++] = v;
    }
    *web_same(w, e, WI_TouchEvent, "touches")        = list_new(w, all, na);
    *web_same(w, e, WI_TouchEvent, "targetTouches")  = list_new(w, mine, nm);
    *web_same(w, e, WI_TouchEvent, "changedTouches") = list_new(w, now, nn);
}

/**
 * Fire a touch event at target; false if it was canceled.
 * @param w (Web*)
 * @param target (Node*)
 * @param type (Str)
 * @param t (const TouchInfo*)
 * @return (bool)
 */
bool web_dispatch_touch(Web* w, Node* target, Str type, const TouchInfo* t) {
    if (target) {
        Web* own = web_of_node(target);
        if (own)
            w = own;
    }
    if (w->dead || !web_has_listener(w, type))
        return true;
    bool cancel = t->phase != TOUCH_CANCEL;
    WebEvent* e = web_event_new(w, WI_TouchEvent, type, (EventInit){true, cancel, true});
    web_event_set(e, "view", web_window(w));
    web_event_set(e, "ctrlKey", js_bool(t->ctrl));
    web_event_set(e, "shiftKey", js_bool(t->shift));
    web_event_set(e, "altKey", js_bool(t->alt));
    web_event_set(e, "metaKey", js_bool(t->meta));
    set_lists(w, e, target, t);
    return web_dispatch_node(w, target, e);
}
