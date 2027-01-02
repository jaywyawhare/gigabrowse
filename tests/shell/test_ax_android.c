#include "../../src/shell/ax_android.c"
#include "../test.h"

static int views[2], activities[2], bound[2];
static jobject current;

/**
 * IsSameObject of the stand-in for Java.
 * @param e (JNIEnv*)
 * @param a (jobject)
 * @param b (jobject)
 * @return (jboolean)
 */
static jboolean same(JNIEnv* e, jobject a, jobject b) { return a == b; }

/**
 * NewGlobalRef of the stand-in: the object itself.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @return (jobject)
 */
static jobject keep(JNIEnv* e, jobject o) { return o; }

/**
 * DeleteGlobalRef of the stand-in.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @return (void)
 */
static void drop(JNIEnv* e, jobject o) {}

/**
 * RegisterNatives of the stand-in.
 * @param e (JNIEnv*)
 * @param k (jclass)
 * @param m (const JNINativeMethod*)
 * @param n (jint)
 * @return (jint)
 */
static jint registered(JNIEnv* e, jclass k, const JNINativeMethod* m, jint n) { return 0; }

/**
 * GetMethodID of the stand-in.
 * @param e (JNIEnv*)
 * @param k (jclass)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (jmethodID)
 */
static jmethodID method(JNIEnv* e, jclass k, const char* name, const char* sig) { return NULL; }

/**
 * NewObject of the stand-in.
 * @param e (JNIEnv*)
 * @param k (jclass)
 * @param m (jmethodID)
 * @return (jobject)
 */
static jobject made(JNIEnv* e, jclass k, jmethodID m, ...) { return (jobject)&current; }

/**
 * Stand in for the system services: there are none.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param name (const char*)
 * @return (jobject)
 */
jobject java_service(JNIEnv* e, jobject activity, const char* name) { return NULL; }

/**
 * Stand in for the loading of our classes.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (bool)
 */
bool java_dex(JNIEnv* e, jobject activity) { return true; }

/**
 * Stand in for the lookup of a class of ours.
 * @param e (JNIEnv*)
 * @param name (const char*)
 * @return (jclass)
 */
jclass java_cls(JNIEnv* e, const char* name) { return (jclass)&current; }

/**
 * Stand in for a call that asks an activity for its view.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (jobject)
 */
jobject java_ask(JNIEnv* e, jobject o, const char* name, const char* sig, ...) {
    return (jobject)&views[(int*)o - activities];
}

/**
 * Stand in for a call on a view: note which one got a delegate.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (bool)
 */
bool java_tell(JNIEnv* e, jobject o, const char* name, const char* sig, ...) {
    if (!strcmp(name, "setAccessibilityDelegate"))
        bound[(int*)o - views]++;
    return true;
}

/**
 * Check that the screen reader is bound to each activity that takes the place of another, once.
 * @return (int)
 */
int main(void) {
    static const struct JNINativeInterface table = {.IsSameObject    = same,
                                                    .NewGlobalRef    = keep,
                                                    .DeleteGlobalRef = drop,
                                                    .RegisterNatives = registered,
                                                    .GetMethodID     = method,
                                                    .NewObject       = made};
    JNIEnv e                                     = &table;
    for (int i = 0; i < 2; i++) {
        do_bind(&e, (jobject)&activities[i], NULL);
        do_bind(&e, (jobject)&activities[i], NULL);
    }
    CHECK(bound[0] == 1);
    CHECK(bound[1] == 1);
    CHECK(g_ax.host == (jobject)&views[1]);
    TEST_DONE();
}
