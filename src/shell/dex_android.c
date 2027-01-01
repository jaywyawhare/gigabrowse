#include "dex_classes.h"
#include "java_android.h"
#include <pthread.h>
#include <stdint.h>

static struct {
    jobject loader, hook, session_loader;
    jclass talk, nodes, hook_cls, clicks, session;
} g_dex;

typedef struct Heard {
    char name[40];
    JavaHeard* fn;
} Heard;

static VEC(Heard) heard;
static pthread_mutex_t hear_lock = PTHREAD_MUTEX_INITIALIZER;

/**
 * Load the classes that receive calls from the system.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @return (bool)
 */
bool java_dex(JNIEnv* e, jobject activity) {
    if (g_dex.loader)
        return true;
    jbyteArray raw = (*e)->NewByteArray(e, (jsize)sizeof DEX);
    jobject buf, parent, loader;
    if (!raw)
        return false;
    (*e)->SetByteArrayRegion(e, raw, 0, (jsize)sizeof DEX, (const jbyte*)DEX);
    buf    = java_ask_class(e, "java/nio/ByteBuffer", "wrap", "([B)Ljava/nio/ByteBuffer;", raw);
    parent = java_ask(e, activity, "getClassLoader", "()Ljava/lang/ClassLoader;");
    loader = buf && parent
                 ? java_make(e, "dalvik/system/InMemoryDexClassLoader",
                             "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V", buf, parent)
                 : NULL;
    if (!loader)
        return false;
    g_dex.loader   = (*e)->NewGlobalRef(e, loader);
    g_dex.talk     = (jclass)(*e)->NewGlobalRef(e, java_ask(e, loader, "loadClass",
                                                            "(Ljava/lang/String;)Ljava/lang/Class;",
                                                            java_text(e, S("gb.Talk"))));
    g_dex.nodes    = (jclass)(*e)->NewGlobalRef(e, java_ask(e, loader, "loadClass",
                                                            "(Ljava/lang/String;)Ljava/lang/Class;",
                                                            java_text(e, S("gb.Nodes"))));
    g_dex.hook_cls = (jclass)(*e)->NewGlobalRef(e, java_ask(e, loader, "loadClass",
                                                            "(Ljava/lang/String;)Ljava/lang/Class;",
                                                            java_text(e, S("gb.Hook"))));
    g_dex.clicks   = (jclass)(*e)->NewGlobalRef(e, java_ask(e, loader, "loadClass",
                                                            "(Ljava/lang/String;)Ljava/lang/Class;",
                                                            java_text(e, S("gb.Clicks"))));
    if (!g_dex.talk || !g_dex.nodes || !g_dex.hook_cls || !g_dex.clicks || java_threw(e))
        return false;
    raw = (*e)->NewByteArray(e, (jsize)sizeof SESSION_DEX);
    if (raw) {
        (*e)->SetByteArrayRegion(e, raw, 0, (jsize)sizeof SESSION_DEX, (const jbyte*)SESSION_DEX);
        buf    = java_ask_class(e, "java/nio/ByteBuffer", "wrap", "([B)Ljava/nio/ByteBuffer;", raw);
        loader = buf && parent
                     ? java_make(e, "dalvik/system/InMemoryDexClassLoader",
                                 "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V", buf, parent)
                     : NULL;
        if (loader) {
            g_dex.session_loader = (*e)->NewGlobalRef(e, loader);
            g_dex.session        = (jclass)(*e)->NewGlobalRef(
                e, java_ask(e, loader, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;",
                            java_text(e, S("gb.Session"))));
        }
    }
    java_threw(e);
    return true;
}

/**
 * Return a class that java_dex loaded.
 * @param e (JNIEnv*)
 * @param name (const char*) Talk, Nodes, Hook, Clicks or Session
 * @return (jclass) NULL when it is not there
 */
jclass java_cls(JNIEnv* e, const char* name) {
    UNUSED(e);
    return !strcmp(name, "Talk")      ? g_dex.talk
           : !strcmp(name, "Nodes")   ? g_dex.nodes
           : !strcmp(name, "Hook")    ? g_dex.hook_cls
           : !strcmp(name, "Clicks")  ? g_dex.clicks
           : !strcmp(name, "Session") ? g_dex.session
                                      : NULL;
}

/**
 * Answer the methods that every Java object has: the system keeps listeners in tables, and a null
 * from hashCode or equals is an exception there.
 * @param e (JNIEnv*)
 * @param name (Str)
 * @param proxy (jobject)
 * @param args (jobjectArray)
 * @return (jobject) NULL when the method is not one of them
 */
static jobject of_object(JNIEnv* e, Str name, jobject proxy, jobjectArray args) {
    if (str_eq(name, S("hashCode")))
        return java_ask_class(e, "java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;", 1);
    if (str_eq(name, S("equals")) && args)
        return java_ask_class(
            e, "java/lang/Boolean", "valueOf", "(Z)Ljava/lang/Boolean;",
            (*e)->IsSameObject(e, proxy, (*e)->GetObjectArrayElement(e, args, 0)));
    return str_eq(name, S("toString")) ? java_text(e, S("gb.Hook")) : NULL;
}

/**
 * InvocationHandler: pass a call of an interface to the C function that listens for it.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param proxy (jobject)
 * @param method (jobject)
 * @param args (jobjectArray)
 * @return (jobject)
 */
static jobject on_invoke(JNIEnv* e, jobject self, jobject proxy, jobject method,
                         jobjectArray args) {
    Buf name      = {0};
    JavaHeard* fn = NULL;
    UNUSED(self);
    java_from_text(e, java_ask(e, method, "getName", "()Ljava/lang/String;"), &name);
    pthread_mutex_lock(&hear_lock);
    for (size_t i = 0; i < heard.n; i++)
        if (str_eq(buf_str(&name), str_c(heard.p[i].name)))
            fn = heard.p[i].fn;
    pthread_mutex_unlock(&hear_lock);
    jobject out = of_object(e, buf_str(&name), proxy, args);
    buf_free(&name);
    if (fn)
        fn(e, args);
    return out;
}

/**
 * Listen for a method of an interface that java_proxy made.
 * @param method (const char*)
 * @param fn (JavaHeard*)
 * @return (void)
 */
void java_hear(const char* method, JavaHeard* fn) {
    pthread_mutex_lock(&hear_lock);
    for (size_t i = 0; i < heard.n; i++)
        if (!strcmp(heard.p[i].name, method)) {
            heard.p[i].fn = fn;
            pthread_mutex_unlock(&hear_lock);
            return;
        }
    vec_push(&heard, (Heard){.fn = fn});
    snprintf(vec_last(&heard).name, sizeof vec_last(&heard).name, "%s", method);
    pthread_mutex_unlock(&hear_lock);
}

/**
 * Make the object that implements InvocationHandler, once.
 * @param e (JNIEnv*)
 * @return (jobject) global; NULL when the classes are not loaded
 */
static jobject hook_of(JNIEnv* e) {
    JNINativeMethod n = {"invoke",
                         "(Ljava/lang/Object;Ljava/lang/reflect/Method;[Ljava/lang/Object;)"
                         "Ljava/lang/Object;",
                         (void*)on_invoke};
    jobject made;
    if (g_dex.hook)
        return g_dex.hook;
    if (!g_dex.hook_cls || (*e)->RegisterNatives(e, g_dex.hook_cls, &n, 1))
        return NULL;
    made =
        (*e)->NewObject(e, g_dex.hook_cls, (*e)->GetMethodID(e, g_dex.hook_cls, "<init>", "()V"));
    if (!made || java_threw(e))
        return NULL;
    g_dex.hook = (*e)->NewGlobalRef(e, made);
    return g_dex.hook;
}

/**
 * Make an object that implements an interface by calling java_hear.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param iface (const char*) with slashes
 * @return (jobject) or NULL
 */
jobject java_proxy(JNIEnv* e, jobject activity, const char* iface) {
    jobject hook = hook_of(e), loader, cls;
    jclass face;
    jobjectArray all;
    if (!hook || !java_dex(e, activity))
        return NULL;
    loader = g_dex.loader;
    {
        char dotted[120];
        snprintf(dotted, sizeof dotted, "%s", iface);
        for (char* p = dotted; *p; p++)
            if (*p == '/')
                *p = '.';
        cls = java_ask(e, loader, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;",
                       java_text(e, str_c(dotted)));
    }
    face = (*e)->FindClass(e, "java/lang/Class");
    all  = face ? (*e)->NewObjectArray(e, 1, face, cls) : NULL;
    return all ? java_ask_class(e, "java/lang/reflect/Proxy", "newProxyInstance",
                                "(Ljava/lang/ClassLoader;[Ljava/lang/Class;"
                                "Ljava/lang/reflect/InvocationHandler;)Ljava/lang/Object;",
                                loader, all, hook)
               : NULL;
}
