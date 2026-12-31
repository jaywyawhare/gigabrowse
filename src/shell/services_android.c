#include "java_android.h"
#include "livemedia.h"
#include "os.h"
#include "permit.h"
#include "shell.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

enum {
    PERM_OK        = 0,
    FLAG_IMMUTABLE = 0x04000000,
    FLAG_UPDATE    = 0x08000000,
    NV21           = 17,
    MIC            = 1,
    MONO           = 16,
    PCM16          = 2,
    CAM_BACK       = 0,
    CAM_FRONT      = 1,
    SDK_TIRAMISU   = 33,
    NOT_EXPORTED   = 4,
    ASK_WAIT_MS    = 1500
};

typedef struct Note {
    u32 key, replaces;
    Str title, body, site;
    char t[301], b[1001], s[81];
    bool silent, ok, kept;
} Note;

static struct {
    bool asked[4], denied[4], saw_dialog[4], locating, watching, notes, clicks;
    f64 asked_at[4];
    jobject camera, texture, recorder, listener, receiver;
    LiveSource* picture;
    LiveSource* sound;
    pthread_t mic;
    _Atomic bool mic_over;
    int cam_w, cam_h, mic_hz;
    Note pending;
    bool has_pending;
} g_svc;

/**
 * Return the Android permission of ours.
 * @param what (Permission)
 * @return (const char*) NULL when the system does not ask
 */
static const char* perm_name(Permission what) {
    static const char* const names[] = {[PERM_LOCATION] = "android.permission.ACCESS_FINE_LOCATION",
                                        [PERM_NOTIFY]   = "android.permission.POST_NOTIFICATIONS",
                                        [PERM_CAMERA]   = "android.permission.CAMERA",
                                        [PERM_MICROPHONE] = "android.permission.RECORD_AUDIO"};
    return what < ARRAY_LEN(names) ? names[what] : NULL;
}

/**
 * Return the SDK of the phone.
 * @param e (JNIEnv*)
 * @return (jint)
 */
static jint sdk_of(JNIEnv* e) {
    jclass k   = (*e)->FindClass(e, "android/os/Build$VERSION");
    jfieldID f = k ? (*e)->GetStaticFieldID(e, k, "SDK_INT", "I") : NULL;
    return f ? (*e)->GetStaticIntField(e, k, f) : 0;
}

/**
 * Tell whether the activity holds a permission.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param name (const char*)
 * @return (bool)
 */
static bool has_perm(JNIEnv* e, jobject activity, const char* name) {
    return java_ask_int(e, activity, "checkSelfPermission", "(Ljava/lang/String;)I",
                        java_text(e, str_c(name))) == PERM_OK;
}

typedef struct Ask {
    Permission what;
    bool ask, granted, rationale, focused;
} Ask;

/**
 * Ask the activity for one or two permissions.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param a (const char*)
 * @param b (const char*) or NULL
 * @param code (jint)
 * @return (void)
 */
static void request_perms(JNIEnv* e, jobject activity, const char* a, const char* b, jint code) {
    jclass face    = (*e)->FindClass(e, "java/lang/String");
    jobjectArray n = face ? (*e)->NewObjectArray(e, b ? 2 : 1, face, NULL) : NULL;
    if (!n)
        return;
    (*e)->SetObjectArrayElement(e, n, 0, java_text(e, str_c(a)));
    if (b)
        (*e)->SetObjectArrayElement(e, n, 1, java_text(e, str_c(b)));
    java_tell(e, activity, "requestPermissions", "([Ljava/lang/String;I)V", n, code);
}

/**
 * Job: read or request a permission of the system.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Ask
 * @return (void)
 */
static void do_access(JNIEnv* e, jobject activity, void* ud) {
    Ask* a           = ud;
    const char* name = perm_name(a->what);
    if (!name)
        return;
    if (a->what == PERM_NOTIFY && sdk_of(e) < SDK_TIRAMISU) {
        a->granted = true;
        return;
    }
    a->granted = has_perm(e, activity, name);
    if (a->what == PERM_LOCATION && !a->granted)
        a->granted = has_perm(e, activity, "android.permission.ACCESS_COARSE_LOCATION");
    a->rationale = java_ask_int(e, activity, "shouldShowRequestPermissionRationale",
                                "(Ljava/lang/String;)Z", java_text(e, str_c(name)));
    a->focused   = java_ask_int(e, activity, "hasWindowFocus", "()Z");
    if (a->granted || !a->ask || g_svc.asked[a->what])
        return;
    if (a->what == PERM_LOCATION)
        request_perms(e, activity, name, "android.permission.ACCESS_COARSE_LOCATION",
                      (jint)a->what);
    else
        request_perms(e, activity, name, NULL, (jint)a->what);
    g_svc.asked[a->what]    = true;
    g_svc.asked_at[a->what] = now_ms();
}

/**
 * Services.access: the permission of the system, asked of the user when wanted.
 * @param what (Permission)
 * @param ask (bool)
 * @return (PermState)
 */
static PermState access_to(Permission what, bool ask) {
    Ask a = {.what = what, .ask = ask};
    if (what > PERM_MICROPHONE)
        return PERM_BLOCK;
    java_ui(do_access, &a);
    if (a.granted) {
        g_svc.denied[what] = false;
        return PERM_ALLOW;
    }
    if (!g_svc.asked[what])
        return PERM_ASK;
    if (!a.focused) {
        g_svc.saw_dialog[what] = true;
        return PERM_ASK;
    }
    if (a.rationale || g_svc.saw_dialog[what] || now_ms() - g_svc.asked_at[what] > ASK_WAIT_MS) {
        g_svc.denied[what] = true;
        return PERM_BLOCK;
    }
    return PERM_ASK;
}

/**
 * Read a double, a float or a long of a Location.
 * @param e (JNIEnv*)
 * @param loc (jobject)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (f64)
 */
static f64 loc_num(JNIEnv* e, jobject loc, const char* name, const char* sig) {
    jmethodID m = (*e)->GetMethodID(e, (*e)->GetObjectClass(e, loc), name, sig);
    if (!m || java_threw(e))
        return NAN;
    if (sig[2] == 'F')
        return (*e)->CallFloatMethod(e, loc, m);
    if (sig[2] == 'J')
        return (f64)(*e)->CallLongMethod(e, loc, m);
    return (*e)->CallDoubleMethod(e, loc, m);
}

/**
 * Hand a Location of the system to the pages.
 * @param e (JNIEnv*)
 * @param loc (jobject) or NULL
 * @return (void)
 */
static void take_fix(JNIEnv* e, jobject loc) {
    f64 lat, lon, acc, alt, course, speed, when;
    if (!loc)
        return;
    lat = loc_num(e, loc, "getLatitude", "()D");
    lon = loc_num(e, loc, "getLongitude", "()D");
    acc = java_ask_int(e, loc, "hasAccuracy", "()Z") ? loc_num(e, loc, "getAccuracy", "()F") : 0;
    alt = java_ask_int(e, loc, "hasAltitude", "()Z") ? loc_num(e, loc, "getAltitude", "()D") : NAN;
    course = java_ask_int(e, loc, "hasBearing", "()Z") ? loc_num(e, loc, "getBearing", "()F") : NAN;
    speed  = java_ask_int(e, loc, "hasSpeed", "()Z") ? loc_num(e, loc, "getSpeed", "()F") : NAN;
    when   = loc_num(e, loc, "getTime", "()J");
    if (acc < 0)
        return;
    service_fix(&(GeoFix){.lat          = lat,
                          .lon          = lon,
                          .accuracy     = acc,
                          .alt          = alt,
                          .alt_accuracy = NAN,
                          .heading      = course,
                          .speed        = speed,
                          .when         = when > 0 ? when : wall_ms()});
}

/**
 * LocationListener: a new position, as one Location or as a list of them.
 * @param e (JNIEnv*)
 * @param args (jobjectArray)
 * @return (void)
 */
static void on_located(JNIEnv* e, jobjectArray args) {
    jobject first, loc;
    jclass k;
    if (!args || (*e)->GetArrayLength(e, args) < 1)
        return;
    first = (*e)->GetObjectArrayElement(e, args, 0);
    k     = (*e)->FindClass(e, "android/location/Location");
    if (first && k && (*e)->IsInstanceOf(e, first, k)) {
        take_fix(e, first);
        return;
    }
    if (!first || java_ask_int(e, first, "size", "()I") < 1)
        return;
    loc = java_ask(e, first, "get", "(I)Ljava/lang/Object;",
                   java_ask_int(e, first, "size", "()I") - 1);
    take_fix(e, loc);
}

/**
 * Job: start or stop updates of the position, and take the last one.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) bool*
 * @return (void)
 */
static void do_locate(JNIEnv* e, jobject activity, void* ud) {
    const bool on   = *(bool*)ud;
    jobject manager = java_service(e, activity, "location");
    jobject loc;
    if (!manager)
        return;
    if (!on) {
        if (g_svc.listener)
            java_tell(e, manager, "removeUpdates", "(Landroid/location/LocationListener;)V",
                      g_svc.listener);
        g_svc.watching = false;
        return;
    }
    if (!java_dex(e, activity))
        return;
    java_hear("onLocationChanged", on_located);
    if (!g_svc.listener) {
        jobject proxy = java_proxy(e, activity, "android/location/LocationListener");
        if (proxy)
            g_svc.listener = (*e)->NewGlobalRef(e, proxy);
    }
    loc = java_ask(e, manager, "getLastKnownLocation",
                   "(Ljava/lang/String;)Landroid/location/Location;", java_text(e, S("gps")));
    if (!loc)
        loc =
            java_ask(e, manager, "getLastKnownLocation",
                     "(Ljava/lang/String;)Landroid/location/Location;", java_text(e, S("network")));
    take_fix(e, loc);
    if (g_svc.listener && !g_svc.watching) {
        const bool gps = java_tell(e, manager, "requestLocationUpdates",
                                   "(Ljava/lang/String;JFLandroid/location/LocationListener;)V",
                                   java_text(e, S("gps")), (jlong)1000, 0.f, g_svc.listener);
        const bool net = java_tell(e, manager, "requestLocationUpdates",
                                   "(Ljava/lang/String;JFLandroid/location/LocationListener;)V",
                                   java_text(e, S("network")), (jlong)1000, 0.f, g_svc.listener);
        g_svc.watching = gps || net;
    }
}

/**
 * Services.locate by LocationManager.
 * @param on (bool)
 * @return (bool)
 */
static bool locate(bool on) {
    PermState s;
    if (!on) {
        g_svc.locating = false;
        java_ui(do_locate, &on);
        return true;
    }
    s = access_to(PERM_LOCATION, true);
    if (s == PERM_BLOCK) {
        service_fix(&(GeoFix){.error = 1, .when = wall_ms()});
        return false;
    }
    g_svc.locating = true;
    if (s == PERM_ALLOW)
        java_ui(do_locate, &on);
    return true;
}

/**
 * Job: make the channel of notifications, from Android 8, and listen for clicks.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (void)
 */
static void notes_ready(JNIEnv* e, jobject activity) {
    jobject manager, channel;
    if (g_svc.notes)
        return;
    manager = java_service(e, activity, "notification");
    channel = java_make(e, "android/app/NotificationChannel",
                        "(Ljava/lang/String;Ljava/lang/CharSequence;I)V", java_text(e, S("sites")),
                        java_text(e, S("Sites")), 3);
    java_tell(e, manager, "createNotificationChannel", "(Landroid/app/NotificationChannel;)V",
              channel);
    g_svc.notes = manager != NULL;
}

/**
 * Clicks.onReceive: the user pressed a notification.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param context (jobject)
 * @param intent (jobject)
 * @return (void)
 */
static void on_click(JNIEnv* e, jobject self, jobject context, jobject intent) {
    jint key;
    UNUSED(self);
    UNUSED(context);
    playing_android_intent(e, intent);
    key = java_ask_int(e, intent, "getIntExtra", "(Ljava/lang/String;I)I",
                       java_text(e, S("gb.notice")), 0);
    if (!key)
        return;
    if (!java_ask_int(e, intent, "getIntExtra", "(Ljava/lang/String;I)I",
                      java_text(e, S("gb.gone")), 0))
        service_notice((u32)key, NOTICE_CLICKED);
    service_notice((u32)key, NOTICE_CLOSED);
}

/**
 * Job: register the receiver of notification clicks.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_clicks(JNIEnv* e, jobject activity, void* ud) {
    JNINativeMethod n = {"onReceive", "(Landroid/content/Context;Landroid/content/Intent;)V",
                         (void*)on_click};
    jobject filter, clicks;
    UNUSED(ud);
    if (g_svc.clicks || !java_dex(e, activity) || !java_cls(e, "Clicks"))
        return;
    if ((*e)->RegisterNatives(e, java_cls(e, "Clicks"), &n, 1))
        return;
    clicks = (*e)->NewObject(e, java_cls(e, "Clicks"),
                             (*e)->GetMethodID(e, java_cls(e, "Clicks"), "<init>", "()V"));
    filter = java_make(e, "android/content/IntentFilter", "(Ljava/lang/String;)V",
                       java_text(e, S("gb.notice")));
    if (!clicks || !filter)
        return;
    if (sdk_of(e) >= SDK_TIRAMISU)
        java_ask(e, activity, "registerReceiver",
                 "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;I)"
                 "Landroid/content/Intent;",
                 clicks, filter, NOT_EXPORTED);
    else
        java_ask(e, activity, "registerReceiver",
                 "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)"
                 "Landroid/content/Intent;",
                 clicks, filter);
    g_svc.receiver = (*e)->NewGlobalRef(e, clicks);
    g_svc.clicks   = true;
}

/**
 * Job: take a notification away.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) u32*
 * @return (void)
 */
static void do_unnotify(JNIEnv* e, jobject activity, void* ud) {
    java_tell(e, java_service(e, activity, "notification"), "cancel", "(I)V", (jint) * (u32*)ud);
}

/**
 * Services.unnotify.
 * @param key (u32)
 * @return (void)
 */
static void unnotify(u32 key) { java_ui(do_unnotify, &key); }

/**
 * Job: show a notification whose click comes back as a broadcast.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Note
 * @return (void)
 */
static void do_notify(JNIEnv* e, jobject activity, void* ud) {
    Note* n = ud;
    jobject manager, intent, pending, builder, note, info;
    notes_ready(e, activity);
    manager = java_service(e, activity, "notification");
    if (!manager)
        return;
    if (n->replaces)
        java_tell(e, manager, "cancel", "(I)V", (jint)n->replaces);
    intent = java_make(e, "android/content/Intent", "(Ljava/lang/String;)V",
                       java_text(e, S("gb.notice")));
    java_ask(e, intent, "setPackage", "(Ljava/lang/String;)Landroid/content/Intent;",
             java_ask(e, activity, "getPackageName", "()Ljava/lang/String;"));
    java_ask(e, intent, "putExtra", "(Ljava/lang/String;I)Landroid/content/Intent;",
             java_text(e, S("gb.notice")), (jint)n->key);
    pending = java_ask_class(
        e, "android/app/PendingIntent", "getBroadcast",
        "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;",
        activity, (jint)n->key, intent, FLAG_UPDATE | FLAG_IMMUTABLE);
    builder = java_make(e, "android/app/Notification$Builder",
                        "(Landroid/content/Context;Ljava/lang/String;)V", activity,
                        java_text(e, S("sites")));
    java_ask(e, builder, "setContentTitle",
             "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;",
             java_text(e, n->kept ? str_c(n->t) : n->title));
    java_ask(e, builder, "setContentText",
             "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;",
             java_text(e, n->kept ? str_c(n->b) : n->body));
    java_ask(e, builder, "setSubText",
             "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;",
             java_text(e, n->kept ? str_c(n->s) : n->site));
    java_ask(e, builder, "setContentIntent",
             "(Landroid/app/PendingIntent;)Landroid/app/Notification$Builder;", pending);
    {
        jobject gone = java_make(e, "android/content/Intent", "(Ljava/lang/String;)V",
                                 java_text(e, S("gb.notice")));
        jobject drop;
        java_ask(e, gone, "setPackage", "(Ljava/lang/String;)Landroid/content/Intent;",
                 java_ask(e, activity, "getPackageName", "()Ljava/lang/String;"));
        java_ask(e, gone, "putExtra", "(Ljava/lang/String;I)Landroid/content/Intent;",
                 java_text(e, S("gb.notice")), (jint)n->key);
        java_ask(e, gone, "putExtra", "(Ljava/lang/String;I)Landroid/content/Intent;",
                 java_text(e, S("gb.gone")), 1);
        drop = java_ask_class(
            e, "android/app/PendingIntent", "getBroadcast",
            "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;",
            activity, (jint)n->key + 100000, gone, FLAG_UPDATE | FLAG_IMMUTABLE);
        java_ask(e, builder, "setDeleteIntent",
                 "(Landroid/app/PendingIntent;)Landroid/app/Notification$Builder;", drop);
    }
    java_ask(e, builder, "setAutoCancel", "(Z)Landroid/app/Notification$Builder;", JNI_TRUE);
    info = java_ask(e, activity, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    if (info) {
        jfieldID f = (*e)->GetFieldID(e, (*e)->GetObjectClass(e, info), "icon", "I");
        jint icon  = f ? (*e)->GetIntField(e, info, f) : 0;
        java_threw(e);
        if (icon)
            java_ask(e, builder, "setSmallIcon", "(I)Landroid/app/Notification$Builder;", icon);
    }
    if (n->silent)
        java_ask(e, builder, "setSilent", "(Z)Landroid/app/Notification$Builder;", JNI_TRUE);
    note  = java_ask(e, builder, "build", "()Landroid/app/Notification;");
    n->ok = note &&
            java_tell(e, manager, "notify", "(ILandroid/app/Notification;)V", (jint)n->key, note);
}

/**
 * Services.notify by NotificationManager.
 * @param key (u32)
 * @param n (const WebNotice*)
 * @param site (Str)
 * @param replaces (u32)
 * @return (bool)
 */
static bool notify(u32 key, const WebNotice* n, Str site, u32 replaces) {
    Note note;
    PermState s = access_to(PERM_NOTIFY, true);
    if (s == PERM_BLOCK)
        return false;
    java_ui(do_clicks, NULL);
    note = (Note){.key      = key,
                  .replaces = replaces,
                  .title    = n->title,
                  .body     = n->body,
                  .site     = site,
                  .silent   = n->silent};
    if (s != PERM_ALLOW) {
        snprintf(note.t, sizeof note.t, STR_FMT, STR_ARG(n->title));
        snprintf(note.b, sizeof note.b, STR_FMT, STR_ARG(n->body));
        snprintf(note.s, sizeof note.s, STR_FMT, STR_ARG(site));
        note.kept         = true;
        g_svc.pending     = note;
        g_svc.has_pending = true;
        return true;
    }
    java_ui(do_notify, &note);
    service_notice(key, note.ok ? NOTICE_SHOWN : NOTICE_FAILED);
    return note.ok;
}

typedef struct List {
    CaptureDevice* out;
    int max, n;
} List;

/**
 * Job: list cameras and the microphone.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) List
 * @return (void)
 */
static void do_devices(JNIEnv* e, jobject activity, void* ud) {
    List* l     = ud;
    jclass k    = (*e)->FindClass(e, "android/hardware/Camera");
    jmethodID m = k ? (*e)->GetStaticMethodID(e, k, "getNumberOfCameras", "()I") : NULL;
    jint n      = m ? (*e)->CallStaticIntMethod(e, k, m) : 0;
    UNUSED(activity);
    java_threw(e);
    for (jint i = 0; i < n && l->n < l->max; i++) {
        jobject info = java_make(e, "android/hardware/Camera$CameraInfo", "()V");
        jint facing  = 0;
        jmethodID gi = k ? (*e)->GetStaticMethodID(e, k, "getCameraInfo",
                                                   "(ILandroid/hardware/Camera$CameraInfo;)V")
                         : NULL;
        if (gi)
            (*e)->CallStaticVoidMethod(e, k, gi, i, info);
        java_threw(e);
        if (info) {
            jfieldID f = (*e)->GetFieldID(e, (*e)->GetObjectClass(e, info), "facing", "I");
            facing     = f ? (*e)->GetIntField(e, info, f) : 0;
            java_threw(e);
        }
        l->out[l->n] = (CaptureDevice){.camera  = true,
                                       .facing  = facing == CAM_FRONT  ? FACING_USER
                                                  : facing == CAM_BACK ? FACING_ENVIRONMENT
                                                                       : FACING_UNKNOWN,
                                       .n_modes = 3,
                                       .modes = {{640, 480, 30}, {1280, 720, 30}, {320, 240, 15}}};
        snprintf(l->out[l->n].id, sizeof l->out[l->n].id, "%d", (int)i);
        snprintf(l->out[l->n].label, sizeof l->out[l->n].label, "Camera %d", (int)i);
        l->n++;
    }
    if (l->n < l->max) {
        l->out[l->n] = (CaptureDevice){.camera = false};
        snprintf(l->out[l->n].id, sizeof l->out[l->n].id, "mic");
        snprintf(l->out[l->n].label, sizeof l->out[l->n].label, "Microphone");
        l->n++;
    }
}

/**
 * Services.devices.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int devices(CaptureDevice* out, int max) {
    List l = {.out = out, .max = max};
    java_ui(do_devices, &l);
    return l.n;
}

/**
 * Turn a picture of NV21 into one of our surfaces.
 * @param yuv (const u8*)
 * @param w (int)
 * @param h (int)
 * @return (Surface*) or NULL
 */
static Surface* nv21_surface(const u8* yuv, int w, int h) {
    Surface* s = surface_new(w, h);
    if (!s)
        return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int Y = yuv[y * w + x], V = yuv[w * h + (y / 2) * w + (x & ~1)],
                U = yuv[w * h + (y / 2) * w + (x & ~1) + 1];
            int r = CLAMP(Y + ((359 * (V - 128)) >> 8), 0, 255);
            int g = CLAMP(Y - ((88 * (U - 128) + 183 * (V - 128)) >> 8), 0, 255);
            int b = CLAMP(Y + ((454 * (U - 128)) >> 8), 0, 255);
            s->px[(size_t)y * (size_t)s->stride + (size_t)x] =
                0xff000000u | (u32)r << 16 | (u32)g << 8 | (u32)b;
        }
    return s;
}

/**
 * PreviewCallback: a picture of the camera.
 * @param e (JNIEnv*)
 * @param args (jobjectArray)
 * @return (void)
 */
static void on_preview(JNIEnv* e, jobjectArray args) {
    jbyteArray data;
    jsize n;
    u8* yuv;
    Surface* s;
    MediaFrame* f;
    if (!g_svc.picture || !args || (*e)->GetArrayLength(e, args) < 1)
        return;
    data = (jbyteArray)(*e)->GetObjectArrayElement(e, args, 0);
    n    = data ? (*e)->GetArrayLength(e, data) : 0;
    if (n < g_svc.cam_w * g_svc.cam_h * 3 / 2)
        return;
    yuv = xmalloc((size_t)n);
    (*e)->GetByteArrayRegion(e, data, 0, n, (jbyte*)yuv);
    s = nv21_surface(yuv, g_svc.cam_w, g_svc.cam_h);
    free(yuv);
    if (!s)
        return;
    f = live_frame_new(s, now_ms() / 1000);
    live_picture(g_svc.picture, f);
    media_frame_unref(f);
}

typedef struct OpenCam {
    int id, w, h;
    bool ok;
} OpenCam;

/**
 * Pick a preview size that the camera can give, near the wish.
 * @param e (JNIEnv*)
 * @param params (jobject)
 * @param o (OpenCam*)
 * @return (void)
 */
static void pick_size(JNIEnv* e, jobject params, OpenCam* o) {
    jobject sizes = java_ask(e, params, "getSupportedPreviewSizes", "()Ljava/util/List;");
    jint n        = java_ask_int(e, sizes, "size", "()I");
    int best = 0, bw = o->w, bh = o->h;
    for (jint i = 0; i < n; i++) {
        jobject sz = java_ask(e, sizes, "get", "(I)Ljava/lang/Object;", i);
        jclass k   = sz ? (*e)->GetObjectClass(e, sz) : NULL;
        jint w = 0, h = 0;
        if (k) {
            jfieldID fw = (*e)->GetFieldID(e, k, "width", "I");
            jfieldID fh = (*e)->GetFieldID(e, k, "height", "I");
            w           = fw ? (*e)->GetIntField(e, sz, fw) : 0;
            h           = fh ? (*e)->GetIntField(e, sz, fh) : 0;
            java_threw(e);
        }
        if (w && h && (!best || abs(w - o->w) + abs(h - o->h) < abs(bw - o->w) + abs(bh - o->h))) {
            best = 1;
            bw   = w;
            bh   = h;
        }
    }
    o->w = bw;
    o->h = bh;
}

/**
 * Read the preview size that the camera is using.
 * @param e (JNIEnv*)
 * @param params (jobject)
 * @param o (OpenCam*)
 * @return (void)
 */
static void read_size(JNIEnv* e, jobject params, OpenCam* o) {
    jobject sz = java_ask(e, params, "getPreviewSize", "()Landroid/hardware/Camera$Size;");
    jclass k   = sz ? (*e)->GetObjectClass(e, sz) : NULL;
    if (!k)
        return;
    jfieldID fw = (*e)->GetFieldID(e, k, "width", "I");
    jfieldID fh = (*e)->GetFieldID(e, k, "height", "I");
    jint w      = fw ? (*e)->GetIntField(e, sz, fw) : 0;
    jint h      = fh ? (*e)->GetIntField(e, sz, fh) : 0;
    java_threw(e);
    if (w && h) {
        o->w = w;
        o->h = h;
    }
}

/**
 * Job: open a camera and send its pictures.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) OpenCam
 * @return (void)
 */
static void do_camera(JNIEnv* e, jobject activity, void* ud) {
    OpenCam* o = ud;
    jobject cam, params, texture, proxy;
    if (g_svc.camera)
        return;
    if (!java_dex(e, activity))
        return;
    java_hear("onPreviewFrame", on_preview);
    cam =
        java_ask_class(e, "android/hardware/Camera", "open", "(I)Landroid/hardware/Camera;", o->id);
    if (!cam)
        return;
    params = java_ask(e, cam, "getParameters", "()Landroid/hardware/Camera$Parameters;");
    pick_size(e, params, o);
    java_tell(e, params, "setPreviewSize", "(II)V", o->w, o->h);
    java_tell(e, params, "setPreviewFormat", "(I)V", NV21);
    if (!java_tell(e, cam, "setParameters", "(Landroid/hardware/Camera$Parameters;)V", params)) {
        java_tell(e, cam, "release", "()V");
        return;
    }
    params = java_ask(e, cam, "getParameters", "()Landroid/hardware/Camera$Parameters;");
    read_size(e, params, o);
    texture = java_make(e, "android/graphics/SurfaceTexture", "(Z)V", JNI_FALSE);
    if (!texture)
        texture = java_make(e, "android/graphics/SurfaceTexture", "(I)V", 0);
    proxy = java_proxy(e, activity, "android/hardware/Camera$PreviewCallback");
    if (!texture || !proxy ||
        !java_tell(e, cam, "setPreviewTexture", "(Landroid/graphics/SurfaceTexture;)V", texture) ||
        !java_tell(e, cam, "setPreviewCallback", "(Landroid/hardware/Camera$PreviewCallback;)V",
                   proxy) ||
        !java_tell(e, cam, "startPreview", "()V")) {
        java_tell(e, cam, "release", "()V");
        return;
    }
    g_svc.camera  = (*e)->NewGlobalRef(e, cam);
    g_svc.texture = (*e)->NewGlobalRef(e, texture);
    g_svc.cam_w   = o->w;
    g_svc.cam_h   = o->h;
    o->ok         = true;
}

/**
 * Job: stop the camera.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_camera_stop(JNIEnv* e, jobject activity, void* ud) {
    UNUSED(activity);
    UNUSED(ud);
    if (!g_svc.camera)
        return;
    java_tell(e, g_svc.camera, "stopPreview", "()V");
    java_tell(e, g_svc.camera, "setPreviewCallback", "(Landroid/hardware/Camera$PreviewCallback;)V",
              NULL);
    java_tell(e, g_svc.camera, "release", "()V");
    (*e)->DeleteGlobalRef(e, g_svc.camera);
    if (g_svc.texture)
        (*e)->DeleteGlobalRef(e, g_svc.texture);
    g_svc.camera = g_svc.texture = NULL;
}

/**
 * Read the microphone until it is stopped.
 * @param ud (void*)
 * @return (void*)
 */
static void* mic_run(void* ud) {
    JNIEnv* e = java_attach();
    jshortArray buf;
    const int hz = g_svc.mic_hz ? g_svc.mic_hz : LIVE_RATE;
    UNUSED(ud);
    if (!e || !g_svc.recorder) {
        java_detach();
        return NULL;
    }
    buf = (*e)->NewGlobalRef(e, (*e)->NewShortArray(e, 960));
    while (!g_svc.mic_over && g_svc.sound) {
        jint n = java_ask_int(e, g_svc.recorder, "read", "([SII)I", buf, 0, 960);
        f32 pcm[960], out[2880];
        jshort tmp[960];
        int m;
        if (n <= 0) {
            os_sleep(5);
            continue;
        }
        (*e)->GetShortArrayRegion(e, buf, 0, n, tmp);
        for (jint i = 0; i < n; i++)
            pcm[i] = tmp[i] / 32768.f;
        if (hz == LIVE_RATE) {
            live_sound(g_svc.sound, pcm, n, 1);
            continue;
        }
        m = (int)((i64)n * LIVE_RATE / hz);
        m = MIN(m, (int)ARRAY_LEN(out));
        for (int i = 0; i < m; i++)
            out[i] = pcm[MIN(n - 1, (int)((i64)i * hz / LIVE_RATE))];
        live_sound(g_svc.sound, out, m, 1);
    }
    (*e)->DeleteGlobalRef(e, buf);
    java_detach();
    return NULL;
}

typedef struct OpenMic {
    bool ok;
} OpenMic;

/**
 * Job: open AudioRecord.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) OpenMic
 * @return (void)
 */
static void do_mic(JNIEnv* e, jobject activity, void* ud) {
    static const jint rates[] = {LIVE_RATE, 44100, 16000};
    OpenMic* o                = ud;
    UNUSED(activity);
    for (size_t i = 0; i < ARRAY_LEN(rates); i++) {
        jint min, state;
        jobject rec;
        jclass k    = (*e)->FindClass(e, "android/media/AudioRecord");
        jmethodID m = k ? (*e)->GetStaticMethodID(e, k, "getMinBufferSize", "(III)I") : NULL;
        min         = m ? (*e)->CallStaticIntMethod(e, k, m, rates[i], MONO, PCM16) : 0;
        java_threw(e);
        if (min <= 0)
            continue;
        rec   = java_make(e, "android/media/AudioRecord", "(IIIII)V", MIC, rates[i], MONO, PCM16,
                          min * 2);
        state = java_ask_int(e, rec, "getState", "()I");
        if (!rec || state != 1)
            continue;
        if (!java_tell(e, rec, "startRecording", "()V")) {
            java_tell(e, rec, "release", "()V");
            continue;
        }
        g_svc.recorder = (*e)->NewGlobalRef(e, rec);
        g_svc.mic_hz   = rates[i];
        o->ok          = true;
        return;
    }
}

/**
 * Job: stop AudioRecord.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_mic_stop(JNIEnv* e, jobject activity, void* ud) {
    UNUSED(activity);
    UNUSED(ud);
    if (!g_svc.recorder)
        return;
    java_tell(e, g_svc.recorder, "stop", "()V");
    java_tell(e, g_svc.recorder, "release", "()V");
    (*e)->DeleteGlobalRef(e, g_svc.recorder);
    g_svc.recorder = NULL;
}

typedef struct Recording {
    bool mic;
} Recording;

/**
 * Services.record.
 * @param wish (const CaptureWish*)
 * @param to (LiveSource*)
 * @return (void*)
 */
static void* record(const CaptureWish* wish, LiveSource* to) {
    Recording* r = xcalloc(1, sizeof *r);
    if (wish->what == PERM_MICROPHONE) {
        OpenMic o = {0};
        if (access_to(PERM_MICROPHONE, true) != PERM_ALLOW) {
            free(r);
            return NULL;
        }
        java_ui(do_mic, &o);
        if (!o.ok) {
            free(r);
            return NULL;
        }
        r->mic         = true;
        g_svc.sound    = live_ref(to);
        g_svc.mic_over = false;
        if (pthread_create(&g_svc.mic, NULL, mic_run, NULL)) {
            java_ui(do_mic_stop, NULL);
            live_unref(g_svc.sound);
            g_svc.sound = NULL;
            free(r);
            return NULL;
        }
        return r;
    }
    if (wish->what != PERM_CAMERA || access_to(PERM_CAMERA, true) != PERM_ALLOW) {
        free(r);
        return NULL;
    }
    {
        OpenCam o = {
            .id = atoi(wish->device), .w = wish->w ? wish->w : 640, .h = wish->h ? wish->h : 480};
        g_svc.picture = live_ref(to);
        java_ui(do_camera, &o);
        if (!o.ok) {
            live_unref(g_svc.picture);
            g_svc.picture = NULL;
            free(r);
            return NULL;
        }
    }
    return r;
}

/**
 * Services.resize: the camera keeps its size; a new wish is ignored.
 * @param recording (void*)
 * @param wish (const CaptureWish*)
 * @return (void)
 */
static void resize(void* recording, const CaptureWish* wish) {
    UNUSED(recording);
    UNUSED(wish);
}

/**
 * Services.stop.
 * @param recording (void*)
 * @return (void)
 */
static void stop(void* recording) {
    Recording* r = recording;
    if (r->mic) {
        g_svc.mic_over = true;
        java_ui(do_mic_stop, NULL);
        pthread_join(g_svc.mic, NULL);
        live_unref(g_svc.sound);
        g_svc.sound = NULL;
    } else {
        java_ui(do_camera_stop, NULL);
        live_unref(g_svc.picture);
        g_svc.picture = NULL;
    }
    free(r);
}

/**
 * Register the receiver of notification clicks, and of media buttons once those listen.
 * @return (void)
 */
void services_android_clicks(void) { java_ui(do_clicks, NULL); }

/**
 * Take a waiting permission, a waiting notification, or a new last known position.
 * @return (void)
 */
void services_android_pump(void) {
    bool on = true;
    if (g_svc.locating && access_to(PERM_LOCATION, false) == PERM_ALLOW)
        java_ui(do_locate, &on);
    if (g_svc.has_pending) {
        PermState s = access_to(PERM_NOTIFY, false);
        if (s == PERM_ALLOW) {
            Note note         = g_svc.pending;
            g_svc.has_pending = false;
            java_ui(do_clicks, NULL);
            java_ui(do_notify, &note);
            service_notice(note.key, note.ok ? NOTICE_SHOWN : NOTICE_FAILED);
        } else if (s == PERM_BLOCK) {
            service_notice(g_svc.pending.key, NOTICE_FAILED);
            g_svc.has_pending = false;
        }
    }
}

/**
 * Have Android answer from now on.
 * @return (void)
 */
void services_android(void) {
    services = (Services){locate, notify, unnotify, devices, access_to, record, resize, stop};
}
