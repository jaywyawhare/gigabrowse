#include "translate.h"
#include "net.h"
#include "spaces.h"
#include <stdio.h>

enum { LOOK_MS = 700, BUSY_MS = 5000, ANSWER_MS = 500, BODY_MOST = 64 << 10, CACHE_MOST = 4000 };

typedef struct Job Job;

typedef struct Sending {
    Job* job;
    Buf body;
    int status;
    bool failed;
} Sending;

struct Job {
    App* of;
    int tab;
    u32 doc;
    bool on, limited, stopped;
    char *service, *from, *to;
    Map done;
    VEC(char*) held;
    VEC(char*) wait;
    size_t at, cut, sent;
    Buf part, body;
    Sending* sending;
    int status;
    bool came, failed;
    f64 due;
};

static VEC(Job*) g_jobs;

/**
 * Ask the user to agree, in a dialog of the system.
 * @param w (Win*)
 * @param heading (const char*)
 * @param msg (Str)
 * @return (bool)
 */
static bool ask_dialog(Win* w, const char* heading, Str msg) {
    return plat_dialog(w, 1, heading, msg, S(""), NULL, NULL) != 0;
}

bool (*translate_ask)(Win* w, const char* heading, Str msg) = ask_dialog;

/**
 * Return the translation that a tab has or had.
 * @param t (const Tab*)
 * @return (Job*) or NULL
 */
static Job* job_of(const Tab* t) {
    for (size_t i = 0; t && i < g_jobs.n; i++)
        if (g_jobs.p[i]->of == app_now && g_jobs.p[i]->tab == t->id &&
            g_jobs.p[i]->doc == (t->page ? page_document_id(t->page) : 0))
            return g_jobs.p[i];
    return NULL;
}

/**
 * Tell whether a tab holds a page of the web whose text can be translated.
 * @param t (const Tab*) or NULL
 * @return (bool)
 */
bool translate_can(const Tab* t) {
    return t && t->page && !t->failed && !t->print && !t->reader && is_web_url(str_c(t->url)) &&
           !page_pdf(t->page, NULL);
}

/**
 * Tell whether a tab shows a translation, so that the command gives back the original.
 * @param t (const Tab*) or NULL
 * @return (bool)
 */
bool translate_shown(const Tab* t) {
    const Job* j = job_of(t);
    return j && j->on;
}

/**
 * Tell how the translation of a tab stands.
 * @param t (const Tab*) or NULL
 * @return (TrState)
 */
TrState translate_state(const Tab* t) {
    const Job* j = job_of(t);
    return !j || !j->on ? TR_IDLE : j->limited ? TR_LIMITED : TR_ON;
}

/**
 * Forget what waits to be sent.
 * @param j (Job*)
 * @return (void)
 */
static void drop_queue(Job* j) {
    if (j->sending)
        j->sending->job = NULL;
    j->sending = NULL;
    for (size_t i = 0; i < j->wait.n; i++)
        free(j->wait.p[i]);
    j->wait.n = j->at = j->cut = 0;
    j->part.n = j->body.n = 0;
    j->came = j->failed = false;
}

/**
 * Free a translation.
 * @param j (Job*)
 * @return (void)
 */
static void job_free(Job* j) {
    drop_queue(j);
    for (size_t i = 0; i < j->held.n; i++)
        free(j->held.p[i]);
    vec_free(&j->held);
    vec_free(&j->wait);
    map_free(&j->done);
    buf_free(&j->part);
    buf_free(&j->body);
    free(j->service);
    free(j->from);
    free(j->to);
    free(j);
}

/**
 * Have the process with the document of a tab do something with its text.
 * @param t (Tab*)
 * @param ask (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool tell_page(Tab* t, Str ask, Buf* out) {
    if (page_is_far(t->page)) {
        bool ok = false;
        PG(ok = page_host_wait(t->page, HOST_TRANSLATE, ask, false, ANSWER_MS, out));
        return ok;
    }
    PG(translate_page(t->page, ask, out));
    return true;
}

/**
 * Put into the page what is translated already.
 * @param j (Job*)
 * @param t (Tab*)
 * @param texts (const Str*)
 * @param n (u32)
 * @return (void)
 */
static void show(Job* j, Tab* t, const Str* texts, u32 n) {
    Buf ask = {0}, none = {0};
    Pack o   = {.out = &ask};
    u32 have = 0;
    for (u32 i = 0; i < n; i++)
        have += map_has(&j->done, texts[i]);
    if (have) {
        pack_u32(&o, TR_APPLY, TR__N - 1);
        pack_u32(&o, have, TR_TEXTS);
        for (u32 i = 0; i < n; i++) {
            Str from = texts[i], to = str_c(map_get(&j->done, from));
            if (!map_has(&j->done, from))
                continue;
            pack_text(&o, &from);
            pack_text(&o, &to);
        }
        tell_page(t, buf_str(&ask), &none);
    }
    buf_free(&ask);
    buf_free(&none);
}

/**
 * Tell whether two tags of languages are of the same language.
 * @param a (Str)
 * @param b (Str)
 * @return (bool)
 */
static bool same_language(Str a, Str b) {
    const ptrdiff_t i = str_find(a, S("-")), k = str_find(b, S("-"));
    return str_ieq(i < 0 ? a : str_sub(a, 0, (size_t)i), k < 0 ? b : str_sub(b, 0, (size_t)k));
}

/**
 * Tell whether a string can stand in a request as the tag of a language.
 * @param tag (Str)
 * @return (bool)
 */
static bool tag_ok(Str tag) {
    for (size_t i = 0; i < tag.n; i++)
        if (!((tag.p[i] | 32) >= 'a' && (tag.p[i] | 32) <= 'z') && tag.p[i] != '-')
            return false;
    return tag.n >= 2 && tag.n <= 11;
}

/**
 * Take the texts on the screen: show those that are translated, queue the others.
 * @param j (Job*)
 * @param t (Tab*)
 * @return (bool) false: the page is in the language asked for, or does not answer
 */
static bool look(Job* j, Tab* t) {
    Buf ask = {0}, got = {0};
    Arena mem = {0};
    pack_u32(&(Pack){.out = &ask}, TR_COLLECT, TR__N - 1);
    bool ok  = tell_page(t, buf_str(&ask), &got);
    Pack in  = {.in = buf_str(&got), .mem = &mem};
    Str lang = {0}, texts[TR_TEXTS];
    pack_text(&in, &lang);
    u32 n = pack_u32(&in, 0, TR_TEXTS);
    for (u32 i = 0; i < n && !in.bad; i++)
        pack_text(&in, &texts[i]);
    ok = ok && !in.bad;
    if (ok && !j->from) {
        j->from = str_dupz(tag_ok(lang) ? lang : S(""));
        ok      = !same_language(str_c(j->from), str_c(j->to));
    }
    if (ok) {
        show(j, t, texts, n);
        for (u32 i = 0; i < n && !j->stopped; i++)
            if (!map_has(&j->done, texts[i]) && texts[i].n <= TR_TEXT_MOST)
                vec_push(&j->wait, str_dupz(texts[i]));
    }
    buf_free(&ask);
    buf_free(&got);
    arena_free(&mem);
    return ok;
}

/**
 * Net callback: note the status.
 * @param ud (void*) Sending
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) { ((Sending*)ud)->status = r->status; }

/**
 * Net callback: keep the answer, as long as it is a reasonable one.
 * @param ud (void*) Sending
 * @param chunk (Str)
 * @return (void)
 */
static void on_data(void* ud, Str chunk) {
    Sending* s = ud;
    if (s->body.n + chunk.n > BODY_MOST)
        s->failed = true;
    else
        buf_puts(&s->body, chunk);
}

/**
 * Net callback: hand the answer to the translation, if it still waits for it. A request is never
 * cancelled, as its network may be gone by then.
 * @param ud (void*) Sending
 * @param error (const char*) NULL when all went well
 * @return (void)
 */
static void on_done(void* ud, const char* error) {
    Sending* s = ud;
    Job* j     = s->job;
    if (j) {
        j->sending = NULL;
        j->came    = true;
        j->failed  = s->failed || error != NULL;
        j->status  = s->status;
        j->body.n  = 0;
        buf_puts(&j->body, buf_str(&s->body));
        plat_wake();
    }
    buf_free(&s->body);
    free(s);
}

/**
 * Send the next piece of the text that waits.
 * @param j (Job*)
 * @param t (Tab*)
 * @return (void)
 */
static void send_next(Job* j, Tab* t) {
    const Str all  = str_c(j->wait.p[j->at]);
    const Str rest = str_sub(all, j->cut, all.n);
    const Str text = str_sub(rest, 0, translate_cut(rest, TR_PIECE_MOST));
    Buf url = {0}, body = {0};
    Headers h = {0};
    translate_request(str_c(j->service), text, str_c(j->from), str_c(j->to), &url, &body);
    if (body.n)
        headers_add(&h, S("content-type"), S("application/json"));
    NetFetch f      = {.method   = body.n ? S("POST") : S("GET"),
                       .url      = buf_str(&url),
                       .headers  = &h,
                       .body     = buf_str(&body),
                       .mode     = MODE_NO_CORS,
                       .cred     = CRED_OMIT,
                       .redirect = REDIR_ERROR,
                       .cache    = CACHE_NO_STORE,
                       .dest     = S(""),
                       .by_user  = true};
    Sending* s      = xcalloc(1, sizeof *s);
    NetCallbacks cb = {.ud = s, .headers = on_headers, .data = on_data, .done = on_done};
    Browser* b      = tab_browser(t);
    s->job          = j;
    j->cut          = j->cut + text.n;
    j->sent         = text.n;
    j->came         = false;
    j->sending      = s;
    if (!b || !net_fetch(browser_net(b), &f, &cb)) {
        if (j->sending == s)
            free(s);
        j->sending = NULL;
        j->came = j->failed = true;
    }
    headers_free(&h);
    buf_free(&url);
    buf_free(&body);
}

/**
 * Keep the translation of one whole text and put it into the page.
 * @param j (Job*)
 * @param t (Tab*)
 * @return (void)
 */
static void finish(Job* j, Tab* t) {
    const Str from = str_c(j->wait.p[j->at]);
    if (j->held.n < 2 * CACHE_MOST) {
        char* key = str_dupz(from);
        char* val = str_dupz(buf_str(&j->part));
        vec_push(&j->held, key);
        vec_push(&j->held, val);
        map_set(&j->done, str_c(key), val);
        show(j, t, &from, 1);
    }
    j->part.n = j->cut = 0;
    j->at++;
}

/**
 * Take the answer that has come.
 * @param j (Job*)
 * @param w (Win*)
 * @param t (Tab*)
 * @return (void)
 */
static void take(Job* j, Win* w, Tab* t) {
    Buf out         = {0};
    const TrGot got = j->failed
                          ? TR_FAILED
                          : translate_answer(str_c(j->service), j->status, buf_str(&j->body), &out);
    j->came         = false;
    if (got == TR_SAME)
        buf_puts(&out, str_sub(str_c(j->wait.p[j->at]), j->cut - j->sent, j->cut));
    if (got == TR_OK || got == TR_SAME) {
        if (j->part.n)
            buf_putc(&j->part, ' ');
        buf_puts(&j->part, buf_str(&out));
        if (j->cut >= strlen(j->wait.p[j->at]))
            finish(j, t);
        else
            while (j->wait.p[j->at][j->cut] == ' ')
                j->cut++;
    } else {
        drop_queue(j);
        j->limited = got == TR_LIMIT;
        j->stopped = true;
        j->on      = j->held.n > 0 || j->limited;
        win_toast(w,
                  got == TR_LIMIT
                      ? "The daily limit of the translation service is reached. Try again tomorrow."
                      : "The translation service did not answer as expected",
                  0);
    }
    buf_free(&out);
}

/**
 * Find the window that has the tab of a translation, among those of the App at work.
 * @param j (const Job*)
 * @param t (Tab**) set to the tab
 * @return (Win*) or NULL when the tab is gone or has another document
 */
static Win* window_of(const Job* j, Tab** t) {
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        for (size_t k = 0; k < w->tabs.n; k++)
            if ((*t = w->tabs.p[k])->id == j->tab)
                return (*t)->page && page_document_id((*t)->page) == j->doc ? w : NULL;
    }
    return NULL;
}

/**
 * Tell whether the App of a translation is still there.
 * @param a (const App*)
 * @return (bool)
 */
static bool lives(const App* a) {
    EACH_APP(x) {
        if (x == a)
            return true;
    }
    return false;
}

/**
 * Go on with one translation.
 * @param j (Job*)
 * @param now (f64)
 * @param keep (bool*) false: it is over and to be freed
 * @return (f64) when to come again
 */
static f64 step(Job* j, f64 now, bool* keep) {
    Tab* t = NULL;
    Win* w = lives(j->of) ? (app_enter(j->of), window_of(j, &t)) : NULL;
    *keep  = w != NULL;
    if (!w || !j->on)
        return INFINITY;
    if (j->sending)
        return INFINITY;
    if (j->came)
        take(j, w, t);
    const bool more = j->on && !j->stopped && !j->sending;
    if (more && j->at < j->wait.n)
        send_next(j, t);
    else if (more && win_tab(w) == t && now >= j->due) {
        drop_queue(j);
        j->due = now + LOOK_MS;
        if (!look(j, t))
            j->due = now + BUSY_MS;
        if (j->wait.n)
            return now;
    }
    return j->sending || !j->on || j->stopped || win_tab(w) != t ? INFINITY : j->due;
}

/**
 * Go on with the translations of all tabs.
 * @param now (f64)
 * @return (f64) when to come again; INFINITY when nothing is to do
 */
f64 translate_pump(f64 now) {
    KEEP_APP;
    f64 next = INFINITY;
    for (size_t i = g_jobs.n; i-- > 0;) {
        bool keep = true;
        next      = MIN(next, step(g_jobs.p[i], now, &keep));
        if (keep)
            continue;
        job_free(g_jobs.p[i]);
        vec_remove(&g_jobs, i);
    }
    return next;
}

/**
 * Forget all translations; pages stay as they are.
 * @return (void)
 */
void translate_end(void) {
    for (size_t i = 0; i < g_jobs.n; i++)
        job_free(g_jobs.p[i]);
    vec_free(&g_jobs);
}

/**
 * Make sure the user agrees that the text goes to the service: the first time for each service, and
 * every time in a private window.
 * @param w (Win*)
 * @return (bool)
 */
static bool agreed(Win* w) {
    Settings* set      = &app.prof.set;
    const Str service  = str_c(set->translate_url);
    const char* name   = service.n ? set->translate_url : translate_company_host;
    const char* stored = service.n ? set->translate_url : translate_default;
    const bool secret  = app.prof.incognito;
    if (!secret && !strcmp(set->translate_agreed, stored))
        return true;
    Buf msg = {0};
    buf_printf(&msg,
               tr("The text you see on this page, and text you scroll to, is sent to %s. Form "
                  "fields, passwords and frames are not sent."),
               name);
    if (!service.n)
        buf_printf(&msg, " %s",
                   tr("MyMemory keeps what it is sent for a long time and may pass it on to "
                      "its partners. Do not translate anything confidential."));
    if (secret)
        buf_printf(&msg, " %s", tr("This is a private window: you are asked every time."));
    const bool yes = translate_ask(w, "Translate this page?", buf_str(&msg));
    buf_free(&msg);
    if (yes && !secret) {
        snprintf(set->translate_agreed, sizeof set->translate_agreed, "%s", stored);
        profile_save_settings(&app.prof);
    }
    return yes;
}

/**
 * Give the tab in front its original text back, and send no more.
 * @param w (Win*)
 * @return (void)
 */
void translate_original(Win* w) {
    Tab* t = win_tab(w);
    Job* j = job_of(t);
    if (app.in_page || !j || !j->on)
        return;
    Buf ask = {0}, none = {0};
    drop_queue(j);
    j->on = j->limited = j->stopped = false;
    pack_u32(&(Pack){.out = &ask}, TR_RESTORE, TR__N - 1);
    tell_page(t, buf_str(&ask), &none);
    buf_free(&ask);
    buf_free(&none);
}

/**
 * Return the translation of the document in a tab, set up for the service and language of now.
 * @param t (const Tab*)
 * @param to (Str)
 * @return (Job*)
 */
static Job* job_for(const Tab* t, Str to) {
    Job* j = job_of(t);
    if (!j) {
        j  = xcalloc(1, sizeof *j);
        *j = (Job){.of = app_now, .tab = t->id, .doc = page_document_id(t->page)};
        vec_push(&g_jobs, j);
    }
    if (j->service && !strcmp(j->service, app.prof.set.translate_url) && str_eq(str_c(j->to), to))
        return j;
    drop_queue(j);
    for (size_t i = 0; i < j->held.n; i++)
        free(j->held.p[i]);
    j->held.n = 0;
    map_free(&j->done);
    free(j->service);
    free(j->to);
    free(j->from);
    j->service = str_dupz(str_c(app.prof.set.translate_url));
    j->to      = str_dupz(to);
    j->from    = NULL;
    return j;
}

/**
 * Translate the tab in front into the language of the browser, once the user agrees.
 * @param w (Win*)
 * @return (void)
 */
void translate_start(Win* w) {
    Tab* t = win_tab(w);
    if (app.in_page || !translate_can(t) || translate_state(t) == TR_ON)
        return;
    const int id  = t->id;
    const u32 doc = page_document_id(t->page);
    if (!agreed(w))
        return;
    t = win_tab(w);
    if (!t || t->id != id || !translate_can(t) || page_document_id(t->page) != doc)
        return;
    const Str to = str_c(words_language()->tag);
    Job* j       = job_for(t, to);
    j->on        = true;
    j->stopped = j->limited = false;
    j->due                  = now_ms() + LOOK_MS;
    if (!look(j, t)) {
        const bool same = j->from && same_language(str_c(j->from), to);
        j->on           = false;
        win_toast(w, same ? "This page is already in your language" : "The page has not answered",
                  0);
    }
    plat_wake();
}
