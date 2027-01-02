#include "shell.h"
#include "java_android.h"
#include <android/input.h>
#include <pthread.h>

#define GONE_MS 1000

static struct {
    pthread_mutex_t lock;
    i32 id[PADS];
    PadState state[PADS];
    u32 there;
    f64 looked;
} g_pads = {.lock = PTHREAD_MUTEX_INITIALIZER};

/**
 * Return the place of a device, giving a new one a free place.
 * @param id (i32) of the device
 * @return (int) -1: all are taken
 */
static int place_of(i32 id) {
    int free_one = -1;
    for (int i = PADS; i-- > 0;) {
        if (g_pads.there >> i & 1 && g_pads.id[i] == id)
            return i;
        if (!(g_pads.there >> i & 1))
            free_one = i;
    }
    if (free_one >= 0) {
        g_pads.id[free_one]    = id;
        g_pads.state[free_one] = (PadState){.rumbles = true};
        g_pads.there |= 1u << free_one;
    }
    return free_one;
}

/**
 * Take an event if a game controller sent it.
 * @param e (const AInputEvent*)
 * @return (bool) false: it is not for controllers
 */
bool android_pad_event(const AInputEvent* e) {
    static const int axes[] = {0, 1, 11, 14, 15, 16, 17, 18, 22, 23};
    const int source = AInputEvent_getSource(e), type = AInputEvent_getType(e);
    const bool stick  = (source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK,
               pad    = (source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD;
    const int key     = type == AINPUT_EVENT_TYPE_KEY ? AKeyEvent_getKeyCode(e) : 0;
    const bool button = (key >= 96 && key <= 110) || ((pad || stick) && key >= 19 && key <= 22);
    if (!(type == AINPUT_EVENT_TYPE_KEY ? button : stick))
        return false;
    pthread_mutex_lock(&g_pads.lock);
    const bool was = g_pads.there != 0;
    const int i    = place_of(AInputEvent_getDeviceId(e));
    if (i >= 0 && type == AINPUT_EVENT_TYPE_KEY)
        pad_android_key(&g_pads.state[i], key, AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_UP);
    for (size_t k = 0; i >= 0 && type == AINPUT_EVENT_TYPE_MOTION && k < ARRAY_LEN(axes); k++) {
        const f32 v = AMotionEvent_getAxisValue(e, axes[k], 0);
        if ((axes[k] != 22 && axes[k] != 23) || v > 0)
            pad_android_axis(&g_pads.state[i], axes[k], v);
    }
    pthread_mutex_unlock(&g_pads.lock);
    if (!was)
        plat_wake();
    return true;
}

typedef struct Shake {
    i32 id[PADS];
    u32 there, gone;
    int pad;
    i32 amplitude;
    i64 ms;
} Shake;

/**
 * Return the InputDevice of a number.
 * @param e (JNIEnv*)
 * @param id (i32)
 * @return (jobject) NULL: it is gone
 */
static jobject device(JNIEnv* e, i32 id) {
    jclass k = (*e)->FindClass(e, "android/view/InputDevice");
    jmethodID m =
        k ? (*e)->GetStaticMethodID(e, k, "getDevice", "(I)Landroid/view/InputDevice;") : NULL;
    jobject d = m ? (*e)->CallStaticObjectMethod(e, k, m, id) : NULL;
    return java_threw(e) ? NULL : d;
}

/**
 * Job: note which devices are gone.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Shake
 * @return (void)
 */
static void do_gone(JNIEnv* e, jobject activity, void* ud) {
    Shake* s = ud;
    UNUSED(activity);
    for (int i = 0; i < PADS; i++)
        if (s->there >> i & 1 && !device(e, s->id[i]))
            s->gone |= 1u << i;
}

/**
 * Job: shake the motor of a device.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Shake
 * @return (void)
 */
static void do_shake(JNIEnv* e, jobject activity, void* ud) {
    const Shake* s = ud;
    UNUSED(activity);
    jobject d    = device(e, s->id[s->pad]);
    jclass k     = d ? (*e)->GetObjectClass(e, d) : NULL;
    jmethodID gv = k ? (*e)->GetMethodID(e, k, "getVibrator", "()Landroid/os/Vibrator;") : NULL;
    jobject v    = gv ? (*e)->CallObjectMethod(e, d, gv) : NULL;
    if (java_threw(e) || !v)
        return;
    if (!s->ms || !s->amplitude) {
        java_tell(e, v, "cancel", "()V");
        return;
    }
    jclass effects = (*e)->FindClass(e, "android/os/VibrationEffect");
    jmethodID one  = effects ? (*e)->GetStaticMethodID(e, effects, "createOneShot",
                                                       "(JI)Landroid/os/VibrationEffect;")
                             : NULL;
    jobject effect =
        one ? (*e)->CallStaticObjectMethod(e, effects, one, (jlong)s->ms, (jint)s->amplitude)
            : NULL;
    if (!java_threw(e) && effect)
        java_tell(e, v, "vibrate", "(Landroid/os/VibrationEffect;)V", effect);
}

/**
 * Read the controllers that have sent something.
 * @param out (PadState*) PADS of them
 * @return (u32) a bit for each that is there
 */
u32 android_pads(PadState* out) {
    Shake s = {0};
    pthread_mutex_lock(&g_pads.lock);
    const bool due = g_pads.there && now_ms() - g_pads.looked > GONE_MS;
    if (due) {
        g_pads.looked = now_ms();
        s.there       = g_pads.there;
        memcpy(s.id, g_pads.id, sizeof s.id);
    }
    pthread_mutex_unlock(&g_pads.lock);
    if (due)
        java_ui(do_gone, &s);
    pthread_mutex_lock(&g_pads.lock);
    g_pads.there &= ~s.gone;
    const u32 there = g_pads.there;
    memcpy(out, g_pads.state, sizeof g_pads.state);
    pthread_mutex_unlock(&g_pads.lock);
    return there;
}

/**
 * Shake a controller; it has one motor here, which gets the stronger of the two.
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
void android_rumble(int pad, f32 strong, f32 weak, u32 ms) {
    Shake s = {.pad = pad, .amplitude = (i32)(MAX(strong, weak) * 255), .ms = ms};
    pthread_mutex_lock(&g_pads.lock);
    const bool there = pad >= 0 && pad < PADS && g_pads.there >> pad & 1;
    if (there)
        s.id[pad] = g_pads.id[pad];
    pthread_mutex_unlock(&g_pads.lock);
    if (there)
        java_ui(do_shake, &s);
}
