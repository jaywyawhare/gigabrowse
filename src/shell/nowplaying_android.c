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
    PERM_OK        = 0,
    NOTE_PLAYING   = 0x504c4159,
    IMPORTANCE_LOW = 2,
    VISIBLE_PUBLIC = 1
};

static struct {
    bool wanted, heard, bound, channel;
    jobject session, receiver, callback;
} play;

typedef struct Told {
    NowPlaying n;
    char title[401], artist[401], album[401];
    bool none;
} Told;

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
        android_play_key(key, 0);
}

/**
 * Session.onPlay: leave a play key for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_play(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_PLAY, 0);
}

/**
 * Session.onPause: leave a pause key for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_pause(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_PAUSE, 0);
}

/**
 * Session.onStop: leave a stop key for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_stop_play(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_STOP, 0);
}

/**
 * Session.onSkipToNext: leave a next key for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_next(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_NEXT, 0);
}

/**
 * Session.onSkipToPrevious: leave a previous key for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_previous(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_PREVIOUS, 0);
}

/**
 * Session.onFastForward: leave a skip forward for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_forward(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_FORWARD, 0);
}

/**
 * Session.onRewind: leave a skip back for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @return (void)
 */
static void on_rewind(JNIEnv* e, jobject self) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_BACKWARD, 0);
}

/**
 * Session.onSeekTo: leave a seek for the browser.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param pos (jlong) milliseconds
 * @return (void)
 */
static void on_seek(JNIEnv* e, jobject self, jlong pos) {
    UNUSED(e);
    UNUSED(self);
    android_play_key(KEY_OF_SEEK, pos > 0 ? pos / 1000. : 0);
}

/**
 * Job: listen for headset keys, once.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_hear(JNIEnv* e, jobject activity, void* ud) {
    UNUSED(ud);
    if (play.heard || !java_dex(e, activity) || !java_cls(e, "Clicks"))
        return;
    if (java_listen(e, activity, "android.intent.action.MEDIA_BUTTON", &play.receiver))
        play.heard = play.receiver != NULL;
}

/**
 * Bind the session callback that takes lock-screen and transport commands.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (void)
 */
static void bind_callback(JNIEnv* e, jobject activity) {
    JNINativeMethod n[] = {{"onPlay", "()V", (void*)on_play},
                           {"onPause", "()V", (void*)on_pause},
                           {"onStop", "()V", (void*)on_stop_play},
                           {"onSkipToNext", "()V", (void*)on_next},
                           {"onSkipToPrevious", "()V", (void*)on_previous},
                           {"onFastForward", "()V", (void*)on_forward},
                           {"onRewind", "()V", (void*)on_rewind},
                           {"onSeekTo", "(J)V", (void*)on_seek}};
    jobject made;
    jmethodID init;
    if (play.bound || !play.session || !java_dex(e, activity) || !java_cls(e, "Session"))
        return;
    if (!play.callback) {
        if ((*e)->RegisterNatives(e, java_cls(e, "Session"), n, (jint)ARRAY_LEN(n)) ||
            java_threw(e))
            return;
        init = (*e)->GetMethodID(e, java_cls(e, "Session"), "<init>", "()V");
        made = init && !java_threw(e) ? (*e)->NewObject(e, java_cls(e, "Session"), init) : NULL;
        if (!made || java_threw(e))
            return;
        play.callback = (*e)->NewGlobalRef(e, made);
        if (!play.callback)
            return;
    }
    play.bound = java_tell(e, play.session, "setCallback",
                           "(Landroid/media/session/MediaSession$Callback;)V", play.callback);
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
    if (!activity)
        return;
    if (!play.session) {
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
    bind_callback(e, activity);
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
 * Make the channel of the playing notification, from Android 8.
 * @param e (JNIEnv*)
 * @param manager (jobject)
 * @return (void)
 */
static void playing_channel(JNIEnv* e, jobject manager) {
    jobject channel;
    if (play.channel || !manager)
        return;
    channel = java_make(e, "android/app/NotificationChannel",
                        "(Ljava/lang/String;Ljava/lang/CharSequence;I)V",
                        java_text(e, S("playing")), java_text(e, S("Playing")), IMPORTANCE_LOW);
    java_tell(e, manager, "createNotificationChannel", "(Landroid/app/NotificationChannel;)V",
              channel);
    play.channel = true;
}

/**
 * Return the small icon of the package.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (jint) 0 when there is none
 */
static jint icon_of(JNIEnv* e, jobject activity) {
    jobject info =
        java_ask(e, activity, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    jfieldID f = info ? (*e)->GetFieldID(e, (*e)->GetObjectClass(e, info), "icon", "I") : NULL;
    jint icon  = f ? (*e)->GetIntField(e, info, f) : 0;
    java_threw(e);
    return icon;
}

/**
 * Show or take away the MediaStyle notification that the lock screen needs.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param t (const Told*)
 * @return (void)
 */
static void show_playing(JNIEnv* e, jobject activity, const Told* t) {
    jobject manager = java_service(e, activity, "notification");
    jobject token, style, builder, note;
    jint icon;
    if (!manager)
        return;
    if (t->none) {
        java_tell(e, manager, "cancel", "(I)V", NOTE_PLAYING);
        return;
    }
    if (java_sdk(e) >= SDK_TIRAMISU &&
        java_ask_int(e, activity, "checkSelfPermission", "(Ljava/lang/String;)I",
                     java_text(e, S("android.permission.POST_NOTIFICATIONS"))) != PERM_OK)
        return;
    playing_channel(e, manager);
    icon = icon_of(e, activity);
    if (!icon)
        return;
    token   = java_ask(e, play.session, "getSessionToken",
                       "()Landroid/media/session/MediaSession$Token;");
    style   = java_make(e, "android/app/Notification$MediaStyle", "()V");
    builder = java_make(e, "android/app/Notification$Builder",
                        "(Landroid/content/Context;Ljava/lang/String;)V", activity,
                        java_text(e, S("playing")));
    if (!token || !style || !builder)
        return;
    java_ask(e, style, "setMediaSession",
             "(Landroid/media/session/MediaSession$Token;)Landroid/app/Notification$MediaStyle;",
             token);
    java_ask(e, builder, "setSmallIcon", "(I)Landroid/app/Notification$Builder;", icon);
    java_ask(e, builder, "setContentTitle",
             "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;",
             java_text(e, str_c(t->title)));
    java_ask(e, builder, "setContentText",
             "(Ljava/lang/CharSequence;)Landroid/app/Notification$Builder;",
             java_text(e, str_c(t->artist)));
    java_ask(e, builder, "setStyle",
             "(Landroid/app/Notification$Style;)Landroid/app/Notification$Builder;", style);
    java_ask(e, builder, "setOngoing", "(Z)Landroid/app/Notification$Builder;", JNI_TRUE);
    java_ask(e, builder, "setShowWhen", "(Z)Landroid/app/Notification$Builder;", JNI_FALSE);
    java_ask(e, builder, "setVisibility", "(I)Landroid/app/Notification$Builder;", VISIBLE_PUBLIC);
    java_ask(e, builder, "setCategory", "(Ljava/lang/String;)Landroid/app/Notification$Builder;",
             java_text(e, S("transport")));
    java_ask(e, builder, "setOnlyAlertOnce", "(Z)Landroid/app/Notification$Builder;", JNI_TRUE);
    note = java_ask(e, builder, "build", "()Landroid/app/Notification;");
    if (note)
        java_tell(e, manager, "notify", "(ILandroid/app/Notification;)V", NOTE_PLAYING, note);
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
    if (!activity || !play.session)
        return;
    if (t->none) {
        java_tell(e, play.session, "setActive", "(Z)V", JNI_FALSE);
        show_playing(e, activity, t);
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
    show_playing(e, activity, t);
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
