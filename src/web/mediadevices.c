#include "tracks.h"
#include <openssl/sha.h>

#define DEVICES 32
#define CAMERA PERM_BIT(PERM_CAMERA)
#define MICROPHONE PERM_BIT(PERM_MICROPHONE)

typedef struct DeviceInfo {
    WebObj o;
    CaptureDevice d;
    char id[40], group[40], label[80];
} DeviceInfo;

/**
 * Tracer of MediaDevices.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void devices_trace(JSTracer* t, void* p) { web_listeners_trace(t, &((WebTarget*)p)->ls); }

/**
 * Finalizer of MediaDevices.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void devices_done(JSRuntime* rt, void* p) { web_listeners_free(&((WebTarget*)p)->ls); }

WEB_CLASS(MediaDevices, .trace = devices_trace, .finalize = devices_done);
WEB_CLASS(MediaDeviceInfo, .trace = NULL);
WEB_CLASS(InputDeviceInfo, .trace = NULL);

WEB_GET(Navigator, mediaDevices) {
    return ((WebObj*)web_obj_new(w->w, WI_MediaDevices, sizeof(WebTarget)))->self;
}

/**
 * Write the name a device has for one site: another one for each site, in private windows and in
 * each run.
 * @param w (Web*)
 * @param device (const char*)
 * @param out (char[40])
 * @return (void)
 */
void web_site_device(Web* w, const char* device, char out[40]) {
    Buf b = {0};
    page_salt(w->page, &b);
    web_origin(w, &b);
    buf_putc(&b, 0);
    buf_puts(&b, str_c(device));
    u8 hash[SHA256_DIGEST_LENGTH];
    SHA256((const u8*)b.p, b.n, hash);
    for (int i = 0; i < 16; i++)
        snprintf(out + 2 * i, 3, "%02x", hash[i]);
    buf_free(&b);
}

WEB_OP(MediaDevices, enumerateDevices) {
    CaptureDevice all[DEVICES] = {{.camera = true}, {.camera = false}};
    Web* me                    = w->w;
    int n                      = 2;
    if (web_permission(me, PERM_CAMERA) == PERM_ALLOW ||
        web_permission(me, PERM_MICROPHONE) == PERM_ALLOW)
        n = page_devices(me->page, all, DEVICES);
    JSValue out = js_array(w->cx, NULL, 0);
    for (int pass = 0; pass < 2; pass++) {
        bool camera = pass == 1, told = false;
        PermState s = web_permission(me, camera ? PERM_CAMERA : PERM_MICROPHONE);
        for (int i = 0; i < n; i++) {
            if (all[i].camera != camera || all[i].output || s == PERM_BLOCK ||
                (told && s != PERM_ALLOW))
                continue;
            told          = true;
            DeviceInfo* d = web_obj_new(me, WI_InputDeviceInfo, sizeof *d);
            d->d.camera   = camera;
            if (s == PERM_ALLOW) {
                d->d = all[i];
                web_site_device(me, all[i].id, d->id);
                web_site_device(me, "group", d->group);
                snprintf(d->label, sizeof d->label, "%s", all[i].label);
            }
            js_array_push(w->cx, out, SELF(d));
        }
    }
    for (int i = 0; i < n && web_permission(me, PERM_MICROPHONE) == PERM_ALLOW; i++) {
        if (!all[i].output)
            continue;
        DeviceInfo* d = web_obj_new(me, WI_MediaDeviceInfo, sizeof *d);
        d->d          = all[i];
        web_site_device(me, all[i].id, d->id);
        web_site_device(me, "group", d->group);
        snprintf(d->label, sizeof d->label, "%s", all[i].label);
        js_array_push(w->cx, out, SELF(d));
    }
    return web_resolved(me, out);
}

#define DEVICE ((DeviceInfo*)w->self)

WEB_GET(MediaDeviceInfo, deviceId) { return web_str(w->w, str_c(DEVICE->id)); }

WEB_GET(MediaDeviceInfo, groupId) { return web_str(w->w, str_c(DEVICE->group)); }

WEB_GET(MediaDeviceInfo, label) { return web_str(w->w, str_c(DEVICE->label)); }

WEB_GET(MediaDeviceInfo, kind) {
    return web_str(w->w, DEVICE->d.output   ? S("audiooutput")
                         : DEVICE->d.camera ? S("videoinput")
                                            : S("audioinput"));
}

WEB_OP(MediaDeviceInfo, toJSON) { return web_default_tojson(w); }

static const char* const supported[] = {"aspectRatio",      "autoGainControl",  "deviceId",
                                        "displaySurface",   "echoCancellation", "facingMode",
                                        "frameRate",        "groupId",          "height",
                                        "noiseSuppression", "resizeMode",       "width"};

WEB_OP(MediaDevices, getSupportedConstraints) {
    JSValue o = js_object(w->cx);
    for (size_t i = 0; i < ARRAY_LEN(supported); i++)
        js_set(w->cx, o, str_c(supported[i]), JS_TRUE);
    return o;
}

typedef struct Wanted {
    f64 exact, min, max, ideal;
} Wanted;

/**
 * Return a number that may be missing.
 * @param v (const WVal*)
 * @param whole (bool)
 * @return (f64) NAN when it is
 */
static f64 number_of(const WVal* v, bool whole) { return !v->has ? NAN : whole ? v->u : v->d; }

/**
 * Read ConstrainULong or ConstrainDouble, whose dictionaries have the same order.
 * @param v (const WVal*)
 * @param whole (bool)
 * @return (Wanted)
 */
static Wanted wanted_number(const WVal* v, bool whole) {
    Wanted x = {NAN, NAN, NAN, NAN};
    if (v->has && v->kind == WT_DICT) {
        x.max   = number_of(&v->dict[WD_ConstrainDoubleRange_max], whole);
        x.min   = number_of(&v->dict[WD_ConstrainDoubleRange_min], whole);
        x.exact = number_of(&v->dict[WD_ConstrainDoubleRange_exact], whole);
        x.ideal = number_of(&v->dict[WD_ConstrainDoubleRange_ideal], whole);
    } else if (v->has)
        x.ideal = whole ? v->u : v->d;
    return x;
}

/**
 * Choose the number to go for.
 * @param x (const Wanted*)
 * @param most (f64) what can be had; 0: not known
 * @param out (f64*) 0 when nothing was said
 * @return (bool) false when it cannot be had
 */
static bool settle_number(const Wanted* x, f64 most, f64* out) {
    const f64 v    = !isnan(x->exact)   ? x->exact
                     : !isnan(x->ideal) ? x->ideal
                     : !isnan(x->min)   ? x->min
                                        : 0;
    const f64 need = !isnan(x->exact) ? x->exact : !isnan(x->min) ? x->min : 0;
    *out           = v;
    if (!isnan(x->min))
        *out = MAX(*out, x->min);
    if (!isnan(x->max))
        *out = *out > 0 ? MIN(*out, x->max) : x->max;
    if (most > 0)
        *out = MIN(*out, most);
    return !(most > 0 && need > most) && !(!isnan(x->max) && (x->max <= 0 || x->max < need));
}

/**
 * Tell whether a switch such as echoCancellation is turned off.
 * @param v (const WVal*)
 * @return (bool)
 */
static bool turned_off(const WVal* v) {
    if (v->has && v->kind == WT_DICT) {
        const WVal* exact = &v->dict[WD_ConstrainBooleanParameters_exact];
        v                 = exact->has ? exact : &v->dict[WD_ConstrainBooleanParameters_ideal];
    }
    return v->has && v->kind == WT_BOOL && !v->b;
}

/**
 * Return the name that constraints insist on, or would like.
 * @param v (const WVal*) ConstrainDOMString
 * @param must (bool*)
 * @return (Str) empty when any will do
 */
static Str wanted_name(const WVal* v, bool* must) {
    *must = false;
    if (v->has && v->kind == WT_DICT) {
        const WVal* exact = &v->dict[WD_ConstrainDOMStringParameters_exact];
        *must             = exact->has;
        v                 = exact->has ? exact : &v->dict[WD_ConstrainDOMStringParameters_ideal];
    }
    if (v->has && v->kind == WT_SEQ)
        return v->seq.n ? v->seq.v[0].s : S("");
    return v->has ? v->s : S("");
}

/**
 * Return the most that any mode of a camera has of each: width, height and pictures a second.
 * @param c (const CaptureDevice*)
 * @return (LiveFit) zero: not known
 */
static LiveFit most_of(const CaptureDevice* c) {
    LiveFit most = {0};
    for (int i = 0; i < c->n_modes; i++) {
        most.w   = MAX(most.w, c->modes[i].w);
        most.h   = MAX(most.h, c->modes[i].h);
        most.fps = MAX(most.fps, c->modes[i].fps);
    }
    return most;
}

/**
 * Return what a constraint insists on having at least.
 * @param x (const Wanted*)
 * @return (f64)
 */
static f64 needed(const Wanted* x) {
    return !isnan(x->exact) ? x->exact : !isnan(x->min) ? x->min : 0;
}

/**
 * Tell whether script said which number it would like.
 * @param x (const Wanted*)
 * @return (bool)
 */
static bool said(const Wanted* x) { return !isnan(x->exact) || !isnan(x->ideal) || !isnan(x->min); }

/**
 * Say what a camera gives when script says nothing: 640 by 480 at 30, or less where it insists.
 * @param w (Wanted*) width
 * @param h (Wanted*) height
 * @param r (Wanted*) frameRate
 * @return (void)
 */
static void usual(Wanted* w, Wanted* h, Wanted* r) {
    if (!said(w) && !said(h)) {
        const f64 k =
            MIN(MIN(1, isnan(w->max) ? 1 : w->max / 640), isnan(h->max) ? 1 : h->max / 480);
        w->ideal = 640 * k;
        h->ideal = 480 * k;
    }
    if (!said(r))
        r->ideal = 30;
}

/**
 * Tell whether one mode of a camera has all that is insisted on at once.
 * @param c (const CaptureDevice*)
 * @param need (const LiveFit*)
 * @return (bool)
 */
static bool one_mode(const CaptureDevice* c, const LiveFit* need) {
    const int at = live_mode_pick(c->modes, c->n_modes, need);
    return at < 0 || (c->modes[at].w >= need->w && c->modes[at].h >= need->h &&
                      c->modes[at].fps >= need->fps - .5);
}

/**
 * Tell how far a number is from the one that would be liked.
 * @param x (const Wanted*)
 * @param got (f64)
 * @return (f64) 0 to 1
 */
static f64 off_by(const Wanted* x, f64 got) {
    const f64 want = !isnan(x->exact) ? x->exact : x->ideal;
    return isnan(want) || (want <= 0 && got <= 0) ? 0 : fabs(got - want) / MAX(fabs(want), got);
}

/**
 * Read the size and the rate of pictures into a wish.
 * @param d (const WVal*) of MediaTrackConstraints, or NULL: nothing was said
 * @param camera (const CaptureDevice*) NULL: a screen
 * @param wish (CaptureWish*)
 * @param far_off (f64*) gets how far the wish is from the ideal, or NULL
 * @return (const char*) the constraint that cannot be met, or NULL
 */
static const char* read_size(const WVal* d, const CaptureDevice* camera, CaptureWish* wish,
                             f64* far_off) {
    static const WVal none[WD_MediaTrackConstraints_width + 1];
    d                    = d ? d : none;
    Wanted w             = wanted_number(&d[WD_MediaTrackConstraints_width], true),
           h             = wanted_number(&d[WD_MediaTrackConstraints_height], true),
           r             = wanted_number(&d[WD_MediaTrackConstraints_frameRate], false);
    const Wanted a       = wanted_number(&d[WD_MediaTrackConstraints_aspectRatio], false);
    const Wanted asked[] = {w, h, r};
    const LiveFit most   = camera ? most_of(camera) : (LiveFit){0};
    f64 width, height, rate, shape;
    if (camera)
        usual(&w, &h, &r);
    if (!settle_number(&w, most.w, &width))
        return "width";
    if (!settle_number(&h, most.h, &height))
        return "height";
    if (!settle_number(&r, most.fps > 0 ? most.fps : 60, &rate))
        return "frameRate";
    if (!settle_number(&a, 0, &shape))
        return "aspectRatio";
    if (shape <= 0)
        shape = width >= 960 || height >= 540 ? 16. / 9 : 4. / 3;
    if (width > 0 && height <= 0)
        height = width / shape;
    else if (height > 0 && width <= 0)
        width = height * shape;
    wish->w            = (int)lround(CLAMP(width, 0, 7680));
    wish->h            = (int)lround(CLAMP(height, 0, 4320));
    wish->fps          = rate;
    const LiveFit need = {(int)needed(&asked[0]), (int)needed(&asked[1]), needed(&asked[2])};
    if (camera && !one_mode(camera, &need))
        return "width";
    const LiveFit got = {wish->w, wish->h, wish->fps};
    const int at      = camera ? live_mode_pick(camera->modes, camera->n_modes, &got) : -1;
    if (at >= 0)
        wish->fps = MIN(wish->fps, camera->modes[at].fps);
    if (far_off)
        *far_off =
            off_by(&asked[0], wish->w) + off_by(&asked[1], wish->h) + off_by(&asked[2], wish->fps);
    return NULL;
}

/**
 * Tell which way a camera looks, as constraints name it.
 * @param c (const CaptureDevice*)
 * @return (Str)
 */
static Str facing_of(const CaptureDevice* c) {
    return c->facing == FACING_ENVIRONMENT ? S("environment") : S("user");
}

/**
 * Judge one device by what script asked for.
 * @param w (Web*)
 * @param c (const CaptureDevice*)
 * @param d (const WVal*) of MediaTrackConstraints, or NULL
 * @param wish (CaptureWish*)
 * @param far_off (f64*) gets how far it is from the ideal
 * @return (const char*) the constraint that it cannot meet, or NULL
 */
static const char* judge(Web* w, const CaptureDevice* c, const WVal* d, CaptureWish* wish,
                         f64* far_off) {
    bool must_name = false, must_face = false;
    Str name = S(""), facing = S("");
    char id[40];
    if (d) {
        name   = wanted_name(&d[WD_MediaTrackConstraints_deviceId], &must_name);
        facing = wanted_name(&d[WD_MediaTrackConstraints_facingMode], &must_face);
    }
    web_site_device(w, c->id, id);
    const bool named = !name.n || str_eq(str_c(id), name);
    const bool faces = !c->camera || !facing.n || str_eq(facing, facing_of(c));
    *far_off         = 0;
    if (must_name && !named)
        return "deviceId";
    if (must_face && !faces)
        return "facingMode";
    const char* bad = c->camera ? read_size(d, c, wish, far_off) : NULL;
    *far_off += (named ? 0 : 10) + (faces ? 0 : 1);
    return bad;
}

/**
 * Turn what script asked for into a wish, for the device that comes nearest to it.
 * @param w (Web*)
 * @param camera (bool)
 * @param v (const WVal*) boolean or MediaTrackConstraints
 * @param wish (CaptureWish*)
 * @param label (char*) 80 bytes; gets the name of the device
 * @return (const char*) the constraint that cannot be met, "" when there is no device; NULL: fine
 */
static const char* read_wish(Web* w, bool camera, const WVal* v, CaptureWish* wish, char* label) {
    CaptureDevice all[DEVICES];
    const int n     = page_devices(w->page, all, DEVICES);
    const WVal* d   = v->kind == WT_DICT ? v->dict : NULL;
    const char* bad = "";
    f64 best        = INFINITY;
    *wish           = (CaptureWish){.what = camera ? PERM_CAMERA : PERM_MICROPHONE};
    for (int i = 0; i < n; i++) {
        CaptureWish trial = *wish;
        f64 far_off;
        if (all[i].camera != camera || all[i].output)
            continue;
        const char* why = judge(w, &all[i], d, &trial, &far_off);
        if (why && !*bad)
            bad = why;
        if (why || far_off >= best)
            continue;
        best  = far_off;
        *wish = trial;
        memcpy(wish->device, all[i].id, sizeof wish->device);
        memcpy(label, all[i].label, sizeof all[i].label);
    }
    if (best == INFINITY)
        return bad;
    wish->raw = !camera && d && turned_off(&d[WD_MediaTrackConstraints_echoCancellation]);
    return NULL;
}

/**
 * Return a promise that is rejected because a constraint cannot be met.
 * @param w (WCall*)
 * @param which (const char*) "" when there is no device
 * @return (JSValue)
 */
static JSValue not_met(WCall* w, const char* which) {
    return web_rejected(w->w, *which ? web_overconstrained(w->w, str_c(which), S(""))
                                     : web_dom_exception(w->w, S("NotFoundError"),
                                                         S("Requested device not found")));
}

/**
 * Set a member to an object with the least and the most of something.
 * @param w (Web*)
 * @param o (JSValue)
 * @param name (const char*)
 * @param min (f64)
 * @param max (f64)
 * @return (void)
 */
static void put_range(Web* w, JSValue o, const char* name, f64 min, f64 max) {
    JSValue r = js_object(w->cx);
    js_set(w->cx, r, S("max"), js_number(max));
    js_set(w->cx, r, S("min"), js_number(min));
    js_set(w->cx, o, str_c(name), r);
}

/**
 * Set a member to an array of the two booleans.
 * @param w (Web*)
 * @param o (JSValue)
 * @param name (const char*)
 * @return (void)
 */
static void put_either(Web* w, JSValue o, const char* name) {
    const JSValue v[] = {JS_TRUE, JS_FALSE};
    js_set(w->cx, o, str_c(name), js_array(w->cx, v, 2));
}

/**
 * Describe what a device can do.
 * @param w (Web*)
 * @param c (const CaptureDevice*)
 * @return (JSValue)
 */
static JSValue abilities(Web* w, const CaptureDevice* c) {
    JSValue o = js_object(w->cx);
    char id[40];
    web_site_device(w, c->id, id);
    js_set(w->cx, o, S("deviceId"), web_str(w, str_c(id)));
    web_site_device(w, "group", id);
    js_set(w->cx, o, S("groupId"), web_str(w, str_c(id)));
    if (c->camera) {
        const LiveFit most   = most_of(c);
        const JSValue facing = c->facing ? web_str(w, facing_of(c)) : JS_UNDEFINED;
        put_range(w, o, "width", 1, most.w ? most.w : 1920);
        put_range(w, o, "height", 1, most.h ? most.h : 1080);
        put_range(w, o, "frameRate", 1, most.fps > 0 ? most.fps : 30);
        js_set(w->cx, o, S("facingMode"), js_array(w->cx, &facing, c->facing ? 1 : 0));
    } else {
        put_either(w, o, "echoCancellation");
        put_either(w, o, "noiseSuppression");
        put_either(w, o, "autoGainControl");
        put_range(w, o, "channelCount", 1, 1);
        put_range(w, o, "sampleRate", LIVE_RATE, LIVE_RATE);
    }
    return o;
}

WEB_OP(InputDeviceInfo, getCapabilities) {
    return DEVICE->id[0] ? abilities(w->w, &DEVICE->d) : js_object(w->cx);
}

/**
 * Find the device that a track records.
 * @param w (Web*)
 * @param t (const Track*)
 * @param out (CaptureDevice*)
 * @return (bool) false: it records none, or the device is gone
 */
static bool device_of(Web* w, const Track* t, CaptureDevice* out) {
    CaptureDevice all[DEVICES];
    const int n = t->device[0] ? page_devices(w->page, all, DEVICES) : 0;
    for (int i = 0; i < n; i++)
        if (!all[i].output && !strcmp(all[i].id, t->device)) {
            *out = all[i];
            return true;
        }
    return false;
}

/**
 * MediaStreamTrack.getCapabilities.
 * @param w (Web*)
 * @param t (const Track*)
 * @return (JSValue)
 */
JSValue web_track_abilities(Web* w, const Track* t) {
    CaptureDevice c;
    return device_of(w, t, &c) ? abilities(w, &c) : js_object(w->cx);
}

/**
 * MediaStreamTrack.getSettings.
 * @param w (Web*)
 * @param t (const Track*)
 * @return (JSValue)
 */
JSValue web_track_settings(Web* w, const Track* t) {
    JSValue o = js_object(w->cx);
    int width, height;
    f64 rate;
    char id[40];
    if (t->device[0]) {
        web_site_device(w, t->device, id);
        js_set(w->cx, o, S("deviceId"), web_str(w, str_c(id)));
        web_site_device(w, "group", id);
        js_set(w->cx, o, S("groupId"), web_str(w, str_c(id)));
    }
    live_size(t->src, &width, &height, &rate);
    if (t->video && width) {
        js_set(w->cx, o, S("width"), js_int(width));
        js_set(w->cx, o, S("height"), js_int(height));
        js_set(w->cx, o, S("aspectRatio"), js_number((f64)width / height));
        js_set(w->cx, o, S("frameRate"), js_number(t->wish.fps > 0 ? t->wish.fps : 30));
        js_set(w->cx, o, S("resizeMode"), web_str(w, S("crop-and-scale")));
    }
    CaptureDevice c;
    if (t->video && device_of(w, t, &c) && c.facing)
        js_set(w->cx, o, S("facingMode"), web_str(w, facing_of(&c)));
    if (t->what == PERM_SCREEN)
        js_set(w->cx, o, S("displaySurface"),
               web_str(w, t->wish.self ? S("browser") : S("monitor")));
    if (t->what == PERM_MICROPHONE) {
        js_set(w->cx, o, S("echoCancellation"), js_bool(!t->wish.raw));
        js_set(w->cx, o, S("noiseSuppression"), js_bool(!t->wish.raw));
        js_set(w->cx, o, S("autoGainControl"), js_bool(!t->wish.raw));
        js_set(w->cx, o, S("channelCount"), js_int(1));
        js_set(w->cx, o, S("sampleRate"), js_int(LIVE_RATE));
        js_set(w->cx, o, S("sampleSize"), js_int(16));
        js_set(w->cx, o, S("latency"), js_number(.01));
    }
    return o;
}

/**
 * MediaStreamTrack.applyConstraints: pictures of another size, or sound without the processing.
 * @param w (WCall*)
 * @param t (Track*)
 * @return (JSValue)
 */
JSValue web_track_constrain(WCall* w, Track* t) {
    const WVal* d    = w->a[0].dict;
    CaptureWish wish = t->wish;
    CaptureDevice c;
    if (t->ended || !w->a[0].has)
        return web_resolved(w->w, JS_UNDEFINED);
    const bool known = t->what == PERM_CAMERA && device_of(w->w, t, &c);
    const char* bad  = t->video ? read_size(d, known ? &c : NULL, &wish, NULL) : NULL;
    if (bad)
        return not_met(w, bad);
    wish.raw = turned_off(&d[WD_MediaTrackConstraints_echoCancellation]);
    if (t->what == PERM_CAMERA || t->what == PERM_MICROPHONE) {
        LiveSource* from = page_record(w->w->page, &wish);
        if (!from)
            return not_met(w, "deviceId");
        live_refit(t->src, from, &(LiveFit){0});
        live_unref(from);
    }
    t->wish        = wish;
    t->constraints = w->a[0].v;
    return web_resolved(w->w, JS_UNDEFINED);
}

/**
 * End the tracks of a stream that did not come to be, and say why.
 * @param w (Web*)
 * @param opening (JSValue) [promise, stream]
 * @param name (Str) of the exception
 * @param msg (Str)
 * @return (void)
 */
static void opening_failed(Web* w, JSValue opening, Str name, Str msg) {
    JSValue promise = js_get_index(w->cx, opening, 0);
    const Stream* s = web_unwrap(js_get_index(w->cx, opening, 1), WI_MediaStream);
    Track* t;
    for (u32 i = 0; (t = web_stream_track(w, s, i)); i++) {
        t->opening = 0;
        web_track_end(w, t);
    }
    js_reject(w->cx, promise, web_dom_exception(w, name, msg));
    HOLD(opening);
}

/**
 * Something came from a device: when that is so for all tracks, script gets the stream.
 * @param w (Web*)
 * @param t (Track*)
 * @return (void)
 */
void web_track_opened(Web* w, Track* t) {
    JSValue opening = t->opening;
    JSValue stream  = js_get_index(w->cx, opening, 1);
    const Stream* s = web_unwrap(stream, WI_MediaStream);
    t->opening      = 0;
    for (u32 i = 0; (t = web_stream_track(w, s, i)); i++)
        if (t->opening)
            return;
    js_resolve(w->cx, js_get_index(w->cx, opening, 0), stream);
    HOLD(opening);
}

/**
 * A device did not open, or the user closed the picker.
 * @param w (Web*)
 * @param t (Track*)
 * @return (void)
 */
void web_track_lost(Web* w, Track* t) {
    const bool screen = t->what == PERM_SCREEN;
    opening_failed(w, t->opening, screen ? S("NotAllowedError") : S("NotReadableError"),
                   screen ? S("Permission denied") : S("Could not start the device"));
}

typedef struct Request {
    CaptureWish wish;
    char label[80];
} Request;

/**
 * WebAskFn: open what the user has allowed.
 * @param w (Web*)
 * @param data (JSValue) [promise, stream, buffer of Request or null, the same for the microphone,
 * constraints of each]
 * @param granted (u32)
 * @return (void)
 */
static void media_answer(Web* w, JSValue data, u32 granted) {
    Request all[2];
    bool has[2] = {false, false}, ok = true;
    JSValue opening = js_array(w->cx, NULL, 0);
    Stream* s       = web_stream_new(w);
    js_array_push(w->cx, opening, js_get_index(w->cx, data, 0));
    js_array_push(w->cx, opening, SELF(s));
    for (u32 i = 0; i < 2; i++) {
        size_t n = 0;
        u8* p    = NULL;
        js_buffer_bytes(js_get_index(w->cx, data, 1 + i), &p, &n, NULL, NULL);
        has[i] = p && n == sizeof *all;
        if (has[i]) {
            memcpy(&all[i], p, n);
            ok &= (granted & PERM_BIT(all[i].wish.what)) != 0;
        }
    }
    if (!ok) {
        opening_failed(w, opening, S("NotAllowedError"), S("Permission denied"));
        return;
    }
    if (!js_is_null(js_get_index(w->cx, data, 5))) {
        Arena ar       = {0};
        const Str name = js_to_str(w->cx, js_get_index(w->cx, data, 5), &ar);
        js_reject(w->cx, js_get_index(w->cx, data, 0), web_overconstrained(w, name, S("")));
        arena_free(&ar);
        return;
    }
    for (int i = 1; i >= 0; i--) {
        LiveSource* from = has[i] ? page_record(w->page, &all[i].wish) : NULL;
        if (has[i] && !from) {
            opening_failed(w, opening, S("NotReadableError"), S("Could not start the device"));
            return;
        }
        if (!from)
            continue;
        Track* t = web_track_new(w, i == 0, from);
        live_unref(from);
        t->what = (u8)all[i].wish.what;
        t->wish = all[i].wish;
        memcpy(t->device, all[i].wish.device, sizeof t->device);
        memcpy(t->label, all[i].label, sizeof t->label);
        t->constraints = js_get_index(w->cx, data, (u32)(3 + i));
        t->opening     = opening;
        web_stream_add(w, s, t);
    }
    web_tell_capture(w);
    HOLD(opening);
}

/**
 * Ask the user, and open what was asked for when the answer is yes.
 * @param w (WCall*)
 * @param r (const Request[2]) for pictures and for sound
 * @param has (const bool[2])
 * @param v (const WVal* const[2]) what script gave for each
 * @param bad (const char*) what cannot be met, told after the yes; NULL: nothing
 * @return (JSValue)
 */
static JSValue request(WCall* w, const Request r[2], const bool has[2], const WVal* const v[2],
                       const char* bad) {
    JSValue data[] = {
        js_promise_new(w->cx), JS_NULL, JS_NULL, 0, 0, bad ? web_str(w->w, str_c(bad)) : JS_NULL};
    u32 what = 0;
    for (int i = 0; i < 2; i++) {
        if (!has[i])
            continue;
        what |= PERM_BIT(r[i].wish.what);
        data[1 + i] = js_arraybuffer(w->cx, &r[i], sizeof r[i]);
        data[3 + i] = v[i]->kind == WT_DICT ? v[i]->v : js_object(w->cx);
    }
    web_ask(w->w, what, media_answer, js_array(w->cx, data, ARRAY_LEN(data)));
    return data[0];
}

WEB_OP(MediaDevices, getUserMedia) {
    const WVal* d       = w->a[0].dict;
    const WVal* want[2] = {&d[WD_MediaStreamConstraints_video],
                           &d[WD_MediaStreamConstraints_audio]};
    Request r[2]        = {0};
    const char* late    = NULL;
    bool has[2];
    for (int i = 0; i < 2; i++)
        has[i] = want[i]->has && (want[i]->kind != WT_BOOL || want[i]->b);
    if (!has[0] && !has[1])
        return web_type_error(w, "At least one of audio and video must be requested");
    for (int i = 0; i < 2; i++)
        if (has[i] && web_permission(w->w, i ? PERM_MICROPHONE : PERM_CAMERA) == PERM_BLOCK)
            return web_denied(w, "Permission denied");
    for (int i = 0; i < 2; i++) {
        const char* bad = has[i] ? read_wish(w->w, i == 0, want[i], &r[i].wish, r[i].label) : NULL;
        if (!bad)
            continue;
        const bool known = web_permission(w->w, i ? PERM_MICROPHONE : PERM_CAMERA) == PERM_ALLOW;
        if (known || !*bad)
            return not_met(w, bad);
        late = bad;
    }
    return request(w, r, has, want, late);
}

WEB_OP(MediaDevices, getDisplayMedia) {
    const WVal* d       = w->a[0].dict;
    const WVal* video   = &d[WD_DisplayMediaStreamOptions_video];
    const WVal* want[2] = {video, video};
    const f64 active    = w->w->page ? page_last_activation(w->w->page) : 0;
    Request r[2]        = {
        {.wish  = {.what = PERM_SCREEN, .self = d[WD_DisplayMediaStreamOptions_preferCurrentTab].b},
         .label = "Screen"}};
    if (video->kind == WT_BOOL && !video->b)
        return web_type_error(w, "video must be requested");
    if (web_permission(w->w, PERM_SCREEN) == PERM_BLOCK)
        return web_denied(w, "Permission denied");
    if (!(active > 0) || now_ms() - active > 5000)
        return web_rejected(w->w, web_dom_exception(w->w, S("InvalidStateError"),
                                                    S("It needs a click of the user")));
    const char* bad =
        video->kind == WT_DICT ? read_size(video->dict, NULL, &r[0].wish, NULL) : NULL;
    if (bad)
        return not_met(w, bad);
    return request(w, r, (bool[]){true, false}, want, NULL);
}
