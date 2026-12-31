#include "sw_push.h"
#include <pthread.h>
#include <stdlib.h>
#include <stdatomic.h>

enum { SCRIPTS_MAX = 1000, SCRIPT_BYTES_MAX = 64 << 20 };

/**
 * Return a copy of a string that the caller frees.
 * @param s (Str)
 * @return (Str)
 */
Str sw_own(Str s) { return (Str){str_dupz(s), s.n}; }

/**
 * Free strings that sw_own made; empty ones are allowed.
 * @param all (Str* const*)
 * @param n (size_t)
 * @return (void)
 */
static void drop(Str* const* all, size_t n) {
    for (size_t i = 0; i < n; i++) {
        free((char*)all[i]->p);
        *all[i] = (Str){0};
    }
}

struct SwScripts {
    atomic_int refs;
    pthread_mutex_t mu;
    SwScriptVec s;
    size_t bytes;
    bool sealed;
};

/**
 * Make an empty set of scripts with one reference.
 * @return (SwScripts*)
 */
SwScripts* sw_scripts_new(void) {
    SwScripts* s = xcalloc(1, sizeof *s);
    s->refs      = 1;
    pthread_mutex_init(&s->mu, NULL);
    return s;
}

/**
 * Take a reference.
 * @param s (SwScripts*)
 * @return (SwScripts*)
 */
SwScripts* sw_scripts_ref(SwScripts* s) {
    atomic_fetch_add(&s->refs, 1);
    return s;
}

/**
 * Drop a reference; the last one, on any thread, frees the scripts.
 * @param s (SwScripts*)
 * @return (void)
 */
void sw_scripts_unref(SwScripts* s) {
    if (!s || atomic_fetch_sub(&s->refs, 1) != 1)
        return;
    for (size_t i = 0; i < s->s.n; i++) {
        free((char*)s->s.p[i].url.p);
        buf_free(&s->s.p[i].src);
    }
    vec_free(&s->s);
    pthread_mutex_destroy(&s->mu);
    free(s);
}

/**
 * Find a script by its address.
 * @param s (SwScripts*)
 * @param url (Str)
 * @param out (Buf*) gets a copy
 * @return (SwFound)
 */
SwFound sw_scripts_get(SwScripts* s, Str url, Buf* out) {
    pthread_mutex_lock(&s->mu);
    SwFound got = s->sealed ? SW_TOO_LATE : SW_MAY_ADD;
    for (size_t i = 0; i < s->s.n; i++)
        if (str_eq(s->s.p[i].url, url)) {
            buf_puts(out, buf_str(&s->s.p[i].src));
            got = SW_FOUND;
            break;
        }
    pthread_mutex_unlock(&s->mu);
    return got;
}

/**
 * Keep a script, unless there is one for the address or it would be too much.
 * @param s (SwScripts*)
 * @param url (Str)
 * @param src (Str)
 * @return (void)
 */
void sw_scripts_add(SwScripts* s, Str url, Str src) {
    pthread_mutex_lock(&s->mu);
    bool have = s->sealed || s->s.n >= SCRIPTS_MAX || s->bytes + src.n > SCRIPT_BYTES_MAX;
    for (size_t i = 0; i < s->s.n; i++)
        have |= str_eq(s->s.p[i].url, url);
    if (!have) {
        SwScript x = {.url = sw_own(url)};
        buf_puts(&x.src, src);
        vec_push(&s->s, x);
        s->bytes += src.n;
    }
    pthread_mutex_unlock(&s->mu);
}

/**
 * The version is installed: no script is added any more.
 * @param s (SwScripts*)
 * @return (void)
 */
void sw_scripts_seal(SwScripts* s) {
    pthread_mutex_lock(&s->mu);
    s->sealed = true;
    pthread_mutex_unlock(&s->mu);
}

/**
 * Return how many scripts there are.
 * @param s (SwScripts*)
 * @return (u32)
 */
u32 sw_scripts_count(SwScripts* s) {
    pthread_mutex_lock(&s->mu);
    u32 n = (u32)s->s.n;
    pthread_mutex_unlock(&s->mu);
    return n;
}

/**
 * Give a script by its place.
 * @param s (SwScripts*)
 * @param i (u32)
 * @param url (Str*) borrowed
 * @param src (Buf*) gets a copy
 * @return (bool)
 */
bool sw_scripts_at(SwScripts* s, u32 i, Str* url, Buf* src) {
    pthread_mutex_lock(&s->mu);
    bool ok = i < s->s.n;
    if (ok) {
        *url = s->s.p[i].url;
        buf_puts(src, buf_str(&s->s.p[i].src));
    }
    pthread_mutex_unlock(&s->mu);
    return ok;
}

/**
 * Free the strings of a copy of a registration.
 * @param n (SwNews*)
 * @return (void)
 */
void sw_news_free(SwNews* n) {
    drop((Str*[]){&n->scope}, 1);
    for (int i = 0; i < SW_PLACES; i++)
        drop((Str*[]){&n->at[i].url}, 1);
}

/**
 * Free the strings of what is told of a client.
 * @param c (SwClientInfo*)
 * @return (void)
 */
void sw_client_info_free(SwClientInfo* c) { drop((Str*[]){&c->id, &c->url}, 2); }

/**
 * Free the strings of a notification.
 * @param n (SwNote*)
 * @return (void)
 */
void sw_note_free(SwNote* n) {
    Str* all[] = {&n->title, &n->body, &n->tag, &n->lang, &n->icon, &n->image, &n->badge, &n->data};
    drop(all, ARRAY_LEN(all));
}

/**
 * Make a command for the host.
 * @param kind (SwCmdKind)
 * @return (SwCmd*)
 */
SwCmd* sw_cmd(SwCmdKind kind) {
    SwCmd* c = xcalloc(1, sizeof *c);
    c->kind  = kind;
    return c;
}

/**
 * Free a command that sw_cmd made.
 * @param p (void*)
 * @return (void)
 */
void sw_cmd_free(void* p) {
    SwCmd* c   = p;
    Str* all[] = {&c->a, &c->b, &c->key, &c->origin, &c->top, &c->client, &c->page};
    drop(all, ARRAY_LEN(all));
    web_inbox_unref(c->host);
    web_inbox_unref(c->reply);
    web_msg_free(c->msg);
    if (c->note)
        sw_note_free(c->note);
    free(c->note);
    free(c);
}

/**
 * Make a message of the host.
 * @param kind (SwTellKind)
 * @return (SwTell*)
 */
SwTell* sw_tell(SwTellKind kind) {
    SwTell* t = xcalloc(1, sizeof *t);
    t->kind   = kind;
    return t;
}

/**
 * Free a message that sw_tell made.
 * @param p (void*)
 * @return (void)
 */
void sw_tell_free(void* p) {
    SwTell* t = p;
    for (size_t i = 0; i < t->regs.n; i++)
        sw_news_free(&t->regs.p[i]);
    for (size_t i = 0; i < t->clients.n; i++)
        sw_client_info_free(&t->clients.p[i]);
    for (size_t i = 0; i < t->notes.n; i++)
        sw_note_free(&t->notes.p[i]);
    vec_free(&t->regs);
    vec_free(&t->clients);
    vec_free(&t->notes);
    for (size_t i = 0; i < t->tags.n; i++)
        free((char*)t->tags.p[i].p);
    vec_free(&t->tags);
    free(t->sub);
    drop((Str*[]){&t->text, &t->from.url, &t->origin}, 3);
    web_msg_free(t->msg);
    free(t);
}

/**
 * Make a message of a service worker for the host.
 * @param host (WebInbox*) borrowed
 * @param kind (SwUpKind)
 * @param version (u64)
 * @param event (u64)
 * @return (SwUp*)
 */
SwUp* sw_up(WebInbox* host, SwUpKind kind, u64 version, u64 event) {
    SwUp* u    = xcalloc(1, sizeof *u);
    u->kind    = kind;
    u->host    = web_inbox_ref(host);
    u->version = version;
    u->event   = event;
    return u;
}

/**
 * Free a message that sw_up made.
 * @param p (void*)
 * @return (void)
 */
void sw_up_free(void* p) {
    SwUp* u = p;
    web_inbox_unref(u->host);
    drop((Str*[]){&u->text, &u->url}, 2);
    headers_free(&u->h);
    buf_free(&u->data);
    free(u);
}

/**
 * Free an event.
 * @param p (void*)
 * @return (void)
 */
void sw_event_free(void* p) {
    SwEvent* e = p;
    if (!e->begun && e->host) {
        if (e->kind == SWE_FETCH)
            sw_up_send(sw_up(e->host, SWU_FALLBACK, e->version, e->id));
        sw_up_send(sw_up(e->host, SWU_OVER, e->version, e->id));
    }
    web_inbox_unref(e->host);
    sw_news_free(&e->self);
    sw_client_info_free(&e->client);
    arena_free(&e->ar);
    headers_free(&e->h);
    drop((Str*[]){&e->client_id, &e->result_id, &e->action, &e->from.url}, 4);
    sw_relay_drop(e->preload);
    web_msg_free(e->msg);
    buf_free(&e->data);
    sw_note_free(&e->note);
    free(e);
}
