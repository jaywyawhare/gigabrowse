#include "java_android.h"
#include "permit.h"
#include "shell.h"
#include <math.h>

enum { FLAG_FRONT = 0x20000, FLAG_TOP = 0x20000000 };

static struct {
    bool want, asked, on, closing;
} pip;

typedef struct Ask {
    f32 ratio;
    bool ok, on;
} Ask;

/**
 * Clamp a picture ratio to what Android picture-in-picture accepts.
 * @param ratio (f32) width by height
 * @return (f32)
 */
static f32 pip_ratio(f32 ratio) {
    if (!(ratio > .05f && ratio < 20))
        ratio = 16.f / 9;
    return CLAMP(ratio, 1.f / 2.39f, 2.39f);
}

/**
 * Make picture-in-picture parameters for a ratio.
 * @param e (JNIEnv*)
 * @param ratio (f32)
 * @return (jobject) or NULL
 */
static jobject pip_params(JNIEnv* e, f32 ratio) {
    const f32 r = pip_ratio(ratio);
    jobject rational =
        java_make(e, "android/util/Rational", "(II)V", (jint)lroundf(r * 1000), (jint)1000);
    jobject builder = java_make(e, "android/app/PictureInPictureParams$Builder", "()V");
    builder =
        java_ask(e, builder, "setAspectRatio",
                 "(Landroid/util/Rational;)Landroid/app/PictureInPictureParams$Builder;", rational);
    return java_ask(e, builder, "build", "()Landroid/app/PictureInPictureParams;");
}

/**
 * Job: ask the activity to enter picture-in-picture, or refuse when it cannot.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Ask
 * @return (void)
 */
static void do_enter(JNIEnv* e, jobject activity, void* ud) {
    Ask* a    = ud;
    jobject p = pip_params(e, a->ratio);
    a->ok     = p && java_ask_int(e, activity, "enterPictureInPictureMode",
                                  "(Landroid/app/PictureInPictureParams;)Z", p);
    if (!a->ok)
        a->ok = java_ask_int(e, activity, "enterPictureInPictureMode", "()Z");
    a->on = java_ask_int(e, activity, "isInPictureInPictureMode", "()Z");
}

/**
 * Job: give picture-in-picture another ratio.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Ask
 * @return (void)
 */
static void do_shape(JNIEnv* e, jobject activity, void* ud) {
    jobject p = pip_params(e, ((Ask*)ud)->ratio);
    if (p)
        java_tell(e, activity, "setPictureInPictureParams",
                  "(Landroid/app/PictureInPictureParams;)V", p);
}

/**
 * Job: read whether the activity is in picture-in-picture.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) Ask
 * @return (void)
 */
static void do_query(JNIEnv* e, jobject activity, void* ud) {
    ((Ask*)ud)->on = java_ask_int(e, activity, "isInPictureInPictureMode", "()Z");
}

/**
 * Job: bring the activity out of picture-in-picture.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_leave(JNIEnv* e, jobject activity, void* ud) {
    jobject cls, intent;
    UNUSED(ud);
    if (!java_ask_int(e, activity, "isInPictureInPictureMode", "()Z"))
        return;
    cls    = java_ask(e, activity, "getClass", "()Ljava/lang/Class;");
    intent = java_make(e, "android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                       activity, cls);
    java_ask(e, intent, "addFlags", "(I)Landroid/content/Intent;", FLAG_FRONT | FLAG_TOP);
    if (intent)
        java_tell(e, activity, "startActivity", "(Landroid/content/Intent;)V", intent);
}

/**
 * Tell whether the activity is showing picture-in-picture.
 * @return (bool)
 */
bool pip_android_on(void) { return pip.on || pip.asked; }

/**
 * Watch for the user leaving picture-in-picture, and keep the page told of the size.
 * @return (void)
 */
void pip_android_pump(void) {
    Ask a = {0};
    if (!pip.want && !pip.asked && !pip.on)
        return;
    java_ui(do_query, &a);
    if (pip.asked && a.on)
        pip.on = true;
    if (pip.on && !a.on && !pip.closing) {
        pip.want = pip.asked = pip.on = false;
        pip_press(PIP_BACK);
    } else if (!pip.asked && !a.on)
        pip.on = false;
}

/**
 * Open picture-in-picture; refuse when no activity is there or the system will not enter it.
 * @param r (Rect) its size, and its place on the screen if at_place
 * @param at_place (bool)
 * @return (void)
 */
void plat_pip_open(Rect r, bool at_place) {
    Ask a = {.ratio = r.h > 0 ? r.w / r.h : 16.f / 9};
    UNUSED(at_place);
    pip.want    = true;
    pip.closing = false;
    if (drive_asks())
        return;
    java_ui(do_enter, &a);
    pip.asked = a.ok;
    pip.on    = a.on || a.ok;
    if (!a.ok && !a.on)
        pip.want = false;
}

/**
 * Give picture-in-picture the proportions of the picture.
 * @param ratio (f32) width by height
 * @return (void)
 */
void plat_pip_shape(f32 ratio) {
    Ask a = {.ratio = ratio};
    if (!pip.want)
        return;
    java_ui(do_shape, &a);
}

/**
 * Show a picture; the window layer draws it while picture-in-picture is on.
 * @param f (const MediaFrame*) stays alive until the next one is shown
 * @return (void)
 */
void plat_pip_frame(const MediaFrame* f) {
    UNUSED(f);
    if (pip.want)
        plat_wake();
}

/**
 * What lies over the picture has changed.
 * @return (void)
 */
void plat_pip_dirty(void) {
    if (pip.want)
        plat_wake();
}

/**
 * Leave picture-in-picture.
 * @return (void)
 */
void plat_pip_close(void) {
    pip.closing = true;
    pip.want = pip.asked = pip.on = false;
    java_ui(do_leave, NULL);
    pip.closing = false;
}
