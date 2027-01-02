#include "far.h"
#include "far_media.h"
#include "livemedia.h"
#include "os.h"
#include <openssl/evp.h>
#include <pthread.h>

enum { LENT_MAX = 64, DEVICES_MOST = 32 };

typedef struct Lent {
    u64 token;
    u32 what;
    const Far* to;
    Net* net;
    LiveSource* s;
    u32 ear;
} Lent;

static struct {
    pthread_mutex_t lock;
    VEC(Lent*) all;
} g = {.lock = PTHREAD_MUTEX_INITIALIZER};

/**
 * Take a device back; its light goes out when nobody else has it. The lock is held.
 * @param l (Lent*)
 * @return (void)
 */
static void take_back(Lent* l) {
    if (l->s && l->ear)
        live_unlisten(l->s, l->ear);
    live_unref(l->s);
    l->s = NULL;
}

/**
 * Forget a device.
 * @param i (size_t)
 * @return (void)
 */
static void drop_at(size_t i) {
    take_back(g.all.p[i]);
    free(g.all.p[i]);
    vec_remove(&g.all, i);
}

/**
 * Listen to a device for a renderer. Runs on the thread that serves it.
 * @param token (u64)
 * @param l (const LiveListener*)
 * @param sound (bool*) it is a microphone
 * @return (bool) false: there is no such device, or somebody has it
 */
bool far_lent_take(u64 token, const LiveListener* l, bool* sound) {
    bool ok = false;
    pthread_mutex_lock(&g.lock);
    for (size_t i = 0; i < g.all.n; i++) {
        Lent* x = g.all.p[i];
        if (x->token != token || !x->s || x->ear)
            continue;
        *sound = live_kind(x->s) == MEDIA_AUDIO;
        x->ear = live_listen(x->s, l);
        ok     = true;
    }
    pthread_mutex_unlock(&g.lock);
    return ok;
}

/**
 * A renderer lets go of a device. Runs on the thread that serves it.
 * @param token (u64)
 * @return (void)
 */
void far_lent_end(u64 token) {
    pthread_mutex_lock(&g.lock);
    for (size_t i = g.all.n; i-- > 0;)
        if (g.all.p[i]->token == token) {
            net_nudge(g.all.p[i]->net);
            drop_at(i);
        }
    pthread_mutex_unlock(&g.lock);
}

/**
 * Take back what a page records.
 * @param f (const Far*)
 * @param what (u32) bits of Permission
 * @return (void)
 */
void far_record_end(const Far* f, u32 what) {
    pthread_mutex_lock(&g.lock);
    for (size_t i = g.all.n; i-- > 0;)
        if (g.all.p[i]->to == f && what >> g.all.p[i]->what & 1)
            drop_at(i);
    pthread_mutex_unlock(&g.lock);
}

/**
 * Add what a page of a tab records.
 * @param f (Far*)
 * @param ud (void*) u32: bits of Permission
 * @return (bool)
 */
static bool add_records(Far* f, void* ud) {
    *(u32*)ud |= f->records;
    return true;
}

/**
 * Tell the host what a tab records, with the frames in it.
 * @param p (Page*) any page of it
 * @return (void)
 */
void far_record_tell(Page* p) {
    Page* top = page_top(p);
    u32 all   = 0;
    if (top->frames.n || top->far)
        far_each(top, add_records, &all);
    if (top->h.capture)
        top->h.capture(top->h.ud, all);
}

/**
 * Tell the host what a page records when that has changed.
 * @param f (Far*)
 * @return (void)
 */
void far_record_look(Far* f) {
    u32 now = 0;
    pthread_mutex_lock(&g.lock);
    for (size_t i = 0; i < g.all.n; i++)
        if (g.all.p[i]->to == f)
            now |= 1u << g.all.p[i]->what;
    pthread_mutex_unlock(&g.lock);
    if (now == f->records)
        return;
    f->records = now;
    if (f->p->far == f)
        far_record_tell(f->p);
}

/**
 * Make the name that a renderer knows a device by.
 * @param f (const Far*)
 * @param id (const char*)
 * @param out (char[80])
 * @return (void)
 */
static void name_for(const Far* f, const char* id, char out[80]) {
    u8 sum[EVP_MAX_MD_SIZE];
    Buf b = {0};
    if (!id[0]) {
        out[0] = 0;
        return;
    }
    buf_put(&b, f->p->b->secret, sizeof f->p->b->secret);
    buf_puts(&b, page_origin(f->p));
    buf_putc(&b, 0);
    buf_puts(&b, str_c(id));
    EVP_Digest(b.p, b.n, sum, NULL, EVP_sha256(), NULL);
    for (int i = 0; i < 16; i++)
        snprintf(out + (ptrdiff_t)2 * i, 3, "%02x", sum[i]);
    buf_free(&b);
}

/**
 * Tell a page which cameras and microphones there are, by names made for its site; what they are
 * called only once the user has allowed the use of one.
 * @param f (Far*)
 * @param out (Buf*) CaptureDevices
 * @return (void)
 */
void far_devices_give(Far* f, Buf* out) {
    PageHost* h = far_host(f);
    CaptureDevice all[DEVICES_MOST];
    memset(all, 0, sizeof all);
    const int n = h->devices ? h->devices(h->ud, all, DEVICES_MOST) : 0;
    for (int i = 0; i < n && i < DEVICES_MOST; i++) {
        CaptureDevice d = all[i];
        memset(d.label, 0, sizeof d.label);
        name_for(f, all[i].id, d.id);
        if (d.output)
            far_media_output_named(d.id, all[i].id);
        if (h->permission &&
            far_permission(f, d.camera ? PERM_CAMERA : PERM_MICROPHONE) == PERM_ALLOW)
            memcpy(d.label, all[i].label, sizeof d.label);
        buf_put(out, &d, sizeof d);
    }
}

/**
 * Put the true name of a device into a wish.
 * @param f (Far*)
 * @param w (CaptureWish*)
 * @return (void)
 */
static void true_name(Far* f, CaptureWish* w) {
    PageHost* h = far_host(f);
    CaptureDevice all[DEVICES_MOST];
    char name[80];
    const int n = h->devices ? h->devices(h->ud, all, DEVICES_MOST) : 0;
    for (int i = 0; i < n && i < DEVICES_MOST; i++) {
        name_for(f, all[i].id, name);
        if (!all[i].output && all[i].camera == (w->what == PERM_CAMERA) &&
            !strcmp(name, w->device)) {
            memcpy(w->device, all[i].id, sizeof w->device);
            return;
        }
    }
    w->device[0] = 0;
}

/**
 * Open a device for a page that may use it.
 * @param f (Far*)
 * @param bytes (Str) a CaptureWish
 * @param out (Buf*) gets the number to ask for it with, then whether it makes sound
 * @return (bool)
 */
bool far_record_asked(Far* f, Str bytes, Buf* out) {
    PageHost* h = far_host(f);
    CaptureWish w;
    if (bytes.n != sizeof w || !h->record || !h->permission)
        return false;
    memcpy(&w, bytes.p, sizeof w);
    w.device[sizeof w.device - 1] = 0;
    w.w                           = CLAMP(w.w, 0, 16384);
    w.h                           = CLAMP(w.h, 0, 16384);
    w.fps                         = isfinite(w.fps) ? CLAMP(w.fps, 0, 1000) : 0;
    if ((w.what != PERM_CAMERA && w.what != PERM_MICROPHONE && w.what != PERM_SCREEN) ||
        g.all.n >= LENT_MAX || far_permission(f, w.what) != PERM_ALLOW)
        return false;
    if (w.what != PERM_SCREEN)
        true_name(f, &w);
    LiveSource* s = h->record(h->ud, &w);
    if (!s)
        return false;
    Lent* x = xcalloc(1, sizeof *x);
    *x      = (Lent){.what = w.what, .to = f, .net = f->p->b->net, .s = s};
    os_random(&x->token, sizeof x->token);
    const bool sound = live_kind(s) == MEDIA_AUDIO;
    buf_put(out, &x->token, sizeof x->token);
    buf_putc(out, sound);
    pthread_mutex_lock(&g.lock);
    vec_push(&g.all, x);
    pthread_mutex_unlock(&g.lock);
    far_record_look(f);
    far_media_calls(f->pr->media);
    return true;
}

/**
 * PageHost.devices in a renderer.
 * @param ud (void*) FarView
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
int far_devices(void* ud, CaptureDevice* out, int max) {
    Buf b = {0};
    far_child_ask(ud, (FmAsk){.what = FAR_DEVICES}, &b);
    const int n = MIN((int)(b.n / sizeof *out), max);
    if (n)
        memcpy(out, b.p, (size_t)n * sizeof *out);
    buf_free(&b);
    return n;
}

/**
 * PageHost.record in a renderer.
 * @param ud (void*) FarView
 * @param wish (const CaptureWish*)
 * @return (struct LiveSource*) or NULL
 */
struct LiveSource* far_record(void* ud, const CaptureWish* wish) {
    Buf b = {0};
    u64 token;
    LiveSource* s = NULL;
    const Str of  = str_n((const char*)wish, sizeof *wish);
    if (far_child_ask(ud, (FmAsk){.what = FAR_RECORD, .b = of}, &b) && b.n == sizeof token + 1) {
        memcpy(&token, b.p, sizeof token);
        s = far_media_device(token, b.p[sizeof token] != 0);
    }
    buf_free(&b);
    return s;
}
