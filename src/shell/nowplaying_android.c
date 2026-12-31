#include "java_android.h"
#include "permit.h"
#include "shell.h"
#include <android/keycodes.h>
#include <math.h>
#include <stdio.h>

enum {
    STATE_PAUSED   = 2,
    STATE_PLAYING  = 3,
    ACT_STOP       = 1,
    ACT_PAUSE      = 1 << 1,
    ACT_PLAY       = 1 << 2,
    ACT_REWIND     = 1 << 3,
    ACT_PREVIOUS   = 1 << 4,
    ACT_NEXT       = 1 << 5,
    ACT_FORWARD    = 1 << 6,
    ACT_PLAY_PAUSE = 1 << 9,
    ACT_SEEK       = 1 << 8,
    FLAG_UPDATE    = 0x08000000,
    FLAG_IMMUTABLE = 0x04000000,
    KEY_PRESS      = 0,
    SDK_TIRAMISU   = 33,
    NOT_EXPORTED   = 4
};

static struct {
    bool wanted, heard;
    jobject session, receiver;
} play;

typedef struct Told {
    NowPlaying n;
    char title[401], artist[401], album[401];
    bool none;
} Told;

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
 * Turn an Android media key into ours.
 * @param code (int)
 * @return (int) PlayKey, or -1
 */
static int key_of(int code) {
    switch (code) {
    case AKEYCODE_MEDIA_PLAY:
        return KEY_OF_PLAY;
    case AKEYCODE_MEDIA_PAUSE:
        return KEY_OF_PAUSE;
    case AKEYCODE_MEDIA_PLAY_PAUSE:
    case AKEYCODE_HEADSETHOOK:
        return KEY_OF_TOGGLE;
    case AKEYCODE_MEDIA_STOP:
        return KEY_OF_STOP;
    case AKEYCODE_MEDIA_NEXT:
        return KEY_OF_NEXT;
    case AKEYCODE_MEDIA_PREVIOUS:
        return KEY_OF_PREVIOUS;
    case AKEYCODE_MEDIA_FAST_FORWARD:
        return KEY_OF_FORWARD;
    case AKEYCODE_MEDIA_REWIND:
        return KEY_OF_BACKWARD;
    default:
        return -1;
    }
}

/**
 * Take a media button out of an intent and leave it for the browser.
 * @param e (JNIEnv*)
 * @param intent (jobject)
 * @return (void)
 */
void playing_android_intent(JNIEnv* e, jobject intent) {
    Buf action = {0};
    jobject ev;
    int key;
    if (!intent ||
        !java_from_text(e, java_ask(e, intent, "getAction", "()Ljava/lang/String;"), &action)) {
        buf_free(&action);
        return;
    }
    if (!str_eq(buf_str(&action), S("android.intent.action.MEDIA_BUTTON"))) {
        buf_free(&action);
        return;
    }
    buf_free(&action);
    ev = java_ask(e, intent, "getParcelableExtra", "(Ljava/lang/String;)Landroid/os/Parcelable;",
                  java_text(e, S("android.intent.extra.KEY_EVENT")));
    if (!ev || java_ask_int(e, ev, "getAction", "()I") != KEY_PRESS ||
        java_ask_int(e, ev, "getRepeatCount", "()I"))
        return;
    key = key_of(java_ask_int(e, ev, "getKeyCode", "()I"));
    if (key >= 0)
        android_play_key(key);
}

/**
 * Job: listen for headset keys, once.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_hear(JNIEnv* e, jobject activity, void* ud) {
    jobject filter, clicks;
    UNUSED(ud);
    if (play.heard || !java_dex(e, activity) || !java_cls(e, "Clicks"))
        return;
    clicks = (*e)->NewObject(e, java_cls(e, "Clicks"),
                             (*e)->GetMethodID(e, java_cls(e, "Clicks"), "<init>", "()V"));
    filter = java_make(e, "android/content/IntentFilter", "(Ljava/lang/String;)V",
                       java_text(e, S("android.intent.action.MEDIA_BUTTON")));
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
    play.receiver = (*e)->NewGlobalRef(e, clicks);
    play.heard    = play.receiver != NULL;
}

/**
 * Job: make the media session, once.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_session(JNIEnv* e, jobject activity, void* ud) {
    jobject intent, pending;
    UNUSED(ud);
    if (play.session)
        return;
    play.session = java_make(e, "android/media/session/MediaSession",
                             "(Landroid/content/Context;Ljava/lang/String;)V", activity,
                             java_text(e, S("gigabrowse")));
    if (!play.session)
        return;
    play.session = (*e)->NewGlobalRef(e, play.session);
    intent       = java_make(e, "android/content/Intent", "(Ljava/lang/String;)V",
                             java_text(e, S("android.intent.action.MEDIA_BUTTON")));
    java_ask(e, intent, "setPackage", "(Ljava/lang/String;)Landroid/content/Intent;",
             java_ask(e, activity, "getPackageName", "()Ljava/lang/String;"));
    pending = java_ask_class(
        e, "android/app/PendingIntent", "getBroadcast",
        "(Landroid/content/Context;ILandroid/content/Intent;I)Landroid/app/PendingIntent;",
        activity, 72, intent, FLAG_UPDATE | FLAG_IMMUTABLE);
    if (pending)
        java_tell(e, play.session, "setMediaButtonReceiver", "(Landroid/app/PendingIntent;)V",
                  pending);
}

/**
 * Put a string into a metadata builder.
 * @param e (JNIEnv*)
 * @param b (jobject)
 * @param key (const char*)
 * @param s (Str)
 * @return (void)
 */
static void put_text(JNIEnv* e, jobject b, const char* key, Str s) {
    s = str_cut(s, 400);
    if (s.n)
        java_ask(e, b, "putString",
                 "(Ljava/lang/String;Ljava/lang/String;)Landroid/media/MediaMetadata$Builder;",
                 java_text(e, str_c(key)), java_text(e, s));
}

/**
 * Job: show what plays, or that nothing does.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Told
 * @return (void)
 */
static void do_playing(JNIEnv* e, jobject activity, void* ud) {
    Told* t = ud;
    jobject meta, state, builder;
    jlong actions   = ACT_PLAY | ACT_PAUSE | ACT_PLAY_PAUSE | ACT_STOP;
    const bool ends = isfinite(t->n.duration) && t->n.duration > 0;
    UNUSED(activity);
    if (!play.session)
        return;
    if (t->none) {
        java_tell(e, play.session, "setActive", "(Z)V", JNI_FALSE);
        return;
    }
    meta = java_make(e, "android/media/MediaMetadata$Builder", "()V");
    put_text(e, meta, "android.media.metadata.TITLE", str_c(t->title));
    put_text(e, meta, "android.media.metadata.ARTIST", str_c(t->artist));
    put_text(e, meta, "android.media.metadata.ALBUM", str_c(t->album));
    if (ends)
        java_ask(e, meta, "putLong", "(Ljava/lang/String;J)Landroid/media/MediaMetadata$Builder;",
                 java_text(e, S("android.media.metadata.DURATION")), (jlong)(t->n.duration * 1000));
    java_tell(e, play.session, "setMetadata", "(Landroid/media/MediaMetadata;)V",
              java_ask(e, meta, "build", "()Landroid/media/MediaMetadata;"));
    if (playing_key_on(KEY_OF_NEXT, &t->n))
        actions |= ACT_NEXT;
    if (playing_key_on(KEY_OF_PREVIOUS, &t->n))
        actions |= ACT_PREVIOUS;
    if (playing_key_on(KEY_OF_FORWARD, &t->n))
        actions |= ACT_FORWARD;
    if (playing_key_on(KEY_OF_BACKWARD, &t->n))
        actions |= ACT_REWIND;
    if (playing_key_on(KEY_OF_SEEK, &t->n))
        actions |= ACT_SEEK;
    builder = java_make(e, "android/media/session/PlaybackState$Builder", "()V");
    java_ask(e, builder, "setActions", "(J)Landroid/media/session/PlaybackState$Builder;", actions);
    state = java_ask(e, builder, "setState", "(IJF)Landroid/media/session/PlaybackState$Builder;",
                     t->n.playing ? STATE_PLAYING : STATE_PAUSED, (jlong)(MAX(t->n.time, 0) * 1000),
                     t->n.playing ? (jfloat)t->n.rate : 0.f);
    java_tell(e, play.session, "setPlaybackState", "(Landroid/media/session/PlaybackState;)V",
              java_ask(e, state, "build", "()Landroid/media/session/PlaybackState;"));
    java_tell(e, play.session, "setActive", "(Z)V", JNI_TRUE);
}

/**
 * Let what plays be shown by the system from now on.
 * @return (void)
 */
void plat_playing_init(void) {
    play.wanted = true;
    services_android_clicks();
    java_ui(do_hear, NULL);
    java_ui(do_session, NULL);
}

/**
 * Show what plays, or that nothing does. Refuse when no activity is there.
 * @param n (const NowPlaying*) NULL: nothing
 * @return (void)
 */
void plat_playing(const NowPlaying* n) {
    Told t = {0};
    if (!play.wanted)
        plat_playing_init();
    if (!n) {
        t.none = true;
        java_ui(do_playing, &t);
        return;
    }
    t.n = *n;
    snprintf(t.title, sizeof t.title, STR_FMT, STR_ARG(n->title));
    snprintf(t.artist, sizeof t.artist, STR_FMT, STR_ARG(n->artist));
    snprintf(t.album, sizeof t.album, STR_FMT, STR_ARG(n->album));
    services_android_clicks();
    java_ui(do_hear, NULL);
    java_ui(do_session, NULL);
    java_ui(do_playing, &t);
}
