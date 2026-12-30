#include "css_int.h"
#include "os.h"
#include <pthread.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PLAIN_MALLOC 1
#endif
#endif
#ifndef PLAIN_MALLOC
#define PLAIN_MALLOC 0
#endif

#define SLAB_BYTES ((size_t)128 << 10)
#define SLAB_STYLES ((SLAB_BYTES - sizeof(Slab)) / sizeof(ComputedStyle))

typedef struct Slab Slab;

struct Slab {
    Slab *next, *prev;
    void* free;
    u32 used, made;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Slab* g_room;

enum { TLS_BATCH = 32, TLS_CAP = 64 };

typedef struct TlsPool {
    void* head;
    u32 count;
    bool registered;
} TlsPool;

static _Thread_local TlsPool t_pool;
static pthread_key_t g_tls_key;
static pthread_once_t g_tls_once = PTHREAD_ONCE_INIT;

/**
 * Return the array of styles behind the header of a slab.
 * @param s (Slab*)
 * @return (ComputedStyle*)
 */
static ComputedStyle* slab_styles(Slab* s) { return (ComputedStyle*)(s + 1); }

/**
 * Put a slab at the front of the list of those with room.
 * @param s (Slab*)
 * @return (void)
 */
static void slab_link(Slab* s) {
    s->prev = NULL;
    s->next = g_room;
    if (g_room)
        g_room->prev = s;
    g_room = s;
}

/**
 * Take a slab out of the list of those with room.
 * @param s (Slab*)
 * @return (void)
 */
static void slab_unlink(Slab* s) {
    if (s->prev)
        s->prev->next = s->next;
    else
        g_room = s->next;
    if (s->next)
        s->next->prev = s->prev;
}

/**
 * Return a linked list of styles to the global slabs under one lock acquisition.
 * @param list (void*)
 * @return (void)
 */
static void pool_put_list(void* list) {
    Slab* dead = NULL;
    pthread_mutex_lock(&g_lock);
    while (list) {
        void* next = *(void**)list;
        Slab* s    = (Slab*)((uintptr_t)list & ~(uintptr_t)(SLAB_BYTES - 1));
        if (s->used == SLAB_STYLES)
            slab_link(s);
        *(void**)list = s->free;
        s->free       = list;
        if (--s->used == 0) {
            slab_unlink(s);
            s->next = dead;
            dead    = s;
        }
        list = next;
    }
    pthread_mutex_unlock(&g_lock);
    while (dead) {
        Slab* next = dead->next;
        os_block_free(dead);
        dead = next;
    }
}

/**
 * Release any cached styles when a thread exits.
 * @param p (void*)
 * @return (void)
 */
static void tls_destroy(void* p) {
    TlsPool* tp = p;
    if (tp->head) {
        pool_put_list(tp->head);
        tp->head  = NULL;
        tp->count = 0;
    }
}

/**
 * Create the pthread key used to flush thread-local style caches on exit.
 * @return (void)
 */
static void tls_key_init(void) { pthread_key_create(&g_tls_key, tls_destroy); }

/**
 * Ensure this thread's style cache is flushed when the thread exits.
 * @return (void)
 */
static void tls_register(void) {
    if (!t_pool.registered) {
        pthread_once(&g_tls_once, tls_key_init);
        pthread_setspecific(g_tls_key, &t_pool);
        t_pool.registered = true;
    }
}

/**
 * Refill the thread-local freelist from the global slabs and return one style.
 * @return (ComputedStyle*)
 */
static ComputedStyle* __attribute__((noinline)) pool_refill(void) {
    tls_register();
    ComputedStyle* first = NULL;
    void* head           = NULL;
    u32 n                = 0;
    pthread_mutex_lock(&g_lock);
    for (u32 i = 0; i < TLS_BATCH; i++) {
        Slab* s = g_room;
        if (!s) {
            s = os_block_new(SLAB_BYTES, SLAB_BYTES);
            if (!s)
                panic("out of memory");
            *s = (Slab){0};
            slab_link(s);
        }
        ComputedStyle* cs = s->free;
        if (cs)
            s->free = *(void**)cs;
        else
            cs = &slab_styles(s)[s->made++];
        if (++s->used == SLAB_STYLES)
            slab_unlink(s);
        if (!first)
            first = cs;
        else {
            *(void**)cs = head;
            head        = cs;
            n++;
        }
    }
    pthread_mutex_unlock(&g_lock);
    t_pool.head  = head;
    t_pool.count = n;
    return first;
}

/**
 * Return half of the thread-local freelist to the global slabs.
 * @return (void)
 */
static void __attribute__((noinline)) pool_drain(void) {
    tls_register();
    void* batch = t_pool.head;
    void* cur   = batch;
    for (u32 i = 1; i < TLS_BATCH; i++)
        cur = *(void**)cur;
    t_pool.head  = *(void**)cur;
    *(void**)cur = NULL;
    t_pool.count -= TLS_BATCH;
    pool_put_list(batch);
}

/**
 * Allocate an uninitialized style; style_pool_put gives it back.
 * @return (ComputedStyle*)
 */
ComputedStyle* style_pool_get(void) {
    if (PLAIN_MALLOC)
        return xmalloc(sizeof(ComputedStyle));
    if (t_pool.head) {
        ComputedStyle* cs = t_pool.head;
        t_pool.head       = *(void**)cs;
        t_pool.count--;
        return cs;
    }
    return pool_refill();
}

/**
 * Give back a style; the last one of a slab frees it.
 * @param cs (ComputedStyle*)
 * @return (void)
 */
void style_pool_put(ComputedStyle* cs) {
    if (PLAIN_MALLOC) {
        free(cs);
        return;
    }
    tls_register();
    *(void**)cs = t_pool.head;
    t_pool.head = cs;
    if (++t_pool.count >= TLS_CAP)
        pool_drain();
}
