#include "internal.h"
#include "os.h"

#define FEW_THREADS 4
#define MAX_THREADS 8
#define STACK_BYTES (8u << 20)

struct ImgJob {
    ImgJob* next;
    Net* net;
    View* v;
    ImgRes* r;
    u64 owner;
    Buf body;
    Image* im;
    bool texture;
    int show_w, show_h;
    bool running, done, dropped, finishing;
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static ImgJob *head, *tail;
static int nthreads, nwaiting;

/**
 * Return a number for the site in the address bar above a document.
 * @param v (const View*)
 * @return (u64)
 */
u64 picture_owner(const View* v) {
    const Page* top = root_of(v->p);
    const Site* s   = (top->source ? top->source : top)->v->site;
    const u64 site  = s->opaque ? s->serial * 0x9E3779B97F4A7C15 : str_hash(s->ser);
    return (site ^ net_serial(v->b->net) * 0xD6E8FEB86659FD93) | 1;
}

/**
 * Free a job with the picture and bytes it still holds.
 * @param j (ImgJob*)
 * @return (void)
 */
static void job_free(ImgJob* j) {
    if (j->im)
        image_free(j->im);
    buf_free(&j->body);
    free(j);
}

/**
 * Tell whether a picture is on its way to an element outside the document.
 * @param r (const ImgRes*)
 * @return (bool)
 */
bool img_for_texture(const ImgRes* r) {
    for (size_t i = 0; i < r->waiting.n; i++)
        if (!r->waiting.p[i]->n.in_document)
            return true;
    return false;
}

/**
 * Leave its file with a picture that is partly transparent.
 * @param im (Image*)
 * @param body (Buf*) empty if it was taken
 * @return (void)
 */
void img_keep_file(Image* im, Buf* body) {
    const Surface* s = im->nframes == 1 ? im->frames[0].s : NULL;
    for (int y = 0; s && y < s->h; y++) {
        const u32* row = s->px + (size_t)y * (size_t)s->stride;
        u32 all        = UINT32_MAX;
        for (int x = 0; x < s->w; x++)
            all &= row[x];
        if (all >> 24 == 255)
            continue;
        im->file = *body;
        *body    = (Buf){0};
        return;
    }
}

/**
 * Decode the bytes of a job on any thread; its image stays NULL when they are no picture.
 * @param j (ImgJob*)
 * @return (void)
 */
static void work(ImgJob* j) {
    j->im = image_decode_for(buf_str(&j->body), j->owner, false);
    if (j->im)
        for (int i = 0; i < j->im->nframes; i++)
            if (j->im->frames[i].s)
                surface_freeze(j->im->frames[i].s);
    const char* type = j->im && !j->im->file.p ? image_sniff(buf_str(&j->body)) : NULL;
    if (type && !strcmp(type, "image/jpeg")) {
        j->im->file = j->body;
        j->body     = (Buf){0};
    } else if (type && j->texture) {
        img_keep_file(j->im, &j->body);
    }
    buf_free(&j->body);
}

/**
 * Scale the first frame of a decoded picture to the size it will be shown at, which the page may
 * only have learnt while it was decoded. The lock is not held.
 * @param j (ImgJob*)
 * @return (void)
 */
static void scale(ImgJob* j) {
    pthread_mutex_lock(&mu);
    const int w = j->show_w, h = j->show_h;
    pthread_mutex_unlock(&mu);
    if (w && j->im && j->im->nframes == 1 && j->im->frames[0].s)
        surface_prescale(j->im->frames[0].s, w, h);
}

/**
 * Tell a job at which size in device pixels its picture will be shown.
 * @param j (ImgJob*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void img_job_size(ImgJob* j, int w, int h) {
    pthread_mutex_lock(&mu);
    j->show_w = w;
    j->show_h = h;
    pthread_mutex_unlock(&mu);
}

/**
 * Ends when there is nothing left: a browser that is closed leaves no threads behind.
 * @param arg (void*)
 * @return (void*)
 */
static void* worker(void* arg) {
    UNUSED(arg);
    pthread_mutex_lock(&mu);
    for (ImgJob* j; (j = head);) {
        if (!(head = j->next))
            tail = NULL;
        nwaiting--;
        j->running = true;
        pthread_mutex_unlock(&mu);
        work(j);
        scale(j);
        pthread_mutex_lock(&mu);
        j->done = true;
        if (j->dropped)
            job_free(j);
        else
            net_nudge(j->net);
    }
    nthreads--;
    pthread_mutex_unlock(&mu);
    return NULL;
}

/**
 * Tell whether another thread helps.
 * @return (bool)
 */
static bool wants_thread(void) {
    if (nthreads < FEW_THREADS)
        return true;
    return nthreads < MAX_THREADS && nwaiting >= 2 * nthreads && nthreads < os_cpus() / 2;
}

/**
 * Takes the bytes.
 * @param v (View*)
 * @param r (ImgRes*)
 * @param body (Buf*)
 * @param texture (bool)
 * @return (void)
 */
void img_job_start(View* v, ImgRes* r, Buf* body, bool texture) {
    ImgJob* j = xcalloc(1, sizeof *j);
    *j        = (ImgJob){.net     = v->b->net,
                         .v       = v,
                         .r       = r,
                         .owner   = picture_owner(v),
                         .body    = *body,
                         .texture = texture};
    *body     = (Buf){0};
    r->job    = j;
    v->ndecode++;
    view_block(v, 1);
    vec_push(&v->b->img_jobs, j);
    img_job_measure(v, r);
    pthread_mutex_lock(&mu);
    if (tail)
        tail->next = j;
    else
        head = j;
    tail = j;
    nwaiting++;
    if (wants_thread() && os_thread(worker, NULL, STACK_BYTES))
        nthreads++;
    const bool alone = !nthreads;
    if (alone) {
        head = tail = NULL;
        nwaiting    = 0;
    }
    pthread_mutex_unlock(&mu);
    if (alone) {
        work(j);
        j->done = true;
        net_nudge(j->net);
    }
}

/**
 * Measure all pictures of a document that are still being decoded, after a layout.
 * @param v (View*)
 * @return (void)
 */
void img_jobs_measure(View* v) {
    for (size_t i = 0; i < v->b->img_jobs.n; i++)
        if (v->b->img_jobs.p[i]->v == v)
            img_job_measure(v, v->b->img_jobs.p[i]->r);
}

/**
 * Take a job off the browser's list and stop it from holding the load event back.
 * @param j (ImgJob*)
 * @return (void)
 */
static void unlist(ImgJob* j) {
    Browser* b = j->v->b;
    for (size_t i = 0; i < b->img_jobs.n; i++)
        if (b->img_jobs.p[i] == j) {
            vec_remove(&b->img_jobs, i);
            break;
        }
    j->v->ndecode--;
    view_block(j->v, -1);
    j->r->job = NULL;
}

/**
 * Abandon a job: free it now, or leave that to the thread or finisher that owns it.
 * @param j (ImgJob*)
 * @return (void)
 */
void img_job_drop(ImgJob* j) {
    if (j->finishing) {
        j->v->ndecode--;
        view_block(j->v, -1);
        j->r->job  = NULL;
        j->dropped = true;
        return;
    }
    unlist(j);
    pthread_mutex_lock(&mu);
    const bool mine = j->done || !j->running;
    if (!j->done && !j->running) {
        ImgJob **p = &head, *prev = NULL;
        while (*p != j) {
            prev = *p;
            p    = &prev->next;
        }
        *p = j->next;
        if (tail == j)
            tail = prev;
        nwaiting--;
    }
    j->dropped = true;
    pthread_mutex_unlock(&mu);
    if (mine)
        job_free(j);
}

/**
 * Hands over what is finished in an O(N) pass under one lock acquisition.
 * @param b (Browser*)
 * @return (bool)
 */
bool img_jobs_finish(Browser* b) {
    bool did           = false;
    VEC(ImgJob*) ready = {0};
    for (;;) {
        ready.n     = 0;
        size_t keep = 0;
        pthread_mutex_lock(&mu);
        for (size_t i = 0; i < b->img_jobs.n; i++) {
            ImgJob* j = b->img_jobs.p[i];
            if (j->done) {
                j->finishing = true;
                vec_push(&ready, j);
            } else
                b->img_jobs.p[keep++] = j;
        }
        b->img_jobs.n = keep;
        pthread_mutex_unlock(&mu);
        if (!ready.n)
            break;
        did = true;
        for (size_t i = 0; i < ready.n; i++) {
            ImgJob* j = ready.p[i];
            if (j->dropped) {
                job_free(j);
                continue;
            }
            View* v   = j->v;
            Image* im = j->im;
            j->im     = NULL;
            ImgRes* r = j->r;
            engine_task(b);
            v->ndecode--;
            r->job = NULL;
            job_free(j);
            img_decoded(v, r, im);
            view_block(v, -1);
        }
    }
    vec_free(&ready);
    return did;
}
