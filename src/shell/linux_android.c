#include "fingers.h"
#include "java_android.h"
#include "linux_app.h"
#include "permit.h"
#include "shell.h"
#include "os.h"
#include "phones.h"
#include "release.h"
#include "sandbox.h"
#include "softtext.h"
#include "vault.h"
#include "mirror.h"
#include <android/log.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define STACK (16u << 20)
#define TAP_FRESH 3000.
#define SOFT_LONG 4000

typedef enum {
    NOTE_FINGER,
    NOTE_MOUSE,
    NOTE_KEY,
    NOTE_BACK,
    NOTE_SIZE,
    NOTE_LOOK,
    NOTE_FOCUS,
    NOTE_OPEN,
    NOTE_STOP,
    NOTE_LOW,
    NOTE_TYPED,
    NOTE_PLAY
} NoteKind;

typedef struct Note {
    NoteKind kind;
    int code, id;
    bool down, repeat;
    f32 x, y, dx, dy;
    f64 t;
    Mods m;
    u32 types, plain;
    char* text;
} Note;

static struct {
    pthread_mutex_t lock;
    ANativeWindow* window;
    ARect content;
    f32 dpr;
    bool dark, fresh;
    bool told, over;
    bool secret;
    u32 posts;
    VEC(Note) notes;
} g = {.lock = PTHREAD_MUTEX_INITIALIZER, .dpr = 1};

static int bell = -1;
static bool started;

static VEC(long) stack;
static Fingers fingers;
static bool caught, held_page;
static f64 tapped = -INFINITY;
static TouchInfo tips;

static struct {
    bool on;
    int round;
    const void* place;
    Buf was;
    bool marked;
} soft;

/**
 * Leave a note for the browser.
 * @param n (Note) whose text now belongs to the notes
 * @return (void)
 */
static void leave(Note n) {
    pthread_mutex_lock(&g.lock);
    vec_push(&g.notes, n);
    pthread_mutex_unlock(&g.lock);
    eventfd_write(bell, 1);
}

/**
 * Read what the system says of the screen.
 * @param a (ANativeActivity*)
 * @return (void)
 */
static void read_look(ANativeActivity* a) {
    bool dark     = false;
    const int dpi = java_screen(a, &dark);
    pthread_mutex_lock(&g.lock);
    g.dark = dark;
    g.dpr  = dpi >= 80 && dpi < 2000 ? (f32)dpi / 160 : 1;
    pthread_mutex_unlock(&g.lock);
}

/**
 * Take another surface, or none.
 * @param w (ANativeWindow*)
 * @return (void)
 */
static void set_window(ANativeWindow* w) {
    if (w) {
        ANativeWindow_acquire(w);
        ANativeWindow_setBuffersGeometry(w, 0, 0, WINDOW_FORMAT_RGBA_8888);
    }
    pthread_mutex_lock(&g.lock);
    if (g.window)
        ANativeWindow_release(g.window);
    g.window = w;
    g.fresh  = true;
    pthread_mutex_unlock(&g.lock);
    leave((Note){.kind = NOTE_SIZE});
}

/**
 * Callback: there is a surface.
 * @param a (ANativeActivity*)
 * @param w (ANativeWindow*)
 * @return (void)
 */
static void on_window(ANativeActivity* a, ANativeWindow* w) { set_window(w); }

/**
 * Callback: the surface goes.
 * @param a (ANativeActivity*)
 * @param w (ANativeWindow*)
 * @return (void)
 */
static void on_window_gone(ANativeActivity* a, ANativeWindow* w) {
    pthread_mutex_lock(&g.lock);
    const bool ours = g.window == w;
    pthread_mutex_unlock(&g.lock);
    if (ours)
        set_window(NULL);
}

/**
 * Callback: the surface has another size, or has to be drawn again.
 * @param a (ANativeActivity*)
 * @param w (ANativeWindow*)
 * @return (void)
 */
static void on_window_change(ANativeActivity* a, ANativeWindow* w) {
    pthread_mutex_lock(&g.lock);
    g.fresh = true;
    pthread_mutex_unlock(&g.lock);
    leave((Note){.kind = NOTE_SIZE});
}

/**
 * Callback: the surface has to be drawn before this returns, or the first thing that the user sees
 * is an empty one.
 * @param a (ANativeActivity*)
 * @param w (ANativeWindow*)
 * @return (void)
 */
static void on_redraw(ANativeActivity* a, ANativeWindow* w) {
    enum { WAIT_MS = 1500, STEP_MS = 4 };

    pthread_mutex_lock(&g.lock);
    const u32 before = g.posts;
    pthread_mutex_unlock(&g.lock);
    on_window_change(a, w);
    for (int ms = 0; ms < WAIT_MS; ms += STEP_MS) {
        java_serve();
        pthread_mutex_lock(&g.lock);
        const bool drawn = g.posts != before || g.content.bottom <= g.content.top;
        pthread_mutex_unlock(&g.lock);
        if (drawn)
            break;
        os_sleep(STEP_MS);
    }
}

/**
 * Callback: bars of the system or the keyboard take another part of the surface.
 * @param a (ANativeActivity*)
 * @param r (const ARect*)
 * @return (void)
 */
static void on_content(ANativeActivity* a, const ARect* r) {
    pthread_mutex_lock(&g.lock);
    g.content = *r;
    g.fresh   = true;
    pthread_mutex_unlock(&g.lock);
    leave((Note){.kind = NOTE_SIZE});
}

/**
 * Turn the state of modifier keys into ours.
 * @param meta (int)
 * @return (Mods)
 */
static Mods mods_of(int meta) {
    return (Mods){.shift = meta & AMETA_SHIFT_ON,
                  .ctrl  = meta & AMETA_CTRL_ON,
                  .alt   = meta & AMETA_ALT_LEFT_ON,
                  .meta  = meta & AMETA_META_ON};
}

/**
 * Note a media key for the browser.
 * @param e (const AInputEvent*)
 * @param key (int)
 * @return (bool) false when it is not a media key
 */
static bool note_media(const AInputEvent* e, int key) {
    static const struct {
        int key, play;
    } keys[] = {
        {AKEYCODE_MEDIA_PLAY, KEY_OF_PLAY},         {AKEYCODE_MEDIA_PAUSE, KEY_OF_PAUSE},
        {AKEYCODE_MEDIA_PLAY_PAUSE, KEY_OF_TOGGLE}, {AKEYCODE_HEADSETHOOK, KEY_OF_TOGGLE},
        {AKEYCODE_MEDIA_STOP, KEY_OF_STOP},         {AKEYCODE_MEDIA_NEXT, KEY_OF_NEXT},
        {AKEYCODE_MEDIA_PREVIOUS, KEY_OF_PREVIOUS}, {AKEYCODE_MEDIA_FAST_FORWARD, KEY_OF_FORWARD},
        {AKEYCODE_MEDIA_REWIND, KEY_OF_BACKWARD}};

    const bool up = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP;
    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        if (keys[i].key == key) {
            if (up && !(AKeyEvent_getFlags(e) & AKEY_EVENT_FLAG_CANCELED) &&
                !AKeyEvent_getRepeatCount(e))
                leave((Note){.kind = NOTE_PLAY, .code = keys[i].play});
            return true;
        }
    return false;
}

/**
 * Note a key.
 * @param e (const AInputEvent*)
 * @return (bool) false when it is for the system, like that for the volume
 */
static bool note_key(const AInputEvent* e) {
    const int key = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
    const bool up = action == AKEY_EVENT_ACTION_UP;
    if (key == AKEYCODE_BACK) {
        if (up && !(AKeyEvent_getFlags(e) & AKEY_EVENT_FLAG_CANCELED))
            leave((Note){.kind = NOTE_BACK});
        return true;
    }
    if (key == AKEYCODE_VOLUME_UP || key == AKEYCODE_VOLUME_DOWN || key == AKEYCODE_VOLUME_MUTE ||
        key == AKEYCODE_POWER || key == AKEYCODE_CAMERA)
        return false;
    if (note_media(e, key))
        return true;
    Note n = {.kind   = NOTE_KEY,
              .code   = key,
              .id     = AKeyEvent_getScanCode(e),
              .down   = !up,
              .repeat = AKeyEvent_getRepeatCount(e) > 0,
              .t      = (f64)AKeyEvent_getEventTime(e) / 1e6,
              .m      = mods_of(AKeyEvent_getMetaState(e))};
    java_key_text(e, &n.types, &n.plain);
    leave(n);
    return true;
}

/**
 * Note what the fingers or a mouse do.
 * @param e (const AInputEvent*)
 * @return (void)
 */
static void note_motion(const AInputEvent* e) {
    const int action = AMotionEvent_getAction(e), kind = action & AMOTION_EVENT_ACTION_MASK;
    const size_t which = (size_t)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                         AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    Note n             = {.t = (f64)AMotionEvent_getEventTime(e) / 1e6,
                          .m = mods_of(AMotionEvent_getMetaState(e)),
                          .x = AMotionEvent_getX(e, which),
                          .y = AMotionEvent_getY(e, which)};
    if ((AInputEvent_getSource(e) & AINPUT_SOURCE_MOUSE) == AINPUT_SOURCE_MOUSE) {
        n.kind = NOTE_MOUSE;
        n.code = kind;
        n.id   = AMotionEvent_getButtonState(e);
        n.dx   = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HSCROLL, 0);
        n.dy   = -AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0);
        leave(n);
        return;
    }
    const bool down =
        kind == AMOTION_EVENT_ACTION_DOWN || kind == AMOTION_EVENT_ACTION_POINTER_DOWN;
    const bool up = kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_POINTER_UP;
    if (!down && !up && kind != AMOTION_EVENT_ACTION_MOVE && kind != AMOTION_EVENT_ACTION_CANCEL)
        return;
    n.kind = NOTE_FINGER;
    n.code = down                                ? FINGER_DOWN
             : up                                ? FINGER_UP
             : kind == AMOTION_EVENT_ACTION_MOVE ? FINGER_MOVE
                                                 : FINGER_CANCEL;
    for (size_t i = 0; i < AMotionEvent_getPointerCount(e); i++) {
        if ((down || up) && i != which)
            continue;
        n.id = AMotionEvent_getPointerId(e, i);
        n.x  = AMotionEvent_getX(e, i);
        n.y  = AMotionEvent_getY(e, i);
        leave(n);
    }
}

/**
 * Looper callback: input has come.
 * @param fd (int)
 * @param events (int)
 * @param ud (void*) the AInputQueue
 * @return (int) 1: go on listening
 */
static int on_input(int fd, int events, void* ud) {
    AInputQueue* q = ud;
    AInputEvent* e;
    while (AInputQueue_getEvent(q, &e) >= 0) {
        if (AInputQueue_preDispatchEvent(q, e))
            continue;
        bool taken = AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION;
        if (android_pad_event(e))
            taken = true;
        else if (taken)
            note_motion(e);
        else if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY)
            taken = note_key(e);
        AInputQueue_finishEvent(q, e, taken);
    }
    return 1;
}

/**
 * Callback: input comes from here.
 * @param a (ANativeActivity*)
 * @param q (AInputQueue*)
 * @return (void)
 */
static void on_queue(ANativeActivity* a, AInputQueue* q) {
    AInputQueue_attachLooper(q, ALooper_forThread(), ALOOPER_POLL_CALLBACK, on_input, q);
}

/**
 * Callback: and no longer.
 * @param a (ANativeActivity*)
 * @param q (AInputQueue*)
 * @return (void)
 */
static void on_queue_gone(ANativeActivity* a, AInputQueue* q) { AInputQueue_detachLooper(q); }

/**
 * Callback: the user has turned the screen, or likes it dark now.
 * @param a (ANativeActivity*)
 * @return (void)
 */
static void on_configuration(ANativeActivity* a) {
    read_look(a);
    leave((Note){.kind = NOTE_LOOK});
    leave((Note){.kind = NOTE_SIZE});
}

/**
 * Callback: we are in front, or not.
 * @param a (ANativeActivity*)
 * @param has (int)
 * @return (void)
 */
static void on_focus(ANativeActivity* a, int has) {
    leave((Note){.kind = NOTE_FOCUS, .down = has != 0});
}

/**
 * Callback: nobody sees us any more.
 * @param a (ANativeActivity*)
 * @return (void)
 */
static void on_stop(ANativeActivity* a) { leave((Note){.kind = NOTE_STOP}); }

/**
 * Callback: memory is short.
 * @param a (ANativeActivity*)
 * @return (void)
 */
static void on_low_memory(ANativeActivity* a) { leave((Note){.kind = NOTE_LOW}); }

/**
 * Callback: the activity has ended; the browser goes on without one until the system ends it.
 * @param a (ANativeActivity*)
 * @return (void)
 */
static void on_destroy(ANativeActivity* a) { java_end(a); }

/**
 * SoftSink: note what the keyboard on the screen has made of its text.
 * @param u (const u16*)
 * @param n (size_t)
 * @param from (int)
 * @param to (int)
 * @param round (int)
 * @return (void)
 */
static void on_typed(const u16* u, size_t n, int from, int to, int round) {
    Buf b    = {0};
    f32 a[2] = {0, 0};
    if (from >= 0 && to > from && (size_t)to <= n) {
        utf16_to_utf8(u, (size_t)from, &b);
        a[0] = (f32)b.n;
        utf16_to_utf8(u + from, (size_t)(to - from), &b);
        a[1] = (f32)b.n;
        utf16_to_utf8(u + to, n - (size_t)to, &b);
    } else
        utf16_to_utf8(u, n, &b);
    leave((Note){.kind = NOTE_TYPED,
                 .id   = round,
                 .down = u != NULL,
                 .x    = a[0],
                 .y    = a[1],
                 .text = str_dupz(buf_str(&b))});
    buf_free(&b);
}

/**
 * Pass on what the program writes on stderr to the log of the system, line by line.
 * @param arg (void*)
 * @return (void*)
 */
static void* copy_log(void* arg) {
    FILE* f = arg;
    char line[1024];
    while (fgets(line, sizeof line, f))
        __android_log_write(ANDROID_LOG_INFO, "browser", line);
    fclose(f);
    return NULL;
}

/**
 * The browser from its first line to its last.
 * @param arg (void*)
 * @return (void*)
 */
static void* browse(void* arg) {
    os_thread_name("browser");
    services_android();
    ax_android_start();
    plat_playing_init();
    if (!(decoder_install() && demuxer_install() && pdffile_install()))
        LOGW("sandbox", "no program for children: files are decoded in this process");
    const char* net = getenv("BROWSER_NETWORK_PROCESS");
    if (!net || strcmp(net, "0") != 0) {
        const bool apart = network_install(), phones = phones_install();
        if (!apart || !phones)
            LOGW("sandbox", "no browser-child-net, or no way to confine it: connections "
                            "are in this process");
    }
    pac_install();
    release_load();
    shell_main(NULL, NULL, 0, -1);
    java_finish();
    _exit(0);
}

/**
 * Prepare what has to be so before the browser starts: its folders and its log.
 * @param a (ANativeActivity*)
 * @return (void)
 */
static void prepare(ANativeActivity* a) {
    char temp[1024];
    int log[2];
    setenv("HOME", a->internalDataPath, 1);
    snprintf(temp, sizeof temp, "%s/cache", a->internalDataPath);
    os_make_dirs(temp);
    setenv("TMPDIR", temp, 1);
    Dl_info us;
    if (dladdr((const void*)ANativeActivity_onCreate, &us) && us.dli_fname) {
        const char* end = strrchr(us.dli_fname, '/');
        snprintf(temp, sizeof temp, "%.*s/libbrowser_child.so", end ? (int)(end - us.dli_fname) : 0,
                 us.dli_fname);
        sandbox_set_program(temp);
    }
    pdoor_near  = java_near;
    secret_seal = java_seal;
    bell        = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (pipe(log) == 0) {
        dup2(log[1], STDERR_FILENO);
        close(log[1]);
        setvbuf(stderr, NULL, _IOLBF, 1024);
        FILE* f = fdopen(log[0], "r");
        if (f)
            os_thread(copy_log, f, 0);
    }
}

/**
 * What Android calls when an activity starts, by this name.
 * @param a (ANativeActivity*)
 * @param saved (void*)
 * @param size (size_t)
 * @return (void)
 */
JNIEXPORT void ANativeActivity_onCreate(ANativeActivity* a, void* saved, size_t size) {
    *a->callbacks = (ANativeActivityCallbacks){.onNativeWindowCreated      = on_window,
                                               .onNativeWindowDestroyed    = on_window_gone,
                                               .onNativeWindowResized      = on_window_change,
                                               .onNativeWindowRedrawNeeded = on_redraw,
                                               .onContentRectChanged       = on_content,
                                               .onInputQueueCreated        = on_queue,
                                               .onInputQueueDestroyed      = on_queue_gone,
                                               .onConfigurationChanged     = on_configuration,
                                               .onWindowFocusChanged       = on_focus,
                                               .onStop                     = on_stop,
                                               .onLowMemory                = on_low_memory,
                                               .onDestroy                  = on_destroy};
    Buf url       = {0};
    java_start(a, on_typed);
    read_look(a);
    char* to = java_intent(a, &url) ? str_dupz(buf_str(&url)) : NULL;
    buf_free(&url);
    if (!started) {
        prepare(a);
        started = os_thread(browse, NULL, STACK);
    } else {
        services_android_opened(a->env, a->clazz);
        pthread_mutex_lock(&g.lock);
        g.told = g.secret = false;
        pthread_mutex_unlock(&g.lock);
        leave((Note){.kind = NOTE_LOOK});
    }
    if (to)
        leave((Note){.kind = NOTE_OPEN, .text = to});
}

/**
 * Return the window that shows.
 * @return (PWin*) or NULL
 */
static PWin* shown(void) { return stack.n ? pwin_find(vec_last(&stack)) : NULL; }

/**
 * Return the window that shows.
 * @return (PWin*) or NULL
 */
PWin* android_shown(void) { return shown(); }

/**
 * Return the scale and the origin of the surface.
 * @param dpr (f32*)
 * @param left (int*)
 * @param top (int*)
 * @return (void)
 */
void android_view(f32* dpr, int* left, int* top) {
    pthread_mutex_lock(&g.lock);
    *dpr  = g.dpr;
    *left = g.content.left;
    *top  = g.content.top;
    pthread_mutex_unlock(&g.lock);
}

/**
 * Tell the size of the surface itself: in picture-in-picture the content rectangle stays that of
 * the full window.
 * @param w (int*) pixels, 0 when there is no surface
 * @param h (int*)
 * @return (void)
 */
static void window_size(int* w, int* h) {
    pthread_mutex_lock(&g.lock);
    *w = g.window ? ANativeWindow_getWidth(g.window) : 0;
    *h = g.window ? ANativeWindow_getHeight(g.window) : 0;
    pthread_mutex_unlock(&g.lock);
}

/**
 * Give the window that shows the size of the screen, and have all of it drawn.
 * @return (void)
 */
static void fit(void) {
    PWin* p = shown();
    pthread_mutex_lock(&g.lock);
    const bool there = g.window != NULL;
    const f32 dpr = g.dpr, w = (f32)(g.content.right - g.content.left),
              h = (f32)(g.content.bottom - g.content.top);
    pthread_mutex_unlock(&g.lock);
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            if (a->wins.p[i]->plat)
                ((PWin*)a->wins.p[i]->plat)->waits = !there || a->wins.p[i]->plat != p;
    }
    if (pip_android_on()) {
        int small_w, small_h;
        window_size(&small_w, &small_h);
        if (there && small_w > 0 && small_h > 0)
            pip_placed((Rect){0, 0, (f32)small_w / dpr, (f32)small_h / dpr});
        return;
    }
    if (p && there && w > 0 && h > 0)
        in_push((InEvent){.kind = IN_SIZE, .win = p->id, .x = w / dpr, .y = h / dpr, .dx = dpr});
}

/**
 * Let another window show.
 * @param id (long)
 * @return (void)
 */
static void bring_up(long id) {
    const long was = stack.n ? vec_last(&stack) : 0;
    for (size_t i = 0; i < stack.n; i++)
        if (stack.p[i] == id) {
            memmove(&stack.p[i], &stack.p[i + 1], (--stack.n - i) * sizeof id);
            break;
        }
    vec_push(&stack, id);
    if (was && was != id && pwin_find(was))
        in_push((InEvent){.kind = IN_FOCUS, .win = was});
    in_push((InEvent){.kind = IN_FOCUS, .win = id, .down = true});
    fit();
}

/**
 * Open a window, over those that are there.
 * @param p (PWin*)
 * @param frame (const Rect*)
 * @return (void)
 */
static void open_window(PWin* p, const Rect* frame) {
    pthread_mutex_lock(&g.lock);
    const f32 dpr = g.dpr;
    const ARect r = g.content;
    pthread_mutex_unlock(&g.lock);
    p->w->framed = true;
    p->w->dpr    = dpr;
    p->frame =
        (Rect){0, 0, MAX(1, (f32)(r.right - r.left) / dpr), MAX(1, (f32)(r.bottom - r.top) / dpr)};
    bring_up(p->id);
}

/**
 * Close a window; the one below it shows then.
 * @param p (PWin*)
 * @return (void)
 */
static void close_window(PWin* p) {
    const bool was_shown = stack.n && vec_last(&stack) == p->id;
    for (size_t i = 0; i < stack.n; i++)
        if (stack.p[i] == p->id) {
            memmove(&stack.p[i], &stack.p[i + 1], (--stack.n - i) * sizeof(long));
            break;
        }
    surface_free(p->on);
    p->on = NULL;
    if (was_shown && stack.n)
        bring_up(vec_last(&stack));
}

/**
 * Return the picture of a window to draw in.
 * @param p (PWin*)
 * @param w (int)
 * @param h (int)
 * @return (Frame*) NULL when there is nothing to show it on
 */
static Frame* get_frame(PWin* p, int w, int h) {
    Frame* f   = &p->frames[0];
    Surface* s = p->on;
    pthread_mutex_lock(&g.lock);
    const bool there = g.window != NULL;
    pthread_mutex_unlock(&g.lock);
    if (!there || p != shown())
        return NULL;
    if (!s || s->w != w || s->h != h) {
        surface_free(s);
        p->on = s = surface_new(w, h);
        if (!s)
            return NULL;
        f->stale = (Rect){0, 0, p->w->w, p->w->h};
    }
    f->s = *s;
    return f;
}

/**
 * Copy a row of pixels, whose red and blue Android wants the other way round.
 * @param to (u32*)
 * @param from (const u32*)
 * @param n (int)
 * @return (void)
 */
static void copy_row(u32* to, const u32* from, int n) {
    for (int i = 0; i < n; i++) {
        const u32 v = from[i];
        to[i]       = 0xff000000u | (v & 0xff00u) | (v >> 16 & 0xffu) | (v & 0xffu) << 16;
    }
}

/**
 * Return a color as a pixel of ours.
 * @param c (Color)
 * @return (u32)
 */
static u32 pixel_of(Color c) {
    return 0xff000000u | (u32)lroundf(c.r * 255) << 16 | (u32)lroundf(c.g * 255) << 8 |
           (u32)lroundf(c.b * 255);
}

/**
 * Tell the activity whether the bars are over something dark and that private windows are not
 * captured.
 * @param w (const Win*)
 * @param dark (bool)
 * @param drawn (bool) the picture of w is there; before that it may be the one of a private window
 * @return (void)
 */
static void tell_activity(const Win* w, bool dark, bool drawn) {
    const bool secret = w->owner != app_home();
    pthread_mutex_lock(&g.lock);
    const bool told = g.told, over = g.over, hidden = g.secret;
    if (secret || drawn)
        g.secret = secret;
    if (over != dark)
        g.fresh = true;
    g.told = true;
    g.over = dark;
    pthread_mutex_unlock(&g.lock);
    if (!told || over != dark)
        java_bars(dark);
    if (!told && w->fullscreen)
        java_full_screen(true);
    if (told ? hidden != secret && (secret || drawn) : secret)
        java_secret(secret);
}

/**
 * Show a picture.
 * @param p (PWin*)
 * @param f (Frame*)
 * @param damage (Rect) device pixels
 * @return (void)
 */
static void show(PWin* p, Frame* f, Rect damage) {
    const Theme t    = chrome_theme(p->w);
    const u32 ground = pixel_of(t.bg);
    const bool dark  = (t.bg.r + t.bg.g + t.bg.b) / 3 < .5f;
    tell_activity(p->w, dark, false);
    if (pip_android_on()) {
        Surface* s = NULL;
        ANativeWindow_Buffer b;
        int ww, hh;
        window_size(&ww, &hh);
        pthread_mutex_lock(&g.lock);
        const f32 scale = g.dpr;
        pthread_mutex_unlock(&g.lock);
        if (ww > 0 && hh > 0)
            pip_placed((Rect){0, 0, (f32)ww / scale, (f32)hh / scale});
        const Rect small = pip_size();
        const f32 dpr    = small.w > 0 ? (f32)ww / small.w : scale;
        if (ww > 0 && hh > 0)
            s = surface_new(ww, hh);
        if (s)
            pip_picture(s, dpr);
        pthread_mutex_lock(&g.lock);
        if (s && g.window && ANativeWindow_lock(g.window, &b, NULL) == 0) {
            for (int y = 0; y < MIN(hh, b.height); y++) {
                u32* row = (u32*)b.bits + (size_t)y * (size_t)b.stride;
                copy_row(row, s->px + (size_t)y * (size_t)s->stride, MIN(ww, b.width));
            }
            g.fresh = false;
            g.posts++;
            ANativeWindow_unlockAndPost(g.window);
        }
        pthread_mutex_unlock(&g.lock);
        surface_free(s);
        tell_activity(p->w, dark, true);
        return;
    }
    pthread_mutex_lock(&g.lock);
    ANativeWindow_Buffer b;
    const int x0 = g.content.left, y0 = g.content.top;
    ARect r = {x0 + (int)damage.x, y0 + (int)damage.y, x0 + (int)(damage.x + damage.w),
               y0 + (int)(damage.y + damage.h)};
    if (g.window && ANativeWindow_lock(g.window, &b, g.fresh ? NULL : &r) == 0) {
        if (g.fresh)
            r = (ARect){0, 0, b.width, b.height};
        r = (ARect){MAX(r.left, 0), MAX(r.top, 0), MIN(r.right, b.width), MIN(r.bottom, b.height)};
        u32 around;
        copy_row(&around, &ground, 1);
        for (int y = r.top; y < r.bottom; y++) {
            u32* row = (u32*)b.bits + (size_t)y * (size_t)b.stride;
            int a = r.left, z = a;
            if (y >= y0 && y < y0 + f->s.h) {
                for (; a < MIN(x0, r.right); a++)
                    row[a] = around;
                z = MAX(a, MIN(r.right, x0 + f->s.w));
                copy_row(row + a, f->s.px + (size_t)(y - y0) * (size_t)f->s.stride + (a - x0),
                         z - a);
            }
            for (; z < r.right; z++)
                row[z] = around;
        }
        g.fresh = false;
        g.posts++;
        ANativeWindow_unlockAndPost(g.window);
    }
    pthread_mutex_unlock(&g.lock);
    tell_activity(p->w, dark, true);
}

/**
 * Change the state of a window: full screen, to the front, or out of the way.
 * @param p (PWin*)
 * @param s (WinState)
 * @param on (bool)
 * @return (void)
 */
static void set_state(PWin* p, WinState s, bool on) {
    if (s == WS_FULLSCREEN) {
        java_full_screen(on);
        pwin_state(p, false, on, false);
    } else if (s == WS_MINIMIZE)
        java_to_back();
    else if (s == WS_RAISE)
        bring_up(p->id);
}

/**
 * Tell what kind of text goes where the user types.
 * @param w (Win*)
 * @param place (const void**) what is typed into
 * @return (SoftKind)
 */
static SoftKind kind_of(Win* w, const void** place) {
    static const SoftKind kinds[] = {
        [PAGE_TYPES_LINES] = SOFT_LINES,      [PAGE_TYPES_TEXT] = SOFT_TEXT,
        [PAGE_TYPES_ADDRESS] = SOFT_ADDRESS,  [PAGE_TYPES_EMAIL] = SOFT_EMAIL,
        [PAGE_TYPES_PHONE] = SOFT_PHONE,      [PAGE_TYPES_NUMBER] = SOFT_NUMBER,
        [PAGE_TYPES_PASSWORD] = SOFT_PASSWORD};
    const Tab* t = win_tab(w);
    *place       = win_field(w);
    if (*place)
        return w->focus == FOCUS_ADDR ? SOFT_ADDRESS : SOFT_TEXT;
    if (!t || !t->page)
        return SOFT_LINES;
    const PageTypes types = page_typing_kind(t->page);
    Page* at              = page_with_focus(t->page);
    const Element* e      = at ? page_focused(at) : NULL;
    *place                = e ? (const void*)e : (const char*)t->page + types;
    return kinds[types];
}

/**
 * Give the keyboard a new text: what it knows of the old one is wrong now.
 * @param kind (SoftKind)
 * @return (void)
 */
static void soft_begin(SoftKind kind) {
    soft.was.n  = 0;
    soft.marked = false;
    java_keyboard(true, kind, ++soft.round);
}

/**
 * Have the keyboard on the screen while there is a place to type.
 * @param place (const void*) what is typed into
 * @param kind (SoftKind)
 * @param begin (bool) show it even when it is not there
 * @param reset (bool) the text it knows is no longer the one before the caret
 * @return (void)
 */
static void soft_show(const void* place, SoftKind kind, bool begin, bool reset) {
    if (!begin && !(soft.on && (reset || place != soft.place)))
        return;
    soft.on    = true;
    soft.place = place;
    soft_begin(kind);
}

/**
 * Hide the keyboard on the screen.
 * @return (void)
 */
static void soft_hide(void) {
    if (soft.on)
        java_keyboard(false, SOFT_TEXT, 0);
    soft.on = false;
}

/**
 * Follow the place where the user types: the keyboard comes when he taps into a field and goes when
 * he leaves it.
 * @param p (PWin*)
 * @param r (Rect) empty: nowhere
 * @param reset (bool) the focus has moved
 * @return (void)
 */
static void follow_caret(PWin* p, Rect r, bool reset) {
    if (p != shown() || ask_on(p->w) || app.in_page)
        return;
    if (rect_empty(r)) {
        soft_hide();
        return;
    }
    const void* place;
    const SoftKind kind = kind_of(p->w, &place);
    const bool fresh    = now_ms() - tapped < TAP_FRESH;
    tapped              = fresh ? -INFINITY : tapped;
    soft_show(place, kind, fresh, reset);
}

/**
 * Follow the field of a dialog of ours.
 * @param p (PWin*)
 * @return (void)
 */
static void follow_dialog(PWin* p) {
    static const char fields[2];
    bool secret;
    if (plat_menu_open())
        return;
    if (ask_on(p->w)) {
        if (ask_types(&secret))
            soft_show(&fields[secret], secret ? SOFT_PASSWORD : SOFT_ADDRESS,
                      soft.place != &fields[secret] || now_ms() - tapped < TAP_FRESH, false);
        else
            soft_hide();
        tapped = -INFINITY;
    } else if (soft.on && (soft.place == &fields[0] || soft.place == &fields[1]))
        follow_caret(p, typing_place(p->w), true);
}

/**
 * Press and release a key.
 * @param win (long)
 * @param evdev (int)
 * @return (void)
 */
static void press(long win, int evdev) {
    InEvent e = {.kind = IN_KEY, .win = win, .code = evdev, .down = true, .t = now_ms()};
    if (evdev == 28) {
        e.text     = str_dupz(S("\r"));
        e.plain[0] = '\r';
    }
    in_push(e);
    e.down = false;
    e.text = NULL;
    in_push(e);
}

/**
 * Type a text, whose ends of lines are presses of Return.
 * @param win (long)
 * @param s (Str)
 * @return (void)
 */
static void type(long win, Str s) {
    enum { EV_ENTER = 28 };

    while (s.n) {
        const ptrdiff_t end = str_find_ch(s, '\n');
        const Str line      = end < 0 ? s : str_sub(s, 0, (size_t)end);
        if (line.n)
            in_push((InEvent){.kind = IN_COMMIT, .win = win, .text = str_dupz(line)});
        if (end >= 0)
            press(win, EV_ENTER);
        s = end < 0 ? S("") : str_sub(s, (size_t)end + 1, s.n);
    }
}

/**
 * Do in the field what was done to the text of the keyboard.
 * @param win (long)
 * @param n (const Note*)
 * @return (void)
 */
static void typed(long win, const Note* n) {
    enum { EV_BACKSPACE = 14 };

    if (n->id != soft.round || !soft.on)
        return;
    const Str now      = str_c(n->text);
    const SoftChange c = soft_change(buf_str(&soft.was), now, (size_t)n->x, (size_t)n->y);
    const int drop     = c.drop + (n->down || soft.was.n || soft.marked ? 0 : 1);
    if (soft.marked && (drop || (!c.mark.n && !c.add.n)))
        in_push((InEvent){.kind = IN_MARK, .win = win, .text = str_dupz(S(""))});
    for (int i = 0; i < drop; i++)
        press(win, EV_BACKSPACE);
    type(win, c.add);
    if (c.mark.n)
        in_push((InEvent){.kind   = IN_MARK,
                          .win    = win,
                          .text   = str_dupz(c.mark),
                          .code   = (int)c.mark.n,
                          .clicks = (int)c.mark.n});
    soft.marked = c.mark.n > 0;
    Buf rest    = {0};
    buf_puts(&rest, str_sub(now, 0, now.n - c.mark.n));
    buf_free(&soft.was);
    soft.was = rest;
    if (!n->down || (soft.was.n > SOFT_LONG && !soft.marked)) {
        const void* place;
        PWin* p = pwin_find(win);
        if (p)
            soft_begin(kind_of(p->w, &place));
    }
}

/**
 * FingerSink: queue what the fingers mean for the window that shows.
 * @param ud (void*) its PWin
 * @param e (const FingerEvent*)
 * @return (void)
 */
static void on_finger(void* ud, const FingerEvent* e) {
    static const u8 kinds[] = {[FG_TOUCH] = IN_PAN,           [FG_HOLD] = IN_HOLD,
                               [FG_DRAG] = IN_HOLD_MOVE,      [FG_DROP] = IN_HOLD_END,
                               [FG_CANCEL] = IN_HOLD_OFF,     [FG_PAN] = IN_PAN,
                               [FG_PAN_END] = IN_PAN_END,     [FG_PINCH] = IN_PINCH,
                               [FG_PINCH_END] = IN_PINCH_END, [FG_GRAB] = IN_BUTTON};
    static bool grabs;
    PWin* p    = ud;
    InEvent in = {.win = p->id, .x = e->x, .y = e->y, .dx = e->dx, .dy = e->dy, .t = e->t};
    if (held_page)
        return;
    if (e->kind == FG_TOUCH)
        caught = in_gliding(p);
    if (e->kind == FG_GRAB) {
        in.kind = IN_MOVE;
        in_push(in);
        in.down = grabs = true;
    }
    if (e->kind == FG_TAP) {
        if (caught)
            return;
        tapped  = now_ms();
        in.kind = IN_MOVE;
        in_push(in);
        in.kind = IN_BUTTON;
        in.down = true;
        in_push(in);
        in.down = false;
        in_push(in);
        if (!rect_empty(p->w->g.area) &&
            (e->y < p->w->g.area.y || e->y >= p->w->g.area.y + p->w->g.area.h))
            in_push((InEvent){.kind = IN_LEAVE, .win = p->id});
        return;
    }
    in.kind = kinds[e->kind];
    if (grabs && in.kind >= IN_HOLD && in.kind <= IN_HOLD_OFF) {
        grabs   = e->kind == FG_DRAG;
        in.kind = grabs ? IN_MOVE : IN_BUTTON;
    }
    in_push(in);
}

/**
 * Tell in which directions a finger at a point may scroll, before it does.
 * @param p (PWin*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void ask_page(PWin* p, f32 x, f32 y) {
    const HitId h = chrome_hit(p->w, mirror_x(p->w, x), y);
    Tab* t        = win_tab(p->w);
    const Rect at = mirror_rect(p->w, p->w->g.page);
    fingers.pans  = FINGER_ACROSS | FINGER_ALONG;
    if (h.kind == H_PAGE && t && t->page && !app.in_page && !ask_open())
        fingers.pans = (u8)page_pans(t->page, x - at.x, y - at.y);
}

/**
 * Queue what a mouse does.
 * @param p (PWin*)
 * @param n (const Note*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void on_mouse(PWin* p, const Note* n, f32 x, f32 y) {
    static int held;
    InEvent in = {.kind = IN_MOVE, .win = p->id, .x = x, .y = y, .m = n->m, .t = n->t};
    if (n->code == AMOTION_EVENT_ACTION_SCROLL) {
        in.kind = IN_WHEEL;
        in.dx   = n->dx;
        in.dy   = n->dy;
    } else if (n->code == AMOTION_EVENT_ACTION_HOVER_EXIT)
        in.kind = IN_LEAVE;
    else if (n->code == AMOTION_EVENT_ACTION_DOWN || n->code == AMOTION_EVENT_ACTION_UP) {
        in.kind = IN_BUTTON;
        in.down = n->code == AMOTION_EVENT_ACTION_DOWN;
        if (in.down)
            held = n->id & AMOTION_EVENT_BUTTON_SECONDARY  ? 2
                   : n->id & AMOTION_EVENT_BUTTON_TERTIARY ? 1
                                                           : 0;
        in.code = held;
    } else if (n->code != AMOTION_EVENT_ACTION_MOVE && n->code != AMOTION_EVENT_ACTION_HOVER_MOVE)
        return;
    in_push(in);
}

/**
 * Return the number of a key as Linux has it.
 * @param n (const Note*)
 * @return (int) 0 when there is none
 */
static int evdev_of(const Note* n) {
    static const u8 letters[] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};

    static const struct {
        u8 key, evdev;
    } others[] = {
        {AKEYCODE_ENTER, 28},       {AKEYCODE_DEL, 14},         {AKEYCODE_FORWARD_DEL, 111},
        {AKEYCODE_TAB, 15},         {AKEYCODE_SPACE, 57},       {AKEYCODE_ESCAPE, 1},
        {AKEYCODE_DPAD_UP, 103},    {AKEYCODE_DPAD_DOWN, 108},  {AKEYCODE_DPAD_LEFT, 105},
        {AKEYCODE_DPAD_RIGHT, 106}, {AKEYCODE_DPAD_CENTER, 28}, {AKEYCODE_NUMPAD_ENTER, 28},
        {AKEYCODE_MOVE_HOME, 102},  {AKEYCODE_MOVE_END, 107},   {AKEYCODE_PAGE_UP, 104},
        {AKEYCODE_PAGE_DOWN, 109},  {AKEYCODE_SHIFT_LEFT, 42},  {AKEYCODE_SHIFT_RIGHT, 54},
        {AKEYCODE_CTRL_LEFT, 29},   {AKEYCODE_CTRL_RIGHT, 97},  {AKEYCODE_ALT_LEFT, 56},
        {AKEYCODE_META_LEFT, 125},  {AKEYCODE_META_RIGHT, 126}, {AKEYCODE_COMMA, 51},
        {AKEYCODE_PERIOD, 52},      {AKEYCODE_MINUS, 12},       {AKEYCODE_EQUALS, 13},
        {AKEYCODE_SLASH, 53},       {AKEYCODE_F5, 63}};

    if (n->id > 0 && n->id < 256)
        return n->id;
    if (n->code >= AKEYCODE_A && n->code <= AKEYCODE_Z)
        return letters[n->code - AKEYCODE_A];
    if (n->code >= AKEYCODE_0 && n->code <= AKEYCODE_9)
        return n->code == AKEYCODE_0 ? 11 : 1 + n->code - AKEYCODE_0;
    for (size_t i = 0; i < ARRAY_LEN(others); i++)
        if (others[i].key == n->code)
            return others[i].evdev;
    return 0;
}

/**
 * Queue a key.
 * @param win (long)
 * @param n (const Note*)
 * @return (void)
 */
static void on_key(long win, const Note* n) {
    InEvent in                                            = {.kind   = IN_KEY,
                                                             .win    = win,
                                                             .code   = evdev_of(n),
                                                             .down   = n->down,
                                                             .repeat = n->repeat,
                                                             .m      = n->m,
                                                             .t      = n->t};
    char text[5]                                          = "";
    text[n->types ? utf8_put(text, n->types) : 0]         = 0;
    in.plain[n->plain ? utf8_put(in.plain, n->plain) : 0] = 0;
    if (!strcmp(text, "\n"))
        text[0] = in.plain[0] = '\r';
    if (!in.code) {
        if (n->down && *text)
            in_push((InEvent){.kind = IN_COMMIT, .win = win, .text = str_dupz(str_c(text))});
        return;
    }
    if (n->down && !n->m.ctrl && !n->m.meta && *text)
        in.text = str_dupz(str_c(text));
    in_push(in);
}

/**
 * Do what a note asks for that is not about input.
 * @param n (Note*)
 * @return (void)
 */
static void on_change(Note* n) {
    KEEP_APP;
    switch (n->kind) {
    case NOTE_SIZE:
        fit();
        break;
    case NOTE_LOOK:
        app_enter(app_home());
        plat_apply_theme(app.prof.set.theme);
        break;
    case NOTE_OPEN: {
        Buf url = {0};
        app_enter(app_home());
        phone_sent(str_c(n->text), &url);
        if (url.n)
            in_push((InEvent){.kind = IN_OPEN, .code = OPEN_LINK, .text = str_dupz(buf_str(&url))});
        buf_free(&url);
        break;
    }
    case NOTE_STOP:
        app_enter(app_home());
        app_save_session();
        saving_again();
        break;
    case NOTE_LOW:
        EACH_APP(a) {
            app_enter(a);
            sleep_pressure(2);
        }
        break;
    case NOTE_PLAY:
        playing_key((PlayKey)n->code, n->t);
        break;
    default:
        break;
    }
}

/**
 * Follow one finger: tell the page, then the gesture recognizer unless the page took it.
 * @param p (PWin*)
 * @param n (const Note*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void finger_note(PWin* p, const Note* n, f32 x, f32 y) {
    const bool first = !fingers.n;
    const int phase  = n->code == FINGER_DOWN   ? TOUCH_START
                       : n->code == FINGER_MOVE ? TOUCH_MOVE
                       : n->code == FINGER_UP   ? TOUCH_END
                                                : TOUCH_CANCEL;
    int at           = -1;
    for (int i = 0; i < tips.n; i++)
        if (tips.p[i].id == n->id)
            at = i;
    if (phase == TOUCH_START && at < 0 && tips.n < TOUCH_MAX) {
        tips.p[tips.n++] = (TouchPoint){.id = n->id, .x = x, .y = y};
        at               = tips.n - 1;
    } else if (at >= 0) {
        tips.p[at].x = x;
        tips.p[at].y = y;
    }
    tips.phase   = phase;
    tips.changed = n->id;
    if (win_grips(p->w, phase, x, y))
        held_page = true;
    else if (tips.n)
        held_page |= win_touch(p->w, phase, n->id, x, y, &tips);
    if (phase == TOUCH_CANCEL)
        tips.n = 0;
    else if (phase == TOUCH_END && at >= 0)
        tips.p[at] = tips.p[--tips.n];
    fingers_touch(&fingers, (FingerAct)n->code, n->id, x, y, n->t, on_finger, p);
    if (!tips.n)
        held_page = false;
    if (first && n->code == FINGER_DOWN)
        ask_page(p, x, y);
}

/**
 * Turn a finger or a mouse on the small window into a press of its buttons.
 * @param n (const Note*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void pip_note(const Note* n, f32 x, f32 y) {
    PipMouse what = PIP_MOVE;
    if (n->kind == NOTE_MOUSE)
        what = n->code == AMOTION_EVENT_ACTION_DOWN   ? PIP_DOWN
               : n->code == AMOTION_EVENT_ACTION_UP   ? PIP_UP
               : n->code == AMOTION_EVENT_ACTION_MOVE ? PIP_DRAG
                                                      : PIP_MOVE;
    else
        what = n->code == FINGER_DOWN     ? PIP_DOWN
               : n->code == FINGER_UP     ? PIP_UP
               : n->code == FINGER_CANCEL ? PIP_LEAVE
                                          : PIP_DRAG;
    pip_mouse(what, x, y);
}

/**
 * Do what a note asks for.
 * @param n (Note*)
 * @return (void)
 */
static void take_note(Note* n) {
    PWin* p = shown();
    if (n->kind >= NOTE_SIZE && n->kind != NOTE_FOCUS && n->kind != NOTE_TYPED) {
        on_change(n);
        return;
    }
    pthread_mutex_lock(&g.lock);
    const f32 x = (n->x - (f32)g.content.left) / g.dpr, y = (n->y - (f32)g.content.top) / g.dpr;
    pthread_mutex_unlock(&g.lock);
    if (pip_android_on() && (n->kind == NOTE_FINGER || n->kind == NOTE_MOUSE)) {
        pip_note(n, x, y);
        return;
    }
    if (!p)
        return;
    if (n->kind == NOTE_FINGER)
        finger_note(p, n, x, y);
    else if (n->kind == NOTE_MOUSE)
        on_mouse(p, n, x, y);
    else if (n->kind == NOTE_KEY)
        on_key(p->id, n);
    else if (n->kind == NOTE_BACK)
        in_push((InEvent){.kind = IN_BACK, .win = p->id});
    else if (n->kind == NOTE_FOCUS)
        in_push((InEvent){.kind = IN_FOCUS, .win = p->id, .down = n->down});
    else
        typed(p->id, n);
}

/**
 * Take the notes that were left.
 * @return (bool) true: this display does not go away
 */
static bool pump(void) {
    eventfd_t rung;
    eventfd_read(bell, &rung);
    for (;;) {
        pthread_mutex_lock(&g.lock);
        const bool any = g.notes.n > 0;
        Note n         = any ? g.notes.p[0] : (Note){0};
        if (any)
            memmove(g.notes.p, g.notes.p + 1, --g.notes.n * sizeof n);
        pthread_mutex_unlock(&g.lock);
        if (!any)
            break;
        take_note(&n);
        free(n.text);
    }
    PWin* p = shown();
    if (p) {
        fingers_tick(&fingers, now_ms(), on_finger, p);
        follow_dialog(p);
    }
    services_android_pump();
    ax_android_pump();
    pip_android_pump();
    spell_android_pump();
    return true;
}

/**
 * Leave a media key for the browser.
 * @param key (int) PlayKey
 * @param v (f64) seconds: where to seek; 0 for the other keys
 * @return (void)
 */
void android_play_key(int key, f64 v) { leave((Note){.kind = NOTE_PLAY, .code = key, .t = v}); }

/**
 * Tell when a finger that rests becomes a long press.
 * @return (f64)
 */
static f64 due(void) {
    PWin* p = shown();
    return p ? fingers_tick(&fingers, now_ms(), on_finger, p) : INFINITY;
}

/**
 * Tell whether an activity is what we run in, and wait for the size of its surface.
 * @return (bool)
 */
static bool start(void) {
    enum { WAIT_MS = 3000, STEP_MS = 5 };

    app.touch = bell >= 0;
    for (int ms = 0; app.touch && ms < WAIT_MS; ms += STEP_MS) {
        pthread_mutex_lock(&g.lock);
        const bool known = g.window && g.content.bottom > g.content.top;
        pthread_mutex_unlock(&g.lock);
        if (known)
            break;
        os_sleep(STEP_MS);
    }
    return app.touch;
}

/**
 * Do nothing: the process ends.
 * @return (void)
 */
static void stop(void) {}

/**
 * Return what rings when there is a note.
 * @return (int)
 */
static int descriptor(void) { return bell; }

/**
 * Do nothing: the title of a page is not shown outside the window, not in the list of recent
 * programs either.
 * @param p (PWin*)
 * @param title (const char*)
 * @return (void)
 */
static void set_title(PWin* p, const char* title) {}

/**
 * Do nothing: there is no pointer to give a shape.
 * @param p (PWin*)
 * @param css (int)
 * @return (void)
 */
static void set_cursor(PWin* p, int css) {}

/**
 * Do nothing: the window fills the screen.
 * @param p (PWin*)
 * @return (void)
 */
static void drag_window(PWin* p) {}

/**
 * Do nothing: the same.
 * @param p (PWin*)
 * @param edges (int)
 * @return (void)
 */
static void resize_window(PWin* p, int edges) {}

/**
 * Put a text on the clipboard; there is none for what is only selected.
 * @param primary (bool)
 * @param text (Str)
 * @param secret (bool)
 * @return (void)
 */
static void own(bool primary, Str text, bool secret) {
    if (!primary)
        java_clip_write(text, secret);
}

/**
 * Leave the clipboard as it is.
 * @return (void)
 */
static void disown(void) {}

/**
 * Append the text of the clipboard.
 * @param primary (bool)
 * @param out (Buf*)
 * @return (bool)
 */
static bool read_clip(bool primary, Buf* out) { return !primary && java_clip_read(out); }

/**
 * Do nothing: a telephone does not beep at its user.
 * @return (void)
 */
static void beep(void) {}

/**
 * Tell whether the system is dark.
 * @return (int)
 */
static int is_dark(void) {
    pthread_mutex_lock(&g.lock);
    const bool dark = g.dark;
    pthread_mutex_unlock(&g.lock);
    return dark;
}

const Screen screen_android = {.name      = "android",
                               .pads      = android_pads,
                               .rumble    = android_rumble,
                               .start     = start,
                               .stop      = stop,
                               .fd        = descriptor,
                               .pump      = pump,
                               .due       = due,
                               .open      = open_window,
                               .close     = close_window,
                               .title     = set_title,
                               .cursor    = set_cursor,
                               .drag      = drag_window,
                               .resize    = resize_window,
                               .state     = set_state,
                               .frame     = get_frame,
                               .show      = show,
                               .own       = own,
                               .disown    = disown,
                               .read      = read_clip,
                               .caret     = follow_caret,
                               .beep      = beep,
                               .dark      = is_dark,
                               .share     = java_share,
                               .visit     = java_view,
                               .visitor   = java_viewer,
                               .downloads = java_downloads,
                               .landed    = java_scan_file};
