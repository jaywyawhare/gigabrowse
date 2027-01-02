#include "access.h"
#include "java_android.h"
#include "linux_app.h"
#include "mirror.h"
#include "webax.h"
#include <pthread.h>

enum {
    HOST_ID      = -1,
    ACT_FOCUS    = 1,
    ACT_CLICK    = 16,
    ACT_AX_FOCUS = 64,
    ACT_AX_CLEAR = 128,
    TYPE_CHANGED = 2048,
    FOCUS_AX     = 2,
    ID_CONTENT   = 0x01020002,
    AX_LOCALS    = 512
};

typedef struct AxNode {
    int id, parent;
    HitId h;
    const Node* node;
    u8 role;
    bool web, can, on;
    Rect r;
    char name[160];
} AxNode;

static struct {
    pthread_mutex_t lock;
    VEC(AxNode) nodes;
    VEC(AxNode) fresh;
    VEC(int) acts;
    WebAx web;
    bool ready, dirty, reader, pumping;
    jobject of, host, talk, provider;
    f32 dpr;
    int left, top, ax_focus;
} g_ax = {.lock = PTHREAD_MUTEX_INITIALIZER, .dpr = 1};

PWin* android_shown(void);
void android_view(f32* dpr, int* left, int* top);

/**
 * Return the items of the page, collected again when it has changed.
 * @param w (Win*)
 * @return (const WebAx*)
 */
static const WebAx* page_items(Win* w) {
    static const WebAx none;
    Page* pg    = win_tab(w) ? win_tab(w)->page : NULL;
    Document* d = pg ? page_document(pg) : NULL;
    if (!d || app.in_page)
        return &none;
    webax_free(&g_ax.web);
    app.in_page++;
    webax_collect(pg, &g_ax.web);
    app.in_page--;
    UNUSED(d);
    return &g_ax.web;
}

/**
 * Add a node of the snapshot.
 * @param n (AxNode)
 * @return (int) its id
 */
static int add_node(AxNode n) {
    n.id = (int)g_ax.fresh.n + 1;
    vec_push(&g_ax.fresh, n);
    return n.id;
}

/**
 * Add the children of a chrome object.
 * @param w (Win*)
 * @param h (HitId)
 * @param parent (int)
 * @return (void)
 */
static void add_chrome(Win* w, HitId h, int parent) {
    HitIds kids = {0};
    ax_kids(w, h, &kids);
    for (size_t i = 0; i < kids.n; i++) {
        Buf name = {0};
        AxNode n = {.parent = parent, .h = kids.p[i], .can = ax_can_focus(kids.p[i])};
        ax_name(w, kids.p[i], &name);
        snprintf(n.name, sizeof n.name, STR_FMT, STR_ARG(buf_str(&name)));
        n.r  = mirror_rect(w, ax_rect(w, kids.p[i]));
        n.on = ax_has_focus(w, kids.p[i]);
        buf_free(&name);
        n.id = add_node(n);
        if (kids.p[i].kind == H_PAGE) {
            const WebAx* web = page_items(w);
            for (size_t k = 0; k < web->n; k++) {
                AxNode c = {.parent = n.id,
                            .web    = true,
                            .node   = web->p[k].node,
                            .role   = web->p[k].role,
                            .can    = webax_can_focus(&web->p[k]),
                            .on     = web->p[k].focused,
                            .r      = webax_rect(w, &web->p[k])};
                snprintf(c.name, sizeof c.name, "%s",
                         web->p[k].role == WAX_TEXT ? web->p[k].value : web->p[k].label);
                add_node(c);
            }
        } else if (!kids.p[i].kind || kids.p[i].kind == H_GROUP)
            add_chrome(w, kids.p[i], n.id);
    }
    vec_free(&kids);
}

/**
 * Build the snapshot of the window that shows. The lock is taken only to put it in place:
 * collecting a page asks its renderer, and what the renderer asks for meanwhile may need the thread
 * that reads.
 * @return (void)
 */
static void snap(void) {
    PWin* p      = android_shown();
    g_ax.fresh.n = 0;
    if (p && p->w) {
        AxNode root = {.parent = 0, .r = {0, 0, p->w->w, p->w->h}};
        snprintf(root.name, sizeof root.name, "%s", APP_NAME);
        add_node(root);
        add_chrome(p->w, (HitId){0}, 1);
    }
    pthread_mutex_lock(&g_ax.lock);
    const size_t n = g_ax.fresh.n;
    g_ax.nodes.n   = 0;
    for (size_t i = 0; i < n; i++)
        vec_push(&g_ax.nodes, g_ax.fresh.p[i]);
    android_view(&g_ax.dpr, &g_ax.left, &g_ax.top);
    g_ax.dirty = false;
    pthread_mutex_unlock(&g_ax.lock);
}

/**
 * Find a node of the snapshot.
 * @param id (int)
 * @return (AxNode*) borrowed; NULL when it is gone
 */
static AxNode* node_of(int id) {
    for (size_t i = 0; i < g_ax.nodes.n; i++)
        if (g_ax.nodes.p[i].id == id)
            return &g_ax.nodes.p[i];
    return NULL;
}

/**
 * Name the Android class of a node, so that the screen reader can say what it is.
 * @param n (const AxNode*)
 * @return (const char*)
 */
static const char* class_of(const AxNode* n) {
    if (!n->web)
        return n->can ? "android.widget.Button" : "android.view.View";
    switch (n->role) {
    case WAX_BUTTON:
    case WAX_LINK:
        return "android.widget.Button";
    case WAX_CHECK:
        return "android.widget.CheckBox";
    case WAX_RADIO:
        return "android.widget.RadioButton";
    case WAX_FIELD:
    case WAX_AREA:
        return "android.widget.EditText";
    case WAX_IMAGE:
        return "android.widget.ImageView";
    case WAX_HEADING:
    case WAX_TEXT:
        return "android.widget.TextView";
    default:
        return "android.view.View";
    }
}

/**
 * Fill an AccessibilityNodeInfo from a node of the snapshot.
 * @param e (JNIEnv*)
 * @param info (jobject)
 * @param n (const AxNode*)
 * @return (void)
 */
static void fill_info(JNIEnv* e, jobject info, const AxNode* n) {
    jobject rect = java_make(e, "android/graphics/Rect", "()V");
    int l        = g_ax.left + (int)(n->r.x * g_ax.dpr);
    int t        = g_ax.top + (int)(n->r.y * g_ax.dpr);
    int r        = l + (int)(n->r.w * g_ax.dpr);
    int b        = t + (int)(n->r.h * g_ax.dpr);
    java_tell(e, info, "setPackageName", "(Ljava/lang/CharSequence;)V", java_text(e, S(APP_ID)));
    java_tell(e, info, "setClassName", "(Ljava/lang/CharSequence;)V",
              java_text(e, str_c(class_of(n))));
    java_tell(e, info, "setText", "(Ljava/lang/CharSequence;)V", java_text(e, str_c(n->name)));
    java_tell(e, info, "setContentDescription", "(Ljava/lang/CharSequence;)V",
              java_text(e, str_c(n->name)));
    java_tell(e, info, "setEnabled", "(Z)V", JNI_TRUE);
    java_tell(e, info, "setVisibleToUser", "(Z)V", JNI_TRUE);
    java_tell(e, info, "setFocusable", "(Z)V", n->can ? JNI_TRUE : JNI_FALSE);
    java_tell(e, info, "setClickable", "(Z)V", n->can ? JNI_TRUE : JNI_FALSE);
    java_tell(e, info, "setScreenReaderFocusable", "(Z)V",
              n->can || n->name[0] ? JNI_TRUE : JNI_FALSE);
    java_tell(e, info, "setAccessibilityFocused", "(Z)V",
              n->id == g_ax.ax_focus ? JNI_TRUE : JNI_FALSE);
    java_tell(e, info, "setFocused", "(Z)V", n->on ? JNI_TRUE : JNI_FALSE);
    if (n->can) {
        java_tell(e, info, "addAction", "(I)V", ACT_CLICK);
        java_tell(e, info, "addAction", "(I)V", ACT_FOCUS);
    }
    if (n->can || n->name[0]) {
        java_tell(e, info, "addAction", "(I)V", ACT_AX_FOCUS);
        java_tell(e, info, "addAction", "(I)V", ACT_AX_CLEAR);
    }
    if (rect) {
        jclass k = (*e)->GetObjectClass(e, rect);
        (*e)->SetIntField(e, rect, (*e)->GetFieldID(e, k, "left", "I"), l);
        (*e)->SetIntField(e, rect, (*e)->GetFieldID(e, k, "top", "I"), t);
        (*e)->SetIntField(e, rect, (*e)->GetFieldID(e, k, "right", "I"), r);
        (*e)->SetIntField(e, rect, (*e)->GetFieldID(e, k, "bottom", "I"), b);
        java_threw(e);
        java_tell(e, info, "setBoundsInScreen", "(Landroid/graphics/Rect;)V", rect);
    }
    if (n->id == 1)
        java_tell(e, info, "setSource", "(Landroid/view/View;)V", g_ax.host);
    else
        java_tell(e, info, "setSource", "(Landroid/view/View;I)V", g_ax.host, n->id);
    if (n->parent == 1)
        java_tell(e, info, "setParent", "(Landroid/view/View;)V", g_ax.host);
    else if (n->parent)
        java_tell(e, info, "setParent", "(Landroid/view/View;I)V", g_ax.host, n->parent);
    for (size_t i = 0; i < g_ax.nodes.n; i++)
        if (g_ax.nodes.p[i].parent == n->id)
            java_tell(e, info, "addChild", "(Landroid/view/View;I)V", g_ax.host,
                      g_ax.nodes.p[i].id);
}

/**
 * AccessibilityNodeProvider: a node of the page or the chrome.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param id (jint)
 * @return (jobject)
 */
static jobject on_create(JNIEnv* e, jobject self, jint id) {
    jobject info;
    AxNode* n;
    UNUSED(self);
    if ((*e)->PushLocalFrame(e, AX_LOCALS) != 0)
        return NULL;
    pthread_mutex_lock(&g_ax.lock);
    n    = id == HOST_ID ? node_of(1) : node_of(id);
    info = java_ask_class(e, "android/view/accessibility/AccessibilityNodeInfo", "obtain",
                          "()Landroid/view/accessibility/AccessibilityNodeInfo;");
    if (info && n)
        fill_info(e, info, n);
    else if (info && id == HOST_ID) {
        AxNode host = {.id = 1, .r = {0, 0, 1, 1}};
        fill_info(e, info, &host);
    }
    pthread_mutex_unlock(&g_ax.lock);
    return (*e)->PopLocalFrame(e, info);
}

/**
 * AccessibilityNodeProvider: the node with accessibility focus.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param focus (jint)
 * @return (jobject)
 */
static jobject on_find_focus(JNIEnv* e, jobject self, jint focus) {
    int id = 1;
    pthread_mutex_lock(&g_ax.lock);
    if (focus == FOCUS_AX && g_ax.ax_focus)
        id = g_ax.ax_focus;
    else
        for (size_t i = 0; i < g_ax.nodes.n; i++)
            if (g_ax.nodes.p[i].on)
                id = g_ax.nodes.p[i].id;
    pthread_mutex_unlock(&g_ax.lock);
    return on_create(e, self, id);
}

/**
 * AccessibilityNodeProvider: a click or a focus from the screen reader.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param id (jint)
 * @param action (jint)
 * @param args (jobject)
 * @return (jboolean)
 */
static jboolean on_act(JNIEnv* e, jobject self, jint id, jint action, jobject args) {
    UNUSED(e);
    UNUSED(self);
    UNUSED(args);
    if (action != ACT_CLICK && action != ACT_FOCUS && action != ACT_AX_FOCUS &&
        action != ACT_AX_CLEAR)
        return JNI_FALSE;
    pthread_mutex_lock(&g_ax.lock);
    if (action == ACT_AX_FOCUS)
        g_ax.ax_focus = id;
    else if (action == ACT_AX_CLEAR && g_ax.ax_focus == id)
        g_ax.ax_focus = 0;
    if (action != ACT_AX_CLEAR) {
        vec_push(&g_ax.acts, id);
        vec_push(&g_ax.acts, action == ACT_FOCUS || action == ACT_AX_FOCUS);
    }
    pthread_mutex_unlock(&g_ax.lock);
    plat_wake();
    return JNI_TRUE;
}

/**
 * AccessibilityDelegate: the host has a provider of virtual nodes.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param host (jobject)
 * @return (jobject)
 */
static jobject on_provider(JNIEnv* e, jobject self, jobject host) {
    UNUSED(e);
    UNUSED(self);
    UNUSED(host);
    return g_ax.provider;
}

/**
 * AccessibilityDelegate: the host is a document of nodes.
 * @param e (JNIEnv*)
 * @param self (jobject)
 * @param host (jobject)
 * @param info (jobject)
 * @return (void)
 */
static void on_init(JNIEnv* e, jobject self, jobject host, jobject info) {
    UNUSED(self);
    if ((*e)->PushLocalFrame(e, AX_LOCALS) != 0)
        return;
    java_tell(e, info, "setClassName", "(Ljava/lang/CharSequence;)V",
              java_text(e, S("android.widget.FrameLayout")));
    java_tell(e, info, "setPackageName", "(Ljava/lang/CharSequence;)V", java_text(e, S(APP_ID)));
    pthread_mutex_lock(&g_ax.lock);
    for (size_t i = 0; i < g_ax.nodes.n; i++)
        if (g_ax.nodes.p[i].parent == 1)
            java_tell(e, info, "addChild", "(Landroid/view/View;I)V", host, g_ax.nodes.p[i].id);
    pthread_mutex_unlock(&g_ax.lock);
    (*e)->PopLocalFrame(e, NULL);
}

/**
 * Job: attach the delegate to the window.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_bind(JNIEnv* e, jobject activity, void* ud) {
    JNINativeMethod talk_n[] = {
        {"onInitializeAccessibilityNodeInfo",
         "(Landroid/view/View;Landroid/view/accessibility/AccessibilityNodeInfo;)V",
         (void*)on_init},
        {"getAccessibilityNodeProvider",
         "(Landroid/view/View;)Landroid/view/accessibility/AccessibilityNodeProvider;",
         (void*)on_provider}};
    JNINativeMethod nodes_n[] = {
        {"createAccessibilityNodeInfo", "(I)Landroid/view/accessibility/AccessibilityNodeInfo;",
         (void*)on_create},
        {"findFocus", "(I)Landroid/view/accessibility/AccessibilityNodeInfo;",
         (void*)on_find_focus},
        {"performAction", "(IILandroid/os/Bundle;)Z", (void*)on_act}};
    jobject host, talk, provider;
    UNUSED(ud);
    jobject manager = java_service(e, activity, "accessibility");
    g_ax.reader     = manager && java_ask_int(e, manager, "isEnabled", "()Z");
    if ((g_ax.ready && (*e)->IsSameObject(e, g_ax.of, activity)) || !java_dex(e, activity))
        return;
    if ((*e)->RegisterNatives(e, java_cls(e, "Talk"), talk_n, 2) ||
        (*e)->RegisterNatives(e, java_cls(e, "Nodes"), nodes_n, 3))
        return;
    host = java_ask(e, activity, "findViewById", "(I)Landroid/view/View;", ID_CONTENT);
    if (!host)
        host = java_ask(e, java_ask(e, activity, "getWindow", "()Landroid/view/Window;"),
                        "getDecorView", "()Landroid/view/View;");
    talk     = (*e)->NewObject(e, java_cls(e, "Talk"),
                               (*e)->GetMethodID(e, java_cls(e, "Talk"), "<init>", "()V"));
    provider = (*e)->NewObject(e, java_cls(e, "Nodes"),
                               (*e)->GetMethodID(e, java_cls(e, "Nodes"), "<init>", "()V"));
    if (!host || !talk || !provider)
        return;
    if (g_ax.ready) {
        (*e)->DeleteGlobalRef(e, g_ax.of);
        (*e)->DeleteGlobalRef(e, g_ax.host);
        (*e)->DeleteGlobalRef(e, g_ax.talk);
        (*e)->DeleteGlobalRef(e, g_ax.provider);
        g_ax.ax_focus = 0;
        g_ax.dirty    = true;
    }
    g_ax.of       = (*e)->NewGlobalRef(e, activity);
    g_ax.host     = (*e)->NewGlobalRef(e, host);
    g_ax.talk     = (*e)->NewGlobalRef(e, talk);
    g_ax.provider = (*e)->NewGlobalRef(e, provider);
    java_tell(e, host, "setAccessibilityDelegate", "(Landroid/view/View$AccessibilityDelegate;)V",
              g_ax.talk);
    java_tell(e, host, "setImportantForAccessibility", "(I)V", 1);
    java_tell(e, host, "setFocusable", "(Z)V", JNI_TRUE);
    g_ax.ready = true;
}

/**
 * Do a click or a focus that the screen reader asked for.
 * @param id (int)
 * @param focus (bool)
 * @return (void)
 */
static void take_act(int id, bool focus) {
    PWin* p = android_shown();
    AxNode n;
    pthread_mutex_lock(&g_ax.lock);
    n = node_of(id) ? *node_of(id) : (AxNode){0};
    pthread_mutex_unlock(&g_ax.lock);
    if (!p || !n.id)
        return;
    app_enter(p->w->owner);
    if (n.web && n.node)
        win_web_press(p->w, n.node, focus);
    else if (focus && ax_can_focus(n.h))
        access_enter(p->w, n.h);
    else if (n.h.kind)
        win_press(p->w, n.h);
}

/**
 * Job: tell the screen reader that the tree of nodes has changed.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*)
 * @return (void)
 */
static void do_ax_changed(JNIEnv* e, jobject activity, void* ud) {
    jobject ev;
    UNUSED(activity);
    UNUSED(ud);
    if (!g_ax.host)
        return;
    ev = java_ask_class(e, "android/view/accessibility/AccessibilityEvent", "obtain",
                        "(I)Landroid/view/accessibility/AccessibilityEvent;", TYPE_CHANGED);
    if (!ev)
        return;
    java_tell(e, ev, "setPackageName", "(Ljava/lang/CharSequence;)V", java_text(e, S(APP_ID)));
    java_tell(e, g_ax.host, "sendAccessibilityEventUnchecked",
              "(Landroid/view/accessibility/AccessibilityEvent;)V", ev);
}

/**
 * Job: have the screen reader speak a text.
 * @param e (JNIEnv*)
 * @param activity (jobject)
 * @param ud (void*) const char*
 * @return (void)
 */
static void do_ax_say(JNIEnv* e, jobject activity, void* ud) {
    UNUSED(activity);
    if (g_ax.host && ud)
        java_tell(e, g_ax.host, "announceForAccessibility", "(Ljava/lang/CharSequence;)V",
                  java_text(e, str_c((const char*)ud)));
}

/**
 * Bind the screen reader, refresh the snapshot and do what it asked.
 * @return (void)
 */
void ax_android_pump(void) {
    if (g_ax.pumping)
        return;
    g_ax.pumping = true;
    java_ui(do_bind, NULL);
    const bool changed = g_ax.dirty;
    if (g_ax.reader)
        snap();
    if (changed && g_ax.reader && g_ax.ready)
        java_ui(do_ax_changed, NULL);
    for (;;) {
        int id = 0, focus = 0;
        pthread_mutex_lock(&g_ax.lock);
        if (g_ax.acts.n >= 2) {
            id    = g_ax.acts.p[0];
            focus = g_ax.acts.p[1];
            memmove(g_ax.acts.p, g_ax.acts.p + 2, (g_ax.acts.n - 2) * sizeof(int));
            g_ax.acts.n -= 2;
        }
        pthread_mutex_unlock(&g_ax.lock);
        if (!id)
            break;
        take_act(id, focus);
    }
    g_ax.pumping = false;
}

/**
 * Tell the screen reader that the page has finished loading.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_loaded(Win* w) {
    UNUSED(w);
    g_ax.dirty = true;
    plat_wake();
}

/**
 * Tell the screen reader that the keyboard or the window has moved.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_changed(Win* w) {
    if (w && w->plat && g_screen)
        g_screen->caret(w->plat, typing_place(w), false);
    g_ax.dirty = true;
    plat_wake();
}

/**
 * Have the screen reader speak a text.
 * @param w (Win*)
 * @param text (const char*)
 * @return (void)
 */
void plat_ax_say(Win* w, const char* text) {
    UNUSED(w);
    g_ax.dirty = true;
    if (text)
        java_ui(do_ax_say, (void*)text);
}

/**
 * Start the bridge of the screen reader.
 * @return (void)
 */
void ax_android_start(void) { g_ax.dirty = true; }
