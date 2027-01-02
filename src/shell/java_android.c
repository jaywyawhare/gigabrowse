#include "java_android.h"
#include <android/looper.h>
#include <stdarg.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define LOCALS 256
#define POLL_MS 30
#define EMPTY 0x200B
#define TYPED_MAX 8000

typedef struct Job {
    void (*run)(JNIEnv* env, jobject activity, void* ud);
    void* ud;
    bool done;
} Job;

static struct {
    ANativeActivity* a;
    int jobs[2], timer;
    SoftSink* typed;
    jobject field;
    int round;
    u64 seen;
} g = {.jobs = {-1, -1}, .timer = -1};

static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_done  = PTHREAD_COND_INITIALIZER;

/**
 * Forget what Java has thrown.
 * @param e (JNIEnv*)
 * @return (bool) whether there was something
 */
bool java_threw(JNIEnv* e) {
    if (!(*e)->ExceptionCheck(e))
        return false;
    (*e)->ExceptionClear(e);
    return true;
}

/**
 * Find a method of an object.
 * @param e (JNIEnv*)
 * @param o (jobject) or NULL
 * @param name (const char*)
 * @param sig (const char*)
 * @return (jmethodID) NULL when there is none
 */
static jmethodID method(JNIEnv* e, jobject o, const char* name, const char* sig) {
    if (!o)
        return NULL;
    jclass k    = (*e)->GetObjectClass(e, o);
    jmethodID m = (*e)->GetMethodID(e, k, name, sig);
    (*e)->DeleteLocalRef(e, k);
    return java_threw(e) ? NULL : m;
}

/**
 * Call a method that returns an object.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (jobject) or NULL
 */
jobject java_ask(JNIEnv* e, jobject o, const char* name, const char* sig, ...) {
    jmethodID m = method(e, o, name, sig);
    if (!m)
        return NULL;
    va_list v;
    va_start(v, sig);
    jobject r = (*e)->CallObjectMethodV(e, o, m, v);
    va_end(v);
    return java_threw(e) ? NULL : r;
}

/**
 * Call a method that returns a boolean or an int.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @param name (const char*)
 * @param sig (const char*) ends in Z or I
 * @return (jint)
 */
jint java_ask_int(JNIEnv* e, jobject o, const char* name, const char* sig, ...) {
    jmethodID m = method(e, o, name, sig);
    if (!m)
        return 0;
    va_list v;
    va_start(v, sig);
    const bool is_bool = sig[strlen(sig) - 1] == 'Z';
    jint r = is_bool ? (*e)->CallBooleanMethodV(e, o, m, v) : (*e)->CallIntMethodV(e, o, m, v);
    va_end(v);
    return java_threw(e) ? 0 : r;
}

/**
 * Call a method that returns nothing.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (bool) false when it is not there or threw something
 */
bool java_tell(JNIEnv* e, jobject o, const char* name, const char* sig, ...) {
    jmethodID m = method(e, o, name, sig);
    if (!m)
        return false;
    va_list v;
    va_start(v, sig);
    (*e)->CallVoidMethodV(e, o, m, v);
    va_end(v);
    return !java_threw(e);
}

/**
 * Make an object.
 * @param e (JNIEnv*)
 * @param class (const char*) with slashes
 * @param sig (const char*) of its constructor
 * @return (jobject) or NULL
 */
jobject java_make(JNIEnv* e, const char* class, const char* sig, ...) {
    jclass k    = (*e)->FindClass(e, class);
    jmethodID m = k ? (*e)->GetMethodID(e, k, "<init>", sig) : NULL;
    if (java_threw(e) || !m)
        return NULL;
    va_list v;
    va_start(v, sig);
    jobject r = (*e)->NewObjectV(e, k, m, v);
    va_end(v);
    return java_threw(e) ? NULL : r;
}

/**
 * Call a static method that returns an object.
 * @param e (JNIEnv*)
 * @param class (const char*)
 * @param name (const char*)
 * @param sig (const char*)
 * @return (jobject) or NULL
 */
jobject java_ask_class(JNIEnv* e, const char* class, const char* name, const char* sig, ...) {
    jclass k    = (*e)->FindClass(e, class);
    jmethodID m = k ? (*e)->GetStaticMethodID(e, k, name, sig) : NULL;
    if (java_threw(e) || !m)
        return NULL;
    va_list v;
    va_start(v, sig);
    jobject r = (*e)->CallStaticObjectMethodV(e, k, m, v);
    va_end(v);
    return java_threw(e) ? NULL : r;
}

/**
 * Make a Java string.
 * @param e (JNIEnv*)
 * @param s (Str)
 * @return (jstring) or NULL
 */
jstring java_text(JNIEnv* e, Str s) {
    u16* u    = xmalloc((s.n + 1) * sizeof *u);
    size_t n  = utf8_to_utf16(s, u);
    jstring r = (*e)->NewString(e, u, (jsize)n);
    free(u);
    return java_threw(e) ? NULL : r;
}

/**
 * Append a Java string.
 * @param e (JNIEnv*)
 * @param s (jstring) or NULL
 * @param out (Buf*)
 * @return (bool) false for NULL
 */
bool java_from_text(JNIEnv* e, jstring s, Buf* out) {
    if (!s)
        return false;
    const jsize n = (*e)->GetStringLength(e, s);
    u16* u        = xmalloc(((size_t)n + 1) * sizeof *u);
    (*e)->GetStringRegion(e, s, 0, n, u);
    utf16_to_utf8(u, (size_t)n, out);
    free(u);
    return !java_threw(e);
}

/**
 * Append what an object says it is.
 * @param e (JNIEnv*)
 * @param o (jobject)
 * @param out (Buf*)
 * @return (bool)
 */
static bool text_of(JNIEnv* e, jobject o, Buf* out) {
    return java_from_text(e, java_ask(e, o, "toString", "()Ljava/lang/String;"), out);
}

/**
 * Return a service of the system.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param name (const char*)
 * @return (jobject) or NULL
 */
jobject java_service(JNIEnv* e, jobject activity, const char* name) {
    return java_ask(e, activity, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;",
                    java_text(e, str_c(name)));
}

/**
 * Run a job with room for the objects it makes.
 * @param j (Job*)
 * @return (void)
 */
static void run(Job* j) {
    JNIEnv* e = g.a ? g.a->env : NULL;
    if (e && (*e)->PushLocalFrame(e, LOCALS) == 0) {
        j->run(e, g.a->clazz, j->ud);
        java_threw(e);
        (*e)->PopLocalFrame(e, NULL);
    }
    pthread_mutex_lock(&job_lock);
    j->done = true;
    pthread_cond_broadcast(&job_done);
    pthread_mutex_unlock(&job_lock);
}

/**
 * Looper callback: do the jobs that wait.
 * @param fd (int)
 * @param events (int)
 * @param ud (void*)
 * @return (int) 1: go on listening
 */
static int on_jobs(int fd, int events, void* ud) {
    Job* j;
    while (read(fd, &j, sizeof(Job*)) == (ssize_t)sizeof(Job*))
        run(j);
    return 1;
}

/**
 * Do the jobs that wait now, for a callback that takes a while.
 * @return (void)
 */
void java_serve(void) { on_jobs(g.jobs[0], 0, NULL); }

/**
 * Have a job done on the thread of the user interface, and wait for that.
 * @param f (void (*)(JNIEnv*, jobject, void*)) is not called when no activity is there
 * @param ud (void*)
 * @return (void)
 */
void java_ui(void (*f)(JNIEnv*, jobject, void*), void* ud) {
    Job job = {f, ud, false}, *j = &job;
    if (g.jobs[1] < 0 || write(g.jobs[1], &j, sizeof(Job*)) != (ssize_t)sizeof(Job*))
        return;
    pthread_mutex_lock(&job_lock);
    while (!job.done)
        pthread_cond_wait(&job_done, &job_lock);
    pthread_mutex_unlock(&job_lock);
}

/**
 * Start or stop the clock by which the text is looked at.
 * @param on (bool)
 * @return (void)
 */
static void set_clock(bool on) {
    const struct timespec t = {0, on ? POLL_MS * 1000000L : 0};
    timerfd_settime(g.timer, 0, &(struct itimerspec){t, t}, NULL);
}

/**
 * Tell the browser what is in the field, if that has changed.
 * @param e (JNIEnv*)
 * @return (void)
 */
static void look(JNIEnv* e) {
    jobject text = java_ask(e, g.field, "getText", "()Landroid/text/Editable;");
    jstring s    = java_ask(e, text, "toString", "()Ljava/lang/String;");
    jclass k     = (*e)->FindClass(e, "android/view/inputmethod/BaseInputConnection");
    if (java_threw(e) || !s || !k)
        return;
    jint at[2];
    for (int i = 0; i < 2; i++) {
        jmethodID m =
            (*e)->GetStaticMethodID(e, k, i ? "getComposingSpanEnd" : "getComposingSpanStart",
                                    "(Landroid/text/Spannable;)I");
        at[i] = java_threw(e) || !m ? -1 : (*e)->CallStaticIntMethod(e, k, m, text);
        at[i] = java_threw(e) ? -1 : at[i];
    }
    static u16 u[TYPED_MAX];
    const jsize n = MIN((*e)->GetStringLength(e, s), TYPED_MAX);
    (*e)->GetStringRegion(e, s, 0, n, u);
    if (java_threw(e))
        return;
    const u64 now = str_hash(str_n((const char*)u, (size_t)n * sizeof *u)) ^ (u64)(u32)at[0] << 32 ^
                    (u64)(u32)at[1] << 1;
    if (now == g.seen)
        return;
    g.seen          = now;
    const jsize off = n && u[0] == EMPTY;
    g.typed(n ? u + off : NULL, (size_t)(n - off), at[0] - off, at[1] - off, g.round);
}

/**
 * Looper callback: the clock of the keyboard.
 * @param fd (int)
 * @param events (int)
 * @param ud (void*)
 * @return (int) 1
 */
static int on_clock(int fd, int events, void* ud) {
    u64 times;
    if (read(fd, &times, sizeof times) < 0 || !g.a || !g.field)
        return 1;
    JNIEnv* e = g.a->env;
    if ((*e)->PushLocalFrame(e, LOCALS) == 0) {
        look(e);
        java_threw(e);
        (*e)->PopLocalFrame(e, NULL);
    }
    return 1;
}

typedef struct Keyboard {
    bool on;
    SoftKind kind;
    int round;
} Keyboard;

/**
 * Make the field that input methods write into. The window belongs to our own drawing, so Android
 * never shows it.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (void)
 */
static void make_field(JNIEnv* e, jobject activity) {
    enum { NEVER = 8 };

    jobject f = java_make(e, "android/widget/EditText", "(Landroid/content/Context;)V", activity);
    java_tell(e, f, "setImportantForAutofill", "(I)V", NEVER);
    java_tell(e, f, "setImportantForContentCapture", "(I)V", NEVER);
    jobject at = java_make(e, "android/view/ViewGroup$LayoutParams", "(II)V", 1, 1);
    if (f && at &&
        java_tell(e, activity, "addContentView",
                  "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V", f, at))
        g.field = (*e)->NewGlobalRef(e, f);
}

/**
 * Job: show the keyboard for a new text, or hide it.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Keyboard
 * @return (void)
 */
static void do_keyboard(JNIEnv* e, jobject activity, void* ud) {
    enum { TEXT = 1, NUMBER = 2, PHONE = 3, LINES = 0x20000, SENTENCES = 0x4000 };

    enum { SIGNED = 0x1000, DECIMAL = 0x2000, URI = 0x10, EMAIL = 0x20, SECRET = 0x80 };

    enum { GO = 2, NO_FULL = 0x2000000, NO_EXTRACT = 0x10000000, NO_LEARNING = 0x1000000 };

    static const int types[] = {
        [SOFT_TEXT] = TEXT | SENTENCES, [SOFT_LINES] = TEXT | LINES | SENTENCES,
        [SOFT_ADDRESS] = TEXT | URI,    [SOFT_EMAIL] = TEXT | EMAIL,
        [SOFT_PHONE] = PHONE,           [SOFT_NUMBER] = NUMBER | SIGNED | DECIMAL,
        [SOFT_PASSWORD] = TEXT | SECRET};
    const Keyboard* k = ud;
    jobject manager   = java_service(e, activity, "input_method");
    if (!k->on) {
        set_clock(false);
        jobject token = java_ask(e, g.field, "getWindowToken", "()Landroid/os/IBinder;");
        if (token)
            java_ask_int(e, manager, "hideSoftInputFromWindow", "(Landroid/os/IBinder;I)Z", token,
                         0);
        return;
    }
    if (!g.field)
        make_field(e, activity);
    g.round = k->round;
    g.seen  = 0;
    java_tell(e, g.field, "setImeOptions", "(I)V", GO | NO_FULL | NO_EXTRACT | NO_LEARNING);
    if (java_ask_int(e, g.field, "getInputType", "()I") != types[k->kind])
        java_tell(e, g.field, "setInputType", "(I)V", types[k->kind]);
    java_tell(e, g.field, "setText", "(Ljava/lang/CharSequence;)V",
              java_text(e, S("\xE2\x80\x8B")));
    java_tell(e, g.field, "setSelection", "(I)V", 1);
    java_ask_int(e, g.field, "requestFocus", "()Z");
    java_tell(e, manager, "restartInput", "(Landroid/view/View;)V", g.field);
    java_ask_int(e, manager, "showSoftInput", "(Landroid/view/View;I)Z", g.field, 0);
    look(e);
    set_clock(true);
}

/**
 * Show the keyboard on the screen for a new text, or hide it.
 * @param on (bool)
 * @param kind (SoftKind)
 * @param round (int) comes back with what is typed
 * @return (void)
 */
void java_keyboard(bool on, SoftKind kind, int round) {
    java_ui(do_keyboard, &(Keyboard){on, kind, round});
}

/**
 * Tell what a key types, by the layout of its keyboard.
 * @param ev (const AInputEvent*)
 * @param types (u32*) with the modifier keys that are held
 * @param plain (u32*) without
 * @return (void)
 */
void java_key_text(const AInputEvent* ev, u32* types, u32* plain) {
    enum { DEAD = 0x80000000u, SHIFT = AMETA_SHIFT_ON | AMETA_CAPS_LOCK_ON | AMETA_ALT_RIGHT_ON };

    *types = *plain = 0;
    if (!g.a)
        return;
    JNIEnv* e = g.a->env;
    if ((*e)->PushLocalFrame(e, LOCALS) != 0)
        return;
    jobject map = java_ask_class(e, "android/view/KeyCharacterMap", "load",
                                 "(I)Landroid/view/KeyCharacterMap;", AInputEvent_getDeviceId(ev));
    const int code = AKeyEvent_getKeyCode(ev), meta = AKeyEvent_getMetaState(ev);
    *types = (u32)java_ask_int(e, map, "get", "(II)I", code, meta & SHIFT);
    *plain = (u32)java_ask_int(e, map, "get", "(II)I", code, meta & AMETA_SHIFT_ON);
    *types &= ~DEAD;
    *plain &= ~DEAD;
    (*e)->PopLocalFrame(e, NULL);
}

typedef struct Texts {
    Str a, b;
    Buf* out;
    bool secret, ok;
} Texts;

/**
 * Job: append the text of the clipboard.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Texts
 * @return (void)
 */
static void do_clip_read(JNIEnv* e, jobject activity, void* ud) {
    Texts* t      = ud;
    jobject clips = java_ask(e, java_service(e, activity, "clipboard"), "getPrimaryClip",
                             "()Landroid/content/ClipData;");
    if (java_ask_int(e, clips, "getItemCount", "()I") < 1)
        return;
    jobject item = java_ask(e, clips, "getItemAt", "(I)Landroid/content/ClipData$Item;", 0);
    jobject text = java_ask(e, item, "coerceToText",
                            "(Landroid/content/Context;)Ljava/lang/CharSequence;", activity);
    t->ok        = text && text_of(e, text, t->out) && t->out->n > 0;
}

/**
 * Append the text of the clipboard.
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool java_clip_read(Buf* out) {
    Texts t = {.out = out};
    java_ui(do_clip_read, &t);
    return t.ok;
}

/**
 * Job: put a text on the clipboard.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Texts
 * @return (void)
 */
static void do_clip_write(JNIEnv* e, jobject activity, void* ud) {
    const Texts* t = ud;
    jstring text   = java_text(e, t->a);
    jobject clip   = java_ask_class(
        e, "android/content/ClipData", "newPlainText",
        "(Ljava/lang/CharSequence;Ljava/lang/CharSequence;)Landroid/content/ClipData;",
        java_text(e, S("")), text);
    if (t->secret) {
        jobject about = java_ask(e, clip, "getDescription", "()Landroid/content/ClipDescription;");
        jobject more  = java_make(e, "android/os/PersistableBundle", "()V");
        java_tell(e, more, "putBoolean", "(Ljava/lang/String;Z)V",
                  java_text(e, S("android.content.extra.IS_SENSITIVE")), JNI_TRUE);
        java_tell(e, about, "setExtras", "(Landroid/os/PersistableBundle;)V", more);
    }
    if (clip)
        java_tell(e, java_service(e, activity, "clipboard"), "setPrimaryClip",
                  "(Landroid/content/ClipData;)V", clip);
}

/**
 * Put a text on the clipboard.
 * @param s (Str)
 * @param secret (bool)
 * @return (void)
 */
void java_clip_write(Str s, bool secret) {
    java_ui(do_clip_write, &(Texts){.a = s, .secret = secret});
}

/**
 * Make an intent.
 * @param e (JNIEnv*)
 * @param action (const char*)
 * @return (jobject) or NULL
 */
static jobject intent(JNIEnv* e, const char* action) {
    return java_make(e, "android/content/Intent", "(Ljava/lang/String;)V",
                     java_text(e, str_c(action)));
}

/**
 * Add a text to an intent.
 * @param e (JNIEnv*)
 * @param i (jobject)
 * @param name (const char*)
 * @param text (Str)
 * @return (void)
 */
static void put_extra(JNIEnv* e, jobject i, const char* name, Str text) {
    java_ask(e, i, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
             java_text(e, str_c(name)), java_text(e, text));
}

/**
 * Job: let the user choose whom to give an address.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Texts
 * @return (void)
 */
static void do_share(JNIEnv* e, jobject activity, void* ud) {
    const Texts* t = ud;
    jobject i      = intent(e, "android.intent.action.SEND");
    java_ask(e, i, "setType", "(Ljava/lang/String;)Landroid/content/Intent;",
             java_text(e, S("text/plain")));
    put_extra(e, i, "android.intent.extra.TEXT", t->a);
    if (t->b.n)
        put_extra(e, i, "android.intent.extra.SUBJECT", t->b);
    jobject ask_whom = java_ask_class(
        e, "android/content/Intent", "createChooser",
        "(Landroid/content/Intent;Ljava/lang/CharSequence;)Landroid/content/Intent;", i, NULL);
    jobject us = java_ask(e, activity, "getComponentName", "()Landroid/content/ComponentName;");
    jobjectArray no = us ? (*e)->NewObjectArray(e, 1, (*e)->GetObjectClass(e, us), us) : NULL;
    if (no)
        java_ask(e, ask_whom, "putExtra",
                 "(Ljava/lang/String;[Landroid/os/Parcelable;)Landroid/content/Intent;",
                 java_text(e, S("android.intent.extra.EXCLUDE_COMPONENTS")), no);
    if (ask_whom)
        java_tell(e, activity, "startActivity", "(Landroid/content/Intent;)V", ask_whom);
}

/**
 * Show the sheet of the system for sharing an address.
 * @param url (Str)
 * @param title (Str)
 * @return (void)
 */
void java_share(Str url, Str title) { java_ui(do_share, &(Texts){.a = url, .b = title}); }

/**
 * Make an intent to see an address.
 * @param e (JNIEnv*)
 * @param url (Str)
 * @return (jobject) or NULL
 */
static jobject view_of(JNIEnv* e, Str url) {
    jobject uri = java_ask_class(e, "android/net/Uri", "parse",
                                 "(Ljava/lang/String;)Landroid/net/Uri;", java_text(e, url));
    jobject i   = uri ? intent(e, "android.intent.action.VIEW") : NULL;
    java_ask(e, i, "setData", "(Landroid/net/Uri;)Landroid/content/Intent;", uri);
    java_ask(e, i, "addCategory", "(Ljava/lang/String;)Landroid/content/Intent;",
             java_text(e, S("android.intent.category.BROWSABLE")));
    return i;
}

/**
 * Job: open an address in the program it is for.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Texts
 * @return (void)
 */
static void do_view(JNIEnv* e, jobject activity, void* ud) {
    jobject i = view_of(e, ((const Texts*)ud)->a);
    if (i)
        java_tell(e, activity, "startActivity", "(Landroid/content/Intent;)V", i);
}

/**
 * Open an address in the program it is for.
 * @param url (const char*)
 * @return (void)
 */
void java_view(const char* url) { java_ui(do_view, &(Texts){.a = str_c(url)}); }

/**
 * Job: show the folder for downloads.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_downloads(JNIEnv* e, jobject activity, void* ud) {
    jobject i = intent(e, "android.intent.action.VIEW_DOWNLOADS");
    if (i)
        java_tell(e, activity, "startActivity", "(Landroid/content/Intent;)V", i);
}

/**
 * Show the folder for downloads in the program that the system has for it.
 * @return (void)
 */
void java_downloads(void) { java_ui(do_downloads, NULL); }

/**
 * Job: find that program.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Texts
 * @return (void)
 */
static void do_viewer(JNIEnv* e, jobject activity, void* ud) {
    Texts* t = ud;
    jobject all =
        java_ask(e, activity, "getPackageManager", "()Landroid/content/pm/PackageManager;");
    jobject who  = java_ask(e, all, "resolveActivity",
                            "(Landroid/content/Intent;I)Landroid/content/pm/ResolveInfo;",
                            view_of(e, t->a), 0);
    jobject name = java_ask(e, who, "loadLabel",
                            "(Landroid/content/pm/PackageManager;)Ljava/lang/CharSequence;", all);
    t->ok        = name && text_of(e, name, t->out);
}

/**
 * Append the name of the program that opens an address.
 * @param url (const char*)
 * @param name (Buf*)
 * @return (bool) false when there is none
 */
bool java_viewer(const char* url, Buf* name) {
    Texts t = {.a = str_c(url), .out = name};
    java_ui(do_viewer, &t);
    return t.ok;
}

/**
 * Return what carries the bars of the system.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (jobject) or NULL
 */
static jobject decor(JNIEnv* e, jobject activity) {
    return java_ask(e, java_ask(e, activity, "getWindow", "()Landroid/view/Window;"),
                    "getDecorView", "()Landroid/view/View;");
}

enum {
    HIDE_BOTTOM = 0x2,
    HIDE_TOP    = 0x4,
    DARK_BOTTOM = 0x10,
    STICKY      = 0x1000,
    DARK_TOP    = 0x2000,
    HIDE_ALL    = HIDE_BOTTOM | HIDE_TOP | STICKY,
    DARK_SIGNS  = DARK_BOTTOM | DARK_TOP
};

typedef struct Flags {
    int set, clear;
} Flags;

/**
 * Job: change how the bars of the system look.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Flags
 * @return (void)
 */
static void do_flags(JNIEnv* e, jobject activity, void* ud) {
    const Flags* f = ud;
    jobject v      = decor(e, activity);
    const jint was = java_ask_int(e, v, "getSystemUiVisibility", "()I");
    java_tell(e, v, "setSystemUiVisibility", "(I)V", (was & ~f->clear) | f->set);
}

/**
 * Hide the bars of the system, or show them.
 * @param on (bool)
 * @return (void)
 */
void java_full_screen(bool on) {
    java_ui(do_flags, &(Flags){on ? HIDE_ALL : 0, on ? 0 : HIDE_ALL});
}

/**
 * Tell the system whether its bars are over something dark.
 * @param dark (bool)
 * @return (void)
 */
void java_bars(bool dark) {
    java_ui(do_flags, &(Flags){dark ? 0 : DARK_SIGNS, dark ? DARK_SIGNS : 0});
}

/**
 * Job: allow pictures of the window, or not.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a bool
 * @return (void)
 */
static void do_secret(JNIEnv* e, jobject activity, void* ud) {
    enum { SECURE = 0x2000 };

    jobject w = java_ask(e, activity, "getWindow", "()Landroid/view/Window;");
    java_tell(e, w, *(const bool*)ud ? "addFlags" : "clearFlags", "(I)V", SECURE);
}

/**
 * Keep pictures of the window from being taken, or allow them again.
 * @param on (bool)
 * @return (void)
 */
void java_secret(bool on) { java_ui(do_secret, &on); }

/**
 * Job: let the program before come to the front.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_to_back(JNIEnv* e, jobject activity, void* ud) {
    java_ask_int(e, activity, "moveTaskToBack", "(Z)Z", JNI_TRUE);
}

/**
 * Let the program before come to the front.
 * @return (void)
 */
void java_to_back(void) { java_ui(do_to_back, NULL); }

/**
 * Job: end the activity.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_finish(JNIEnv* e, jobject activity, void* ud) {
    java_tell(e, activity, "finishAndRemoveTask", "()V");
}

/**
 * End the activity.
 * @return (void)
 */
void java_finish(void) { java_ui(do_finish, NULL); }

#define KEYSTORE "AndroidKeyStore"
#define KEY_ALIAS "secrets"
#define PADDING "NoPadding"
#define IV_LEN 12
#define TAG_BITS 128
#define FOR_BOTH 3
#define SPEC "android/security/keystore/KeyGenParameterSpec"
#define TO_BUILDER ")L" SPEC "$Builder;"

typedef struct Seal {
    bool open, ok;
    Str in;
    Buf* out;
} Seal;

/**
 * Make a Java array of bytes.
 * @param e (JNIEnv*)
 * @param s (Str)
 * @return (jbyteArray) or NULL
 */
static jbyteArray to_bytes(JNIEnv* e, Str s) {
    jbyteArray a = (*e)->NewByteArray(e, (jsize)s.n);
    if (java_threw(e) || !a)
        return NULL;
    (*e)->SetByteArrayRegion(e, a, 0, (jsize)s.n, (const jbyte*)s.p);
    return java_threw(e) ? NULL : a;
}

/**
 * Append a Java array of bytes.
 * @param e (JNIEnv*)
 * @param a (jbyteArray) or NULL
 * @param out (Buf*)
 * @return (bool) false for NULL
 */
static bool from_bytes(JNIEnv* e, jbyteArray a, Buf* out) {
    if (!a)
        return false;
    const jsize n = (*e)->GetArrayLength(e, a);
    buf_reserve(out, (size_t)n + 1);
    (*e)->GetByteArrayRegion(e, a, 0, n, (jbyte*)out->p + out->n);
    if (java_threw(e))
        return false;
    out->n += (size_t)n;
    return true;
}

/**
 * Overwrite a Java array that held a secret.
 * @param e (JNIEnv*)
 * @param a (jbyteArray) or NULL
 * @return (void)
 */
static void wipe(JNIEnv* e, jbyteArray a) {
    const jsize n = a ? (*e)->GetArrayLength(e, a) : 0;
    jbyte* zero   = xcalloc((size_t)n + 1, 1);
    if (n)
        (*e)->SetByteArrayRegion(e, a, 0, n, zero);
    free(zero);
    java_threw(e);
}

/**
 * Make an array with one string.
 * @param e (JNIEnv*)
 * @param s (Str)
 * @return (jobjectArray) or NULL
 */
static jobjectArray one_text(JNIEnv* e, Str s) {
    jclass k       = (*e)->FindClass(e, "java/lang/String");
    jobjectArray a = k ? (*e)->NewObjectArray(e, 1, k, java_text(e, s)) : NULL;
    return java_threw(e) ? NULL : a;
}

/**
 * Find our key in the Keystore.
 * @param e (JNIEnv*)
 * @return (jobject) or NULL
 */
static jobject find_key(JNIEnv* e) {
    jobject store =
        java_ask_class(e, "java/security/KeyStore", "getInstance",
                       "(Ljava/lang/String;)Ljava/security/KeyStore;", java_text(e, S(KEYSTORE)));
    if (!java_tell(e, store, "load", "(Ljava/security/KeyStore$LoadStoreParameter;)V", NULL))
        return NULL;
    return java_ask(e, store, "getKey", "(Ljava/lang/String;[C)Ljava/security/Key;",
                    java_text(e, S(KEY_ALIAS)), NULL);
}

/**
 * Have the Keystore make our key, for AES-256-GCM only.
 * @param e (JNIEnv*)
 * @return (jobject) or NULL
 */
static jobject new_key(JNIEnv* e) {
    jobject b = java_make(e, SPEC "$Builder", "(Ljava/lang/String;I)V", java_text(e, S(KEY_ALIAS)),
                          (jint)FOR_BOTH);
    b = java_ask(e, b, "setBlockModes", "([Ljava/lang/String;" TO_BUILDER, one_text(e, S("GCM")));
    b = java_ask(e, b, "setEncryptionPaddings", "([Ljava/lang/String;" TO_BUILDER,
                 one_text(e, S(PADDING)));
    b = java_ask(e, b, "setKeySize", "(I" TO_BUILDER, (jint)256);
    jobject spec = java_ask(e, b, "build", "()L" SPEC ";");
    jobject gen =
        java_ask_class(e, "javax/crypto/KeyGenerator", "getInstance",
                       "(Ljava/lang/String;Ljava/lang/String;)Ljavax/crypto/KeyGenerator;",
                       java_text(e, S("AES")), java_text(e, S(KEYSTORE)));
    if (!spec || !java_tell(e, gen, "init", "(Ljava/security/spec/AlgorithmParameterSpec;)V", spec))
        return NULL;
    return java_ask(e, gen, "generateKey", "()Ljavax/crypto/SecretKey;");
}

/**
 * Make a cipher ready to seal, or to open what begins with its nonce.
 * @param e (JNIEnv*)
 * @param s (const Seal*)
 * @return (jobject) or NULL
 */
static jobject cipher_for(JNIEnv* e, const Seal* s) {
    jobject key = find_key(e);
    if (!key && !s->open)
        key = new_key(e);
    jobject c = java_ask_class(e, "javax/crypto/Cipher", "getInstance",
                               "(Ljava/lang/String;)Ljavax/crypto/Cipher;",
                               java_text(e, S("AES/GCM/" PADDING)));
    if (!key || !c)
        return NULL;
    if (!s->open)
        return java_tell(e, c, "init", "(ILjava/security/Key;)V", (jint)1, key) ? c : NULL;
    jobject spec = java_make(e, "javax/crypto/spec/GCMParameterSpec", "(I[B)V", (jint)TAG_BITS,
                             to_bytes(e, (Str){s->in.p, IV_LEN}));
    const bool ok =
        spec && java_tell(e, c, "init",
                          "(ILjava/security/Key;Ljava/security/spec/AlgorithmParameterSpec;)V",
                          (jint)2, key, spec);
    return ok ? c : NULL;
}

/**
 * Job: seal or open something with the key in the Keystore.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Seal
 * @return (void)
 */
static void do_seal(JNIEnv* e, jobject activity, void* ud) {
    Seal* s   = ud;
    jobject c = cipher_for(e, s);
    if (!c)
        return;
    if (!s->open) {
        const size_t was = s->out->n;
        if (!from_bytes(e, java_ask(e, c, "getIV", "()[B"), s->out) || s->out->n - was != IV_LEN)
            return;
    }
    const size_t skip = s->open ? IV_LEN : 0;
    jbyteArray in     = to_bytes(e, (Str){s->in.p + skip, s->in.n - skip});
    jbyteArray done   = in ? java_ask(e, c, "doFinal", "([B)[B", in) : NULL;
    s->ok             = from_bytes(e, done, s->out);
    wipe(e, s->open ? done : in);
}

/**
 * Seal something with a key that never leaves the Android Keystore, or open it.
 * @param open (bool)
 * @param in (Str)
 * @param out (Buf*) is appended to
 * @return (bool) false also when no activity is there
 */
bool java_seal(bool open, Str in, Buf* out) {
    Seal s = {.open = open, .in = in, .out = out};
    if (in.n > INT32_MAX || (open && in.n <= IV_LEN))
        return false;
    java_ui(do_seal, &s);
    return s.ok;
}

typedef struct Near {
    OsNear* out;
    char name[IFNAMSIZ];
    u32 net;
    bool ok;
} Near;

/**
 * Take the router out of a route, if it is the one to everywhere by IPv4.
 * @param e (JNIEnv*)
 * @param route (jobject)
 * @param to (OsAddr*)
 * @return (bool)
 */
static bool router_of(JNIEnv* e, jobject route, OsAddr* to) {
    if (!java_ask_int(e, route, "isDefaultRoute", "()Z"))
        return false;
    jobject at       = java_ask(e, route, "getGateway", "()Ljava/net/InetAddress;");
    jbyteArray bytes = java_ask(e, at, "getAddress", "()[B");
    if (!bytes || (*e)->GetArrayLength(e, bytes) != 4)
        return false;
    (*e)->GetByteArrayRegion(e, bytes, 0, 4, (jbyte*)to->ip);
    return !java_threw(e) && (to->ip[0] | to->ip[1] | to->ip[2] | to->ip[3]);
}

/**
 * Job: ask for the network in use, its interface and its router.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a Near
 * @return (void)
 */
static void do_near(JNIEnv* e, jobject activity, void* ud) {
    enum { MOST = 64 };

    Near* n      = ud;
    Buf name     = {0};
    jobject all  = java_service(e, activity, "connectivity");
    jobject net  = java_ask(e, all, "getActiveNetwork", "()Landroid/net/Network;");
    jobject link = net ? java_ask(e, all, "getLinkProperties",
                                  "(Landroid/net/Network;)Landroid/net/LinkProperties;", net)
                       : NULL;
    if (java_from_text(e, java_ask(e, link, "getInterfaceName", "()Ljava/lang/String;"), &name))
        snprintf(n->name, sizeof n->name, STR_FMT, STR_ARG(buf_str(&name)));
    buf_free(&name);
    n->net         = (u32)java_ask_int(e, net, "hashCode", "()I");
    jobject routes = java_ask(e, link, "getRoutes", "()Ljava/util/List;");
    const jint sum = MIN(java_ask_int(e, routes, "size", "()I"), MOST);
    for (jint i = 0; i < sum && !n->ok && (*e)->PushLocalFrame(e, LOCALS) == 0; i++) {
        n->ok =
            router_of(e, java_ask(e, routes, "get", "(I)Ljava/lang/Object;", i), &n->out->router);
        (*e)->PopLocalFrame(e, NULL);
    }
}

/**
 * Tell which local network this phone is in.
 * @param out (OsNear*)
 * @return (bool)
 */
bool java_near(OsNear* out) {
    static u8 start[6];
    const unsigned want = IFF_UP | IFF_RUNNING | IFF_BROADCAST;
    struct ifaddrs* all = NULL;
    bool found          = false;
    *out                = (OsNear){0};
    Near n              = {.out = out};
    java_ui(do_near, &n);
    if (!n.ok || !*n.name || getifaddrs(&all))
        return false;
    for (const struct ifaddrs* a = all; a && !found; a = a->ifa_next) {
        if (strcmp(a->ifa_name, n.name) || (a->ifa_flags & want) != want || !a->ifa_addr ||
            a->ifa_addr->sa_family != AF_INET || !a->ifa_netmask || !a->ifa_broadaddr)
            continue;
        u32 mask;
        memcpy(out->me.ip, &((const struct sockaddr_in*)a->ifa_addr)->sin_addr, 4);
        memcpy(out->all.ip, &((const struct sockaddr_in*)a->ifa_broadaddr)->sin_addr, 4);
        memcpy(&mask, &((const struct sockaddr_in*)a->ifa_netmask)->sin_addr, 4);
        out->bits = __builtin_popcount(mask);
        found     = true;
    }
    freeifaddrs(all);
    if (!start[0]) {
        os_random(start, sizeof start);
        start[0] |= 1;
    }
    memcpy(out->mac, start, sizeof start);
    for (int i = 0; i < 4; i++)
        out->mac[2 + i] ^= (u8)(n.net >> 8 * i);
    return found;
}

/**
 * Read a number out of an object.
 * @param e (JNIEnv*)
 * @param o (jobject) or NULL
 * @param name (const char*)
 * @return (jint) 0 when it is not there
 */
static jint field_int(JNIEnv* e, jobject o, const char* name) {
    if (!o)
        return 0;
    jfieldID f = (*e)->GetFieldID(e, (*e)->GetObjectClass(e, o), name, "I");
    return java_threw(e) || !f ? 0 : (*e)->GetIntField(e, o, f);
}

/**
 * Read what the user has set about the screen.
 * @param a (ANativeActivity*)
 * @param dark (bool*)
 * @return (int) dots per inch; 0 when that is not known
 */
int java_screen(ANativeActivity* a, bool* dark) {
    enum { NIGHT_MASK = 0x30, NIGHT_YES = 0x20 };

    JNIEnv* e = a->env;
    if ((*e)->PushLocalFrame(e, LOCALS) != 0)
        return 0;
    jobject all    = java_ask(e, a->clazz, "getResources", "()Landroid/content/res/Resources;");
    jobject c      = java_ask(e, all, "getConfiguration", "()Landroid/content/res/Configuration;");
    *dark          = (field_int(e, c, "uiMode") & NIGHT_MASK) == NIGHT_YES;
    const jint dpi = field_int(e, c, "densityDpi");
    (*e)->PopLocalFrame(e, NULL);
    return dpi;
}

/**
 * Append the address or the text that an activity was started with.
 * @param a (ANativeActivity*)
 * @param out (Buf*)
 * @return (bool) false when there is none
 */
bool java_intent(ANativeActivity* a, Buf* out) {
    JNIEnv* e = a->env;
    if ((*e)->PushLocalFrame(e, LOCALS) != 0)
        return false;
    jobject i = java_ask(e, a->clazz, "getIntent", "()Landroid/content/Intent;");
    bool has  = java_from_text(e, java_ask(e, i, "getDataString", "()Ljava/lang/String;"), out);
    if (!has)
        has = java_from_text(e,
                             java_ask(e, i, "getStringExtra",
                                      "(Ljava/lang/String;)Ljava/lang/String;",
                                      java_text(e, S("android.intent.extra.TEXT"))),
                             out);
    if (!has)
        has = java_from_text(e,
                             java_ask(e, i, "getStringExtra",
                                      "(Ljava/lang/String;)Ljava/lang/String;",
                                      java_text(e, S("query"))),
                             out);
    (*e)->PopLocalFrame(e, NULL);
    return has && out->n > 0;
}

/**
 * Drop the field of an activity that is no longer there.
 * @param e (JNIEnv*)
 * @return (void)
 */
static void drop_field(JNIEnv* e) {
    set_clock(false);
    if (g.field)
        (*e)->DeleteGlobalRef(e, g.field);
    g.field = NULL;
}

#define PICK_OPEN 0
#define PICK_SAVE 1
#define PICK_TREE 2
#define PICK_REQ 71
#define PICK_MAX 32
#define RESULT_OK (-1)
#define GRANT_READ 1
#define GRANT_WRITE 2
#define GRANT_KEEP 64

static const u8 PICK_DEX[] = {
    0x64, 0x65, 0x78, 0x0a, 0x30, 0x33, 0x35, 0x00, 0x82, 0x51, 0xde, 0x28, 0x35, 0x18, 0x96, 0x10,
    0x49, 0x5e, 0x9f, 0x58, 0xcf, 0x70, 0x32, 0x70, 0xac, 0x1a, 0x62, 0x9c, 0x07, 0xe7, 0xaf, 0x41,
    0x78, 0x02, 0x00, 0x00, 0x70, 0x00, 0x00, 0x00, 0x78, 0x56, 0x34, 0x12, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xf0, 0x01, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x70, 0x00, 0x00, 0x00,
    0x05, 0x00, 0x00, 0x00, 0x9c, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0xb0, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xe8, 0x00, 0x00, 0x00, 0x70, 0x01, 0x00, 0x00, 0x08, 0x01, 0x00, 0x00,
    0x08, 0x01, 0x00, 0x00, 0x10, 0x01, 0x00, 0x00, 0x13, 0x01, 0x00, 0x00, 0x2b, 0x01, 0x00, 0x00,
    0x45, 0x01, 0x00, 0x00, 0x6e, 0x01, 0x00, 0x00, 0x79, 0x01, 0x00, 0x00, 0x7c, 0x01, 0x00, 0x00,
    0x82, 0x01, 0x00, 0x00, 0x86, 0x01, 0x00, 0x00, 0x8c, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0xa0, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x09, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x01, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xdc, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x3c, 0x69, 0x6e, 0x69, 0x74, 0x3e, 0x00,
    0x01, 0x49, 0x00, 0x16, 0x4c, 0x61, 0x6e, 0x64, 0x72, 0x6f, 0x69, 0x64, 0x2f, 0x61, 0x70, 0x70,
    0x2f, 0x46, 0x72, 0x61, 0x67, 0x6d, 0x65, 0x6e, 0x74, 0x3b, 0x00, 0x18, 0x4c, 0x61, 0x6e, 0x64,
    0x72, 0x6f, 0x69, 0x64, 0x2f, 0x63, 0x6f, 0x6e, 0x74, 0x65, 0x6e, 0x74, 0x2f, 0x49, 0x6e, 0x74,
    0x65, 0x6e, 0x74, 0x3b, 0x00, 0x27, 0x4c, 0x69, 0x6f, 0x2f, 0x67, 0x69, 0x74, 0x68, 0x75, 0x62,
    0x2f, 0x6a, 0x61, 0x79, 0x77, 0x79, 0x61, 0x77, 0x68, 0x61, 0x72, 0x65, 0x2f, 0x67, 0x69, 0x67,
    0x61, 0x62, 0x72, 0x6f, 0x77, 0x73, 0x65, 0x2f, 0x50, 0x69, 0x63, 0x6b, 0x3b, 0x00, 0x09, 0x50,
    0x69, 0x63, 0x6b, 0x2e, 0x6a, 0x61, 0x76, 0x61, 0x00, 0x01, 0x56, 0x00, 0x04, 0x56, 0x49, 0x49,
    0x4c, 0x00, 0x02, 0x56, 0x4c, 0x00, 0x04, 0x64, 0x6f, 0x6e, 0x65, 0x00, 0x10, 0x6f, 0x6e, 0x41,
    0x63, 0x74, 0x69, 0x76, 0x69, 0x74, 0x79, 0x52, 0x65, 0x73, 0x75, 0x6c, 0x74, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x70, 0x10, 0x00, 0x00,
    0x00, 0x00, 0x0e, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x71, 0x30, 0x02, 0x00, 0x21, 0x03, 0x0e, 0x00, 0x00, 0x00, 0x02, 0x01,
    0x01, 0x81, 0x80, 0x04, 0xac, 0x03, 0x01, 0x89, 0x02, 0x00, 0x03, 0x01, 0xc4, 0x03, 0x00, 0x00,
    0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x70, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x05, 0x00, 0x00, 0x00, 0x9c, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0xb0, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x00, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xe8, 0x00, 0x00, 0x00, 0x02, 0x20, 0x00, 0x00,
    0x0b, 0x00, 0x00, 0x00, 0x08, 0x01, 0x00, 0x00, 0x01, 0x10, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0xa0, 0x01, 0x00, 0x00, 0x01, 0x20, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0xac, 0x01, 0x00, 0x00,
    0x00, 0x20, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xdc, 0x01, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xf0, 0x01, 0x00, 0x00};

typedef struct PickAsk {
    int kind;
    bool multiple;
    Str accept;
    const char* name;
    bool started;
} PickAsk;

static struct {
    atomic_bool ready;
    bool waiting;
    int kind, n;
    char* paths[PICK_MAX];
    char save_path[1024];
    char save_name[256];
    char* save_uri;
    jobject cls, frag;
    u32 seq;
} pick;

typedef struct SaveCopy {
    char* path;
    char* uri;
} SaveCopy;

static void pick_done(JNIEnv* e, jclass k, jint req, jint result, jobject data);

/**
 * Forget the paths of the last choice.
 * @return (void)
 */
static void pick_clear(void) {
    for (int i = 0; i < pick.n; i++)
        free(pick.paths[i]);
    pick.n = 0;
}

/**
 * Copy bytes from one descriptor to another.
 * @param from (int)
 * @param to (int)
 * @return (bool)
 */
static bool copy_fd(int from, int to) {
    char buf[8192];
    for (;;) {
        const ssize_t n = read(from, buf, sizeof buf);
        if (n < 0)
            return false;
        if (!n)
            return true;
        if (!os_write(to, buf, (size_t)n))
            return false;
    }
}

/**
 * Copy from a stream of Java into a descriptor.
 * @param e (JNIEnv*)
 * @param in (jobject)
 * @param to (int)
 * @return (bool)
 */
static bool copy_in(JNIEnv* e, jobject in, int to) {
    jbyteArray buf = (*e)->NewByteArray(e, 8192);
    jmethodID read = buf ? method(e, in, "read", "([B)I") : NULL;
    jbyte tmp[8192];
    if (!read)
        return false;
    for (;;) {
        const jint n = (*e)->CallIntMethod(e, in, read, buf);
        if (java_threw(e))
            return false;
        if (n < 0)
            return true;
        if (!n)
            continue;
        (*e)->GetByteArrayRegion(e, buf, 0, n, tmp);
        if (java_threw(e) || !os_write(to, tmp, (size_t)n))
            return false;
    }
}

/**
 * Copy from a descriptor into a stream of Java.
 * @param e (JNIEnv*)
 * @param from (int)
 * @param out (jobject)
 * @return (bool)
 */
static bool copy_out(JNIEnv* e, int from, jobject out) {
    jbyteArray buf = (*e)->NewByteArray(e, 8192);
    jbyte tmp[8192];
    if (!buf)
        return false;
    for (;;) {
        const ptrdiff_t n = os_read(from, tmp, sizeof tmp);
        if (n < 0)
            return false;
        if (!n)
            return java_tell(e, out, "flush", "()V");
        (*e)->SetByteArrayRegion(e, buf, 0, (jsize)n, tmp);
        if (java_threw(e) || !java_tell(e, out, "write", "([BII)V", buf, 0, (jint)n))
            return false;
    }
}

/**
 * Make a name that can be a file in a folder of ours.
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void safe_name(Str in, Buf* out) {
    if (!in.n || str_eq(in, S(".")) || str_eq(in, S("..")))
        in = S("file");
    for (size_t i = 0; i < in.n; i++)
        buf_putc(out, in.p[i] == '/' || in.p[i] == '\\' ? '_' : in.p[i]);
}

/**
 * Return a type of the system for an ending, or an empty string.
 * @param e (JNIEnv*)
 * @param ext (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool mime_of_ext(JNIEnv* e, Str ext, Buf* out) {
    Buf low = {0};
    for (size_t i = 0; i < ext.n; i++)
        buf_putc(&low, (char)ch_lower((u8)ext.p[i]));
    jobject map   = java_ask_class(e, "android/webkit/MimeTypeMap", "getSingleton",
                                   "()Landroid/webkit/MimeTypeMap;");
    const bool ok = java_from_text(e,
                                   java_ask(e, map, "getMimeTypeFromExtension",
                                            "(Ljava/lang/String;)Ljava/lang/String;",
                                            java_text(e, buf_str(&low))),
                                   out);
    buf_free(&low);
    return ok && out->n;
}

/**
 * Return the type of a file from its name.
 * @param e (JNIEnv*)
 * @param name (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void mime_of_name(JNIEnv* e, Str name, Buf* out) {
    ptrdiff_t dot = -1;
    for (size_t i = name.n; i-- > 0 && name.p[i] != '/';)
        if (name.p[i] == '.') {
            dot = (ptrdiff_t)i;
            break;
        }
    if (dot < 0 || !mime_of_ext(e, str_sub(name, (size_t)dot + 1, name.n), out))
        buf_puts(out, S("*/*"));
}

/**
 * Read a text column of the current row.
 * @param e (JNIEnv*)
 * @param cursor (jobject)
 * @param column (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool cursor_text(JNIEnv* e, jobject cursor, const char* column, Buf* out) {
    const jint at = java_ask_int(e, cursor, "getColumnIndex", "(Ljava/lang/String;)I",
                                 java_text(e, str_c(column)));
    return at >= 0 &&
           java_from_text(e, java_ask(e, cursor, "getString", "(I)Ljava/lang/String;", at), out);
}

/**
 * Copy a document into a file of ours.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param uri (jobject)
 * @param path (const char*)
 * @return (bool)
 */
static bool copy_uri(JNIEnv* e, jobject activity, jobject uri, const char* path) {
    jobject resolver =
        java_ask(e, activity, "getContentResolver", "()Landroid/content/ContentResolver;");
    jobject pfd = java_ask(e, resolver, "openFileDescriptor",
                           "(Landroid/net/Uri;Ljava/lang/String;)Landroid/os/ParcelFileDescriptor;",
                           uri, java_text(e, S("r")));
    jobject in  = NULL;
    const int from = pfd ? java_ask_int(e, pfd, "detachFd", "()I") : -1;
    const int to   = os_open(path, OS_WRITE | OS_CREATE | OS_EMPTY);
    bool ok        = false;
    if (to >= 0 && from >= 0)
        ok = copy_fd(from, to);
    else if (to >= 0) {
        in = java_ask(e, resolver, "openInputStream", "(Landroid/net/Uri;)Ljava/io/InputStream;",
                      uri);
        ok = in && copy_in(e, in, to);
    }
    if (from >= 0)
        close(from);
    if (to >= 0)
        os_close(to);
    if (in)
        java_tell(e, in, "close", "()V");
    if (pfd && from < 0)
        java_tell(e, pfd, "close", "()V");
    return ok;
}

/**
 * Copy a file of ours into a document.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param uri (jobject)
 * @param path (const char*)
 * @return (bool)
 */
static bool copy_to_uri(JNIEnv* e, jobject activity, jobject uri, const char* path) {
    jobject resolver =
        java_ask(e, activity, "getContentResolver", "()Landroid/content/ContentResolver;");
    jobject pfd = java_ask(e, resolver, "openFileDescriptor",
                           "(Landroid/net/Uri;Ljava/lang/String;)Landroid/os/ParcelFileDescriptor;",
                           uri, java_text(e, S("w")));
    jobject out = NULL;
    const int to   = pfd ? java_ask_int(e, pfd, "detachFd", "()I") : -1;
    const int from = os_open(path, OS_READ);
    bool ok        = false;
    if (from >= 0 && to >= 0)
        ok = copy_fd(from, to);
    else if (from >= 0) {
        out = java_ask(e, resolver, "openOutputStream", "(Landroid/net/Uri;)Ljava/io/OutputStream;",
                       uri);
        ok  = out && copy_out(e, from, out);
    }
    if (from >= 0)
        os_close(from);
    if (to >= 0)
        close(to);
    if (out)
        java_tell(e, out, "close", "()V");
    if (pfd && to < 0)
        java_tell(e, pfd, "close", "()V");
    return ok;
}

/**
 * Append the name that a document has.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param uri (jobject)
 * @param out (Buf*)
 * @return (void)
 */
static void uri_name(JNIEnv* e, jobject activity, jobject uri, Buf* out) {
    jobject resolver =
        java_ask(e, activity, "getContentResolver", "()Landroid/content/ContentResolver;");
    jobject cursor = java_ask(
        e, resolver, "query",
        "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/"
        "String;)Landroid/database/Cursor;",
        uri, NULL, NULL, NULL, NULL);
    if (cursor && java_ask_int(e, cursor, "moveToFirst", "()Z"))
        cursor_text(e, cursor, "_display_name", out);
    if (cursor)
        java_tell(e, cursor, "close", "()V");
    if (!out->n)
        buf_puts(out, S("file"));
}

/**
 * Copy one chosen document into a folder of ours.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param uri (jobject)
 * @param dir (const char*)
 * @return (bool)
 */
static bool keep_uri(JNIEnv* e, jobject activity, jobject uri, const char* dir) {
    Buf name = {0}, raw = {0}, path = {0};
    bool ok = false;
    if (pick.n >= PICK_MAX)
        return false;
    uri_name(e, activity, uri, &raw);
    safe_name(buf_str(&raw), &name);
    buf_printf(&path, "%s/%d", dir, pick.n);
    buf_putc(&path, 0);
    os_make_dirs(path.p);
    path.n--;
    buf_printf(&path, "/" STR_FMT, STR_ARG(buf_str(&name)));
    buf_putc(&path, 0);
    ok = copy_uri(e, activity, uri, path.p);
    if (ok)
        pick.paths[pick.n++] = str_dupz(str_c(path.p));
    buf_free(&name);
    buf_free(&raw);
    buf_free(&path);
    return ok;
}

/**
 * Copy a tree of documents into a folder of ours.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param tree (jobject)
 * @param doc (jstring)
 * @param dir (const char*)
 * @return (bool)
 */
static bool copy_tree(JNIEnv* e, jobject activity, jobject tree, jstring doc, const char* dir) {
    jobject resolver =
        java_ask(e, activity, "getContentResolver", "()Landroid/content/ContentResolver;");
    jobject kids =
        java_ask_class(e, "android/provider/DocumentsContract", "buildChildDocumentsUriUsingTree",
                       "(Landroid/net/Uri;Ljava/lang/String;)Landroid/net/Uri;", tree, doc);
    jobject cursor = java_ask(
        e, resolver, "query",
        "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/"
        "String;)Landroid/database/Cursor;",
        kids, NULL, NULL, NULL, NULL);
    bool ok = os_make_dirs(dir);
    while (ok && cursor && java_ask_int(e, cursor, "moveToNext", "()Z") &&
           (*e)->PushLocalFrame(e, LOCALS) == 0) {
        Buf id = {0}, name = {0}, mime = {0}, raw = {0}, path = {0};
        cursor_text(e, cursor, "document_id", &id);
        cursor_text(e, cursor, "_display_name", &raw);
        cursor_text(e, cursor, "mime_type", &mime);
        safe_name(buf_str(&raw), &name);
        buf_printf(&path, "%s/" STR_FMT, dir, STR_ARG(buf_str(&name)));
        buf_putc(&path, 0);
        if (str_eq(buf_str(&mime), S("vnd.android.document/directory")))
            ok = copy_tree(e, activity, tree, java_text(e, buf_str(&id)), path.p);
        else {
            jobject uri =
                java_ask_class(e, "android/provider/DocumentsContract", "buildDocumentUriUsingTree",
                               "(Landroid/net/Uri;Ljava/lang/String;)Landroid/net/Uri;", tree,
                               java_text(e, buf_str(&id)));
            ok = uri && copy_uri(e, activity, uri, path.p);
        }
        buf_free(&id);
        buf_free(&name);
        buf_free(&mime);
        buf_free(&raw);
        buf_free(&path);
        (*e)->PopLocalFrame(e, NULL);
    }
    if (cursor)
        java_tell(e, cursor, "close", "()V");
    return ok;
}

/**
 * Load the fragment that hears the answer of a panel, once.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (bool)
 */
static bool load_pick(JNIEnv* e, jobject activity) {
    if (pick.frag)
        return true;
    jobject buf    = (*e)->NewDirectByteBuffer(e, (void*)PICK_DEX, (jlong)sizeof PICK_DEX);
    jobject parent = java_ask(e, activity, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = buf && parent
                         ? java_make(e, "dalvik/system/InMemoryDexClassLoader",
                                     "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V", buf, parent)
                         : NULL;
    jclass cls = loader ? java_ask(e, loader, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;",
                                   java_text(e, S("io.github.jaywyawhare.gigabrowse.Pick")))
                        : NULL;
    JNINativeMethod native = {"done", "(IILandroid/content/Intent;)V", (void*)pick_done};
    jobject frag           = NULL;
    jobject fm = NULL, have = NULL, tx = NULL;
    if (!cls)
        return false;
    if ((*e)->RegisterNatives(e, cls, &native, 1) || java_threw(e))
        return false;
    fm   = java_ask(e, activity, "getFragmentManager", "()Landroid/app/FragmentManager;");
    have = java_ask(e, fm, "findFragmentByTag", "(Ljava/lang/String;)Landroid/app/Fragment;",
                    java_text(e, S("pick")));
    if (have)
        frag = have;
    else {
        jmethodID init = (*e)->GetMethodID(e, cls, "<init>", "()V");
        frag           = init && !java_threw(e) ? (*e)->NewObject(e, cls, init) : NULL;
        tx             = java_ask(e, fm, "beginTransaction", "()Landroid/app/FragmentTransaction;");
        java_ask(e, tx, "add",
                 "(Landroid/app/Fragment;Ljava/lang/String;)Landroid/app/FragmentTransaction;",
                 frag, java_text(e, S("pick")));
        if (!java_tell(e, tx, "commitNow", "()V"))
            return false;
    }
    if (!frag)
        return false;
    pick.cls  = (*e)->NewGlobalRef(e, cls);
    pick.frag = (*e)->NewGlobalRef(e, frag);
    return pick.cls && pick.frag;
}

/**
 * Put the types that a page asks for into an intent.
 * @param e (JNIEnv*)
 * @param i (jobject)
 * @param accept (Str)
 * @return (void)
 */
static void put_accept(JNIEnv* e, jobject i, Str accept) {
    enum { MOST = 32 };

    Str types[MOST];
    int n            = 0;
    Str left         = accept;
    jobjectArray arr = NULL;
    jclass sk        = (*e)->FindClass(e, "java/lang/String");
    while (left.n && n < MOST) {
        const ptrdiff_t comma = str_find_ch(left, ',');
        Str type              = str_trim(comma < 0 ? left : str_sub(left, 0, (size_t)comma));
        left                  = comma < 0 ? S("") : str_sub(left, (size_t)comma + 1, left.n);
        if (type.n)
            types[n++] = type;
    }
    if (n == 1 && str_find_ch(types[0], '/') >= 0) {
        java_ask(e, i, "setType", "(Ljava/lang/String;)Landroid/content/Intent;",
                 java_text(e, types[0]));
        return;
    }
    java_ask(e, i, "setType", "(Ljava/lang/String;)Landroid/content/Intent;",
             java_text(e, S("*/*")));
    if (!n || !sk)
        return;
    arr = (*e)->NewObjectArray(e, n, sk, NULL);
    for (int k = 0; k < n && arr; k++) {
        Buf mime = {0};
        if (str_find_ch(types[k], '/') >= 0)
            buf_puts(&mime, types[k]);
        else if (types[k].p[0] == '.')
            mime_of_ext(e, str_sub(types[k], 1, types[k].n), &mime);
        (*e)->SetObjectArrayElement(e, arr, k, java_text(e, mime.n ? buf_str(&mime) : S("*/*")));
        buf_free(&mime);
    }
    if (arr)
        java_ask(e, i, "putExtra",
                 "(Ljava/lang/String;[Ljava/lang/String;)Landroid/content/Intent;",
                 java_text(e, S("android.intent.extra.MIME_TYPES")), arr);
}

/**
 * Job: show the panel of the system for a file, a folder or a new file.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a PickAsk
 * @return (void)
 */
static void do_pick(JNIEnv* e, jobject activity, void* ud) {
    PickAsk* a = ud;
    jobject i  = NULL;
    if (!load_pick(e, activity))
        return;
    if (a->kind == PICK_TREE)
        i = intent(e, "android.intent.action.OPEN_DOCUMENT_TREE");
    else if (a->kind == PICK_SAVE) {
        Buf mime = {0};
        i        = intent(e, "android.intent.action.CREATE_DOCUMENT");
        mime_of_name(e, str_c(a->name), &mime);
        java_ask(e, i, "setType", "(Ljava/lang/String;)Landroid/content/Intent;",
                 java_text(e, buf_str(&mime)));
        put_extra(e, i, "android.intent.extra.TITLE", str_c(a->name ? a->name : "file"));
        buf_free(&mime);
        java_ask(e, i, "addFlags", "(I)Landroid/content/Intent;",
                 GRANT_READ | GRANT_WRITE | GRANT_KEEP);
    } else {
        i = intent(e, "android.intent.action.OPEN_DOCUMENT");
        put_accept(e, i, a->accept);
        if (a->multiple)
            java_ask(e, i, "putExtra", "(Ljava/lang/String;Z)Landroid/content/Intent;",
                     java_text(e, S("android.intent.extra.ALLOW_MULTIPLE")), JNI_TRUE);
        java_ask(e, i, "addFlags", "(I)Landroid/content/Intent;", GRANT_READ);
    }
    if (a->kind == PICK_TREE)
        java_ask(e, i, "addFlags", "(I)Landroid/content/Intent;", GRANT_READ | GRANT_KEEP);
    if (a->kind != PICK_TREE)
        java_ask(e, i, "addCategory", "(Ljava/lang/String;)Landroid/content/Intent;",
                 java_text(e, S("android.intent.category.OPENABLE")));
    if (i && java_tell(e, pick.frag, "startActivityForResult", "(Landroid/content/Intent;I)V", i,
                       PICK_REQ)) {
        pick.waiting = true;
        a->started   = true;
    }
}

/**
 * Take the answer of a panel: copy what was chosen, or keep the place to save.
 * @param e (JNIEnv*)
 * @param k (jclass)
 * @param req (jint)
 * @param result (jint)
 * @param data (jobject)
 * @return (void)
 */
static void pick_done(JNIEnv* e, jclass k, jint req, jint result, jobject data) {
    Buf dir      = {0};
    pick.waiting = false;
    pick_clear();
    if (req != PICK_REQ || result != RESULT_OK || !data || !g.a ||
        (*e)->PushLocalFrame(e, LOCALS) != 0) {
        atomic_store(&pick.ready, true);
        return;
    }
    jobject uri = java_ask(e, data, "getData", "()Landroid/net/Uri;");
    if (pick.kind == PICK_SAVE) {
        Buf text = {0};
        free(pick.save_uri);
        pick.save_uri = NULL;
        if (uri && text_of(e, uri, &text) && text.n) {
            jobject resolver = java_ask(e, g.a->clazz, "getContentResolver",
                                        "()Landroid/content/ContentResolver;");
            jint flags = java_ask_int(e, data, "getFlags", "()I") & (GRANT_READ | GRANT_WRITE);
            if (!flags)
                flags = GRANT_READ | GRANT_WRITE;
            java_tell(e, resolver, "takePersistableUriPermission", "(Landroid/net/Uri;I)V", uri,
                      flags);
            pick.save_uri = str_dupz(buf_str(&text));
            buf_printf(&dir, "%s/save-%u", os_folder(OS_CACHE), ++pick.seq);
            buf_putc(&dir, 0);
            os_make_dirs(dir.p);
            snprintf(pick.save_path, sizeof pick.save_path, "%s/%s", dir.p, pick.save_name);
        }
        buf_free(&text);
        buf_free(&dir);
        (*e)->PopLocalFrame(e, NULL);
        atomic_store(&pick.ready, true);
        return;
    }
    if (!os_temp_dir("pick", &dir)) {
        (*e)->PopLocalFrame(e, NULL);
        atomic_store(&pick.ready, true);
        return;
    }
    dir.n--;
    if (pick.kind == PICK_TREE) {
        jstring id = java_ask_class(e, "android/provider/DocumentsContract", "getTreeDocumentId",
                                    "(Landroid/net/Uri;)Ljava/lang/String;", uri);
        if (uri && id && copy_tree(e, g.a->clazz, uri, id, dir.p))
            pick.paths[pick.n++] = str_dupz(buf_str(&dir));
    } else {
        jobject clip    = java_ask(e, data, "getClipData", "()Landroid/content/ClipData;");
        const jint many = clip ? java_ask_int(e, clip, "getItemCount", "()I") : 0;
        if (many > 0) {
            for (jint i = 0; i < many && i < PICK_MAX; i++) {
                if ((*e)->PushLocalFrame(e, LOCALS) != 0)
                    break;
                jobject item =
                    java_ask(e, clip, "getItemAt", "(I)Landroid/content/ClipData$Item;", i);
                keep_uri(e, g.a->clazz, java_ask(e, item, "getUri", "()Landroid/net/Uri;"), dir.p);
                (*e)->PopLocalFrame(e, NULL);
            }
        } else if (uri)
            keep_uri(e, g.a->clazz, uri, dir.p);
    }
    buf_free(&dir);
    (*e)->PopLocalFrame(e, NULL);
    atomic_store(&pick.ready, true);
}

/**
 * Job: write the saved file into the document that was chosen.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a SaveCopy
 * @return (void)
 */
static void do_save_copy(JNIEnv* e, jobject activity, void* ud) {
    const SaveCopy* s = ud;
    jobject uri       = s->uri ? java_ask_class(e, "android/net/Uri", "parse",
                                                "(Ljava/lang/String;)Landroid/net/Uri;",
                                                java_text(e, str_c(s->uri)))
                               : NULL;
    if (uri)
        copy_to_uri(e, activity, uri, s->path);
}

/**
 * Wait until the file to save is there and no longer growing, then copy it.
 * @param arg (void*) a SaveCopy, freed here
 * @return (void*)
 */
static void* watch_save(void* arg) {
    SaveCopy* s = arg;
    OsStat was  = {0};
    int same    = 0;
    os_thread_name("save");
    for (int i = 0; i < 6000 && same < 5; i++) {
        OsStat st;
        char part[1100];
        os_sleep(100);
        snprintf(part, sizeof part, "%s.download", s->path);
        if (os_exists(part) || !os_stat(s->path, &st) || !st.file) {
            same = 0;
            continue;
        }
        same = st.size == was.size && st.mtime == was.mtime ? same + 1 : 0;
        was  = st;
    }
    if (same >= 5)
        java_ui(do_save_copy, s);
    free(s->path);
    free(s->uri);
    free(s);
    return NULL;
}

/**
 * Show the panel of the system for files, a folder or a new file.
 * @param kind (int) PICK_OPEN, PICK_SAVE or PICK_TREE
 * @param multiple (bool)
 * @param accept (Str)
 * @param name (const char*) of a new file
 * @return (bool) false when the panel cannot be shown
 */
bool java_pick_begin(int kind, bool multiple, Str accept, const char* name) {
    PickAsk a = {.kind = kind, .multiple = multiple, .accept = accept, .name = name};
    pick_clear();
    pick.kind    = kind;
    pick.waiting = false;
    atomic_store(&pick.ready, false);
    snprintf(pick.save_name, sizeof pick.save_name, "%s", name && *name ? name : "file");
    for (char* p = pick.save_name; *p; p++)
        if (*p == '/' || *p == '\\')
            *p = '_';
    if (!strcmp(pick.save_name, ".") || !strcmp(pick.save_name, ".."))
        snprintf(pick.save_name, sizeof pick.save_name, "file");
    pick.save_path[0] = 0;
    free(pick.save_uri);
    pick.save_uri = NULL;
    java_ui(do_pick, &a);
    return a.started;
}

/**
 * Tell whether the panel of the system has been answered.
 * @return (bool)
 */
bool java_pick_ready(void) { return atomic_load(&pick.ready); }

/**
 * Hand over the paths that were chosen.
 * @param each (void (*)(void*, Str))
 * @param ud (void*)
 * @return (int) how many
 */
int java_pick_take(void (*each)(void*, Str), void* ud) {
    const int n = pick.n;
    for (int i = 0; i < n; i++)
        each(ud, str_c(pick.paths[i]));
    pick_clear();
    return n;
}

/**
 * Give the path of a new file that will be copied to the document that was chosen.
 * @param path (Buf*)
 * @return (bool) false when none was chosen
 */
bool java_pick_save(Buf* path) {
    SaveCopy* s;
    if (!pick.save_path[0] || !pick.save_uri)
        return false;
    s             = xcalloc(1, sizeof *s);
    s->path       = str_dupz(str_c(pick.save_path));
    s->uri        = pick.save_uri;
    pick.save_uri = NULL;
    buf_puts(path, str_c(s->path));
    os_thread(watch_save, s, 0);
    return true;
}

/**
 * Find a document of MediaStore that already is this file.
 * @param e (JNIEnv*)
 * @param resolver (jobject)
 * @param collection (jobject)
 * @param path (const char*)
 * @return (jobject) or NULL
 */
static jobject media_uri_of(JNIEnv* e, jobject resolver, jobject collection, const char* path) {
    jobject cursor = java_ask(
        e, resolver, "query",
        "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/"
        "String;)Landroid/database/Cursor;",
        collection, NULL, java_text(e, S("_data=?")), one_text(e, str_c(path)), NULL);
    jobject uri = NULL;
    if (cursor && java_ask_int(e, cursor, "moveToFirst", "()Z")) {
        const jint at  = java_ask_int(e, cursor, "getColumnIndex", "(Ljava/lang/String;)I",
                                      java_text(e, S("_id")));
        jmethodID get  = at >= 0 ? method(e, cursor, "getLong", "(I)J") : NULL;
        const jlong id = get ? (*e)->CallLongMethod(e, cursor, get, at) : 0;
        if (get && !java_threw(e) && id)
            uri = java_ask_class(e, "android/content/ContentUris", "withAppendedId",
                                 "(Landroid/net/Uri;J)Landroid/net/Uri;", collection, id);
    }
    if (cursor)
        java_tell(e, cursor, "close", "()V");
    return uri;
}

/**
 * Put a file of ours into MediaStore so that another program can read it.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param resolver (jobject)
 * @param collection (jobject)
 * @param path (const char*)
 * @param name (Str)
 * @param mime (Str)
 * @return (jobject) or NULL
 */
static jobject media_keep(JNIEnv* e, jobject activity, jobject resolver, jobject collection,
                          const char* path, Str name, Str mime) {
    jobject values = java_make(e, "android/content/ContentValues", "()V");
    jobject pending =
        java_ask_class(e, "java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;", 1);
    jobject uri;
    java_tell(e, values, "put", "(Ljava/lang/String;Ljava/lang/String;)V",
              java_text(e, S("_display_name")), java_text(e, name));
    java_tell(e, values, "put", "(Ljava/lang/String;Ljava/lang/String;)V",
              java_text(e, S("mime_type")), java_text(e, mime));
    java_tell(e, values, "put", "(Ljava/lang/String;Ljava/lang/String;)V",
              java_text(e, S("relative_path")), java_text(e, S("Download/")));
    java_tell(e, values, "put", "(Ljava/lang/String;Ljava/lang/Integer;)V",
              java_text(e, S("is_pending")), pending);
    uri = java_ask(e, resolver, "insert",
                   "(Landroid/net/Uri;Landroid/content/ContentValues;)Landroid/net/Uri;",
                   collection, values);
    if (!uri || !copy_to_uri(e, activity, uri, path)) {
        if (uri)
            java_ask_int(e, resolver, "delete",
                         "(Landroid/net/Uri;Ljava/lang/String;[Ljava/lang/String;)I", uri, NULL,
                         NULL);
        return NULL;
    }
    values  = java_make(e, "android/content/ContentValues", "()V");
    pending = java_ask_class(e, "java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;", 0);
    java_tell(e, values, "put", "(Ljava/lang/String;Ljava/lang/Integer;)V",
              java_text(e, S("is_pending")), pending);
    java_ask_int(e, resolver, "update",
                 "(Landroid/net/Uri;Landroid/content/ContentValues;Ljava/lang/String;[Ljava/lang/"
                 "String;)I",
                 uri, values, NULL, NULL);
    return uri;
}

/**
 * Job: hand a file to another program as a document it can read.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a path
 * @return (void)
 */
static void do_open_file(JNIEnv* e, jobject activity, void* ud) {
    const char* path  = ud;
    const char* slash = strrchr(path, '/');
    const char* base  = slash ? slash + 1 : path;
    Buf mime          = {0};
    jobject collection =
        java_ask_class(e, "android/net/Uri", "parse", "(Ljava/lang/String;)Landroid/net/Uri;",
                       java_text(e, S("content://media/external/downloads")));
    jobject resolver =
        java_ask(e, activity, "getContentResolver", "()Landroid/content/ContentResolver;");
    jobject uri, clip, view, chooser;
    mime_of_name(e, str_c(base), &mime);
    uri = media_uri_of(e, resolver, collection, path);
    if (!uri)
        uri = media_keep(e, activity, resolver, collection, path, str_c(base), buf_str(&mime));
    if (uri) {
        clip =
            java_ask_class(e, "android/content/ClipData", "newRawUri",
                           "(Ljava/lang/CharSequence;Landroid/net/Uri;)Landroid/content/ClipData;",
                           java_text(e, str_c(base)), uri);
        view = intent(e, "android.intent.action.VIEW");
        java_ask(e, view, "setDataAndType",
                 "(Landroid/net/Uri;Ljava/lang/String;)Landroid/content/Intent;", uri,
                 java_text(e, buf_str(&mime)));
        java_ask(e, view, "addFlags", "(I)Landroid/content/Intent;", GRANT_READ);
        if (clip)
            java_tell(e, view, "setClipData", "(Landroid/content/ClipData;)V", clip);
        chooser = java_ask_class(
            e, "android/content/Intent", "createChooser",
            "(Landroid/content/Intent;Ljava/lang/CharSequence;)Landroid/content/Intent;", view,
            NULL);
        if (chooser) {
            java_ask(e, chooser, "addFlags", "(I)Landroid/content/Intent;", GRANT_READ);
            if (clip)
                java_tell(e, chooser, "setClipData", "(Landroid/content/ClipData;)V", clip);
        }
        java_tell(e, activity, "startActivity", "(Landroid/content/Intent;)V",
                  chooser ? chooser : view);
    }
    buf_free(&mime);
}

/**
 * Open a file in another program, by a document that it can read.
 * @param path (const char*)
 * @return (void)
 */
void java_open_file(const char* path) {
    if (path)
        java_ui(do_open_file, (void*)path);
}

/**
 * Job: have MediaStore look at a file, which else stays pending and unseen after its renaming.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) a path
 * @return (void)
 */
static void do_scan_file(JNIEnv* e, jobject activity, void* ud) {
    jclass k = (*e)->FindClass(e, "android/media/MediaScannerConnection");
    jmethodID m =
        k ? (*e)->GetStaticMethodID(
                e, k, "scanFile",
                "(Landroid/content/Context;[Ljava/lang/String;[Ljava/lang/String;Landroid/media/"
                "MediaScannerConnection$OnScanCompletedListener;)V")
          : NULL;
    jobject paths = m ? one_text(e, str_c(ud)) : NULL;
    if (java_threw(e) || !paths)
        return;
    (*e)->CallStaticVoidMethod(e, k, m, activity, paths, NULL, NULL);
    java_threw(e);
}

/**
 * Make a finished file of ours one that other programs see.
 * @param path (const char*)
 * @return (void)
 */
void java_scan_file(const char* path) { java_ui(do_scan_file, (void*)path); }

/**
 * Take calls for an activity from now on; an earlier one ends.
 * @param a (ANativeActivity*)
 * @param typed (SoftSink*)
 * @return (void)
 */
void java_start(ANativeActivity* a, SoftSink* typed) {
    if (g.a) {
        drop_field(g.a->env);
        ANativeActivity_finish(g.a);
    } else if (g.timer < 0) {
        ALooper* l = ALooper_forThread();
        g.timer    = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
        if (pipe2(g.jobs, O_NONBLOCK | O_CLOEXEC) || g.timer < 0)
            abort();
        ALooper_addFd(l, g.jobs[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_jobs, NULL);
        ALooper_addFd(l, g.timer, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_clock, NULL);
    }
    g.a     = a;
    g.typed = typed;
}

/**
 * Take no more calls for an activity that ends.
 * @param a (const ANativeActivity*)
 * @return (void)
 */
void java_end(const ANativeActivity* a) {
    JNIEnv* e = a->env;
    if (g.a != a)
        return;
    drop_field(e);
    if (pick.cls)
        (*e)->DeleteGlobalRef(e, pick.cls);
    if (pick.frag)
        (*e)->DeleteGlobalRef(e, pick.frag);
    pick.cls = pick.frag = NULL;
    free(pick.save_uri);
    pick.save_uri = NULL;
    if (pick.waiting)
        atomic_store(&pick.ready, true);
    pick.waiting = false;
    g.a          = NULL;
}

/**
 * Return the SDK of the phone.
 * @param e (JNIEnv*)
 * @return (jint)
 */
jint java_sdk(JNIEnv* e) {
    jclass k   = (*e)->FindClass(e, "android/os/Build$VERSION");
    jfieldID f = k ? (*e)->GetStaticFieldID(e, k, "SDK_INT", "I") : NULL;
    return f ? (*e)->GetStaticIntField(e, k, f) : 0;
}

/**
 * Hand the broadcasts of one action to a new Clicks object of our dex.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param action (const char*)
 * @param kept (jobject*) the object, held as long as the caller likes
 * @return (bool) false when it could not be made
 */
bool java_listen(JNIEnv* e, jobject activity, const char* action, jobject* kept) {
    jobject clicks = (*e)->NewObject(e, java_cls(e, "Clicks"),
                                     (*e)->GetMethodID(e, java_cls(e, "Clicks"), "<init>", "()V"));
    jobject filter = java_make(e, "android/content/IntentFilter", "(Ljava/lang/String;)V",
                               java_text(e, str_c(action)));
    if (!clicks || !filter)
        return false;
    if (java_sdk(e) >= SDK_TIRAMISU)
        java_ask(e, activity, "registerReceiver",
                 "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;I)"
                 "Landroid/content/Intent;",
                 clicks, filter, NOT_EXPORTED);
    else
        java_ask(e, activity, "registerReceiver",
                 "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)"
                 "Landroid/content/Intent;",
                 clicks, filter);
    *kept = (*e)->NewGlobalRef(e, clicks);
    return true;
}

/**
 * Return a JNI environment for this thread, attaching it when it is not the user interface.
 * @return (JNIEnv*) NULL when no activity is there
 */
JNIEnv* java_attach(void) {
    JNIEnv* e = NULL;
    if (!g.a)
        return NULL;
    if ((*g.a->vm)->GetEnv(g.a->vm, (void**)&e, JNI_VERSION_1_6) == JNI_OK)
        return e;
    return (*g.a->vm)->AttachCurrentThread(g.a->vm, &e, NULL) == 0 ? e : NULL;
}

/**
 * Leave the Java VM from a thread that java_attach joined.
 * @return (void)
 */
void java_detach(void) {
    JNIEnv* e = NULL;
    if (!g.a)
        return;
    if ((*g.a->vm)->GetEnv(g.a->vm, (void**)&e, JNI_VERSION_1_6) == JNI_OK)
        (*g.a->vm)->DetachCurrentThread(g.a->vm);
}
