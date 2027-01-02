#include "os.h"
#include "../../src/web/internal.h"
#include "../../src/web/range.h"
#include "../../src/web/fetch.h"
#include "authn.h"

#define FAKE_HOST "http://web-platform.test:8000"

typedef struct FakeTask {
    void (*fn)(Page* p, Element* e, void* ud);
    Element* e;
    void* ud;
    u32 gen;
} FakeTask;

struct NetRequest {
    Page* p;
    NetCallbacks cb;
    Str url, body;
    const char* type;
    int status;
    bool dead, module;
};

struct Page {
    JSRuntime* rt;
    const char* root;
    Web* web;
    Document* doc;
    HtmlParser* hp;
    Page *parent, *opener;
    Element* frame;
    VEC(Page*) kids;
    Url url;
    const char* ready;
    VEC(FakeTask) tasks;
    u32 gen;
    VEC(Element*) defer;
    VEC(NetRequest*) reqs;
    int waiting;
    bool parsed, loaded, opened, no_write, dead;
    Element* focus;
    DomPoint anchor, caret;
    f32 sx, sy;
    Str name, next;
    bool popup;
    VEC(struct {
        JSCloned* state;
        Str url;
    })
    hist;
    int at;
    void (*console)(Page* p, int level, Str text);
    void (*setup)(Page* p);
    void* ud;
    u32 serial;
    int nested, in_parser;
};

/**
 * Queue a task for the current document; pins e until the task has run.
 * @param p (Page*)
 * @param fn (void (*)(Page*, Element*, void*))
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_post(Page* p, void (*fn)(Page*, Element*, void*), Element* e, void* ud) {
    if (e)
        e->n.pins++;
    vec_push(&p->tasks, (FakeTask){fn, e, ud, p->gen});
}

/**
 * Return the MIME type for a file name extension.
 * @param path (Str)
 * @return (const char*)
 */
static const char* fake_type(Str path) {
    static const struct {
        const char *ext, *type;
    } t[] = {{".html", "text/html"},
             {".htm", "text/html"},
             {".js", "text/javascript"},
             {".mjs", "text/javascript"},
             {".json", "application/json"},
             {".css", "text/css"},
             {".svg", "image/svg+xml"},
             {".xhtml", "application/xhtml+xml"},
             {".xht", "application/xhtml+xml"},
             {".xml", "application/xml"},
             {".png", "image/png"},
             {".jpg", "image/jpeg"},
             {".gif", "image/gif"},
             {".txt", "text/plain"}};

    for (size_t i = 0; i < ARRAY_LEN(t); i++)
        if (str_ends(path, str_c(t[i].ext)))
            return t[i].type;
    return "application/octet-stream";
}

/**
 * Replace every occurrence of a text in b.
 * @param b (Buf*)
 * @param from (const char*)
 * @param to (const char*)
 * @return (void)
 */
static void fake_replace(Buf* b, const char* from, const char* to) {
    for (size_t at = 0; at < b->n;) {
        ptrdiff_t i = str_find(str_sub(buf_str(b), at, b->n), str_c(from));
        if (i < 0)
            return;
        Buf o = {0};
        buf_put(&o, b->p, at + (size_t)i);
        buf_puts(&o, str_c(to));
        size_t next = o.n, tail = at + (size_t)i + strlen(from);
        buf_put(&o, b->p + tail, b->n - tail);
        buf_free(b);
        *b = o;
        at = next;
    }
}

/**
 * x.window.html and x.any.html are generated around x.window.js and x.any.js, as wptserve does.
 * @param file (const char*)
 * @param path (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool fake_wrapper(const char* file, Str path, Buf* out) {
    size_t n = strlen(file);
    char js[2048];
    if (n > 2000 ||
        !(str_ends(str_c(file), S(".window.html")) || str_ends(str_c(file), S(".any.html"))))
        return false;
    snprintf(js, sizeof js, "%.*s.js", (int)n - 5, file);
    Buf src = {0};
    if (!file_read(js, &src))
        return false;
    buf_puts(out, S("<!doctype html>\n<meta charset=utf-8>\n"));
    if (str_ends(str_c(file), S(".any.html")))
        buf_puts(out, S("<script>self.GLOBAL = {isWindow: () => true, isWorker: () => false, "
                        "isShadowRealm: () => false};</script>\n"));
    buf_puts(out, S("<script src=\"/resources/testharness.js\"></script>\n<script "
                    "src=\"/resources/testharnessreport.js\"></script>\n"));
    for (Str s = buf_str(&src); s.n;) {
        ptrdiff_t e = str_find_ch(s, '\n');
        Str l       = e < 0 ? s : str_sub(s, 0, (size_t)e);
        if (!str_starts(l, S("//")))
            break;
        l = str_trim(str_sub(l, 2, l.n));
        if (str_starts(l, S("META: script=")))
            buf_printf(out, "<script src=\"" STR_FMT "\"></script>\n",
                       STR_ARG(str_sub(l, 13, l.n)));
        if (str_starts(l, S("META: title=")))
            buf_printf(out, "<title>" STR_FMT "</title>\n", STR_ARG(str_sub(l, 12, l.n)));
        s = e < 0 ? S("") : str_sub(s, (size_t)e + 1, s.n);
    }
    Str base = str_sub(path, 0, path.n - 5);
    for (size_t i = base.n; i-- > 0;)
        if (base.p[i] == '/') {
            base = str_sub(base, i + 1, base.n);
            break;
        }
    buf_printf(out, "<div id=log></div>\n<script src=\"" STR_FMT ".js\"></script>\n",
               STR_ARG(base));
    buf_free(&src);
    return true;
}

/**
 * Read a data:, blob: or file-backed URL into body; returns the HTTP status, 0 on failure.
 * @param p (Page*)
 * @param url (Str)
 * @param body (Buf*)
 * @param type (const char**)
 * @return (int)
 */
static int fake_get(Page* p, Str url, Buf* body, const char** type) {
    static char ct[128];
    *type = "text/plain";
    if (str_starts(url, S("data:"))) {
        ptrdiff_t c = str_find_ch(url, ',');
        if (c < 0)
            return 0;
        Str head = str_sub(url, 5, (size_t)c), data = str_sub(url, (size_t)c + 1, url.n);
        bool b64 = str_ends(head, S(";base64"));
        if (b64)
            head = str_sub(head, 0, head.n - 7);
        snprintf(ct, sizeof ct, STR_FMT, STR_ARG(head.n ? head : S("text/plain")));
        *type   = ct;
        Buf raw = {0};
        url_percent_decode(data, &raw);
        if (b64)
            web_base64_decode(buf_str(&raw), body);
        else
            buf_puts(body, buf_str(&raw));
        buf_free(&raw);
        return 200;
    }
    if (str_starts(url, S("blob:"))) {
        Buf t      = {0};
        bool there = web_blob_url_get(url, body, &t);
        snprintf(ct, sizeof ct, STR_FMT, STR_ARG(buf_str(&t)));
        *type = ct;
        buf_free(&t);
        return there ? 200 : 0;
    }
    Url u;
    if (!url_parse(url, NULL, &u))
        return 0;
    int status = 404;
    Buf path   = {0};
    if (str_starts(u.scheme, S("http"))) {
        buf_puts(&path, str_c(p->root));
        url_percent_decode(u.path, &path);
        buf_putc(&path, 0);
        if (strstr(path.p, "/resources/testharnessreport.js")) {
            buf_puts(body, S("if (window.__report) { setup({output: false}); "
                             "add_completion_callback(__report); }"));
            *type  = "text/javascript";
            status = 200;
        } else if (!strstr(path.p, "/..") && os_readable(path.p) && file_read(path.p, body)) {
            status = 200;
            *type  = fake_type(str_c(path.p));
            if (strstr(path.p, ".sub.")) {
                static const char* const subs[][2] = {
                    {"{{host}}", "web-platform.test"},
                    {"{{ports[http][0]}}", "8000"},
                    {"{{ports[http][1]}}", "8001"},
                    {"{{ports[https][0]}}", "8443"},
                    {"{{domains[www]}}", "www.web-platform.test"},
                    {"{{domains[www1]}}", "www1.web-platform.test"},
                    {"{{hosts[alt][]}}", "not-web-platform.test"}};
                for (size_t i = 0; i < ARRAY_LEN(subs); i++)
                    fake_replace(body, subs[i][0], subs[i][1]);
                char scheme[32], loc[1024];
                snprintf(scheme, sizeof scheme, STR_FMT, STR_ARG(u.scheme));
                snprintf(loc, sizeof loc, STR_FMT, STR_ARG(u.path));
                fake_replace(body, "{{location[scheme]}}", scheme);
                fake_replace(body, "{{location[path]}}", loc);
            }
            Buf hf = {0}, h = {0};
            buf_printf(&hf, "%s.headers", path.p);
            buf_putc(&hf, 0);
            if (os_readable(hf.p) && file_read(hf.p, &h)) {
                ptrdiff_t at = str_find(buf_str(&h), S("ontent-"));
                if (at >= 0) {
                    Str l = str_sub(buf_str(&h), (size_t)at, h.n);
                    if (str_starts(l, S("ontent-Type:")) || str_starts(l, S("ontent-type:"))) {
                        ptrdiff_t e = str_find_ch(l, '\n');
                        snprintf(ct, sizeof ct, STR_FMT,
                                 STR_ARG(str_trim(str_sub(l, 12, e < 0 ? l.n : (size_t)e))));
                        *type = ct;
                    }
                }
            }
            buf_free(&hf);
            buf_free(&h);
        } else if (fake_wrapper(path.p, str_c(path.p), body)) {
            status = 200;
            *type  = "text/html";
        }
    }
    buf_free(&path);
    url_free(&u);
    return status;
}

/**
 * Remove a request from its page and free it.
 * @param r (NetRequest*)
 * @return (void)
 */
static void fake_req_free(NetRequest* r) {
    for (size_t i = 0; i < r->p->reqs.n; i++)
        if (r->p->reqs.p[i] == r) {
            vec_remove(&r->p->reqs, i);
            break;
        }
    free((char*)r->url.p);
    free((char*)r->body.p);
    free(r);
}

/**
 * Deliver the answer of the request at ud, unless it is gone, and free it.
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_req_run(Page* p, Element* e, void* ud) {
    NetRequest* r = NULL;
    for (size_t i = 0; i < p->reqs.n; i++)
        if (p->reqs.p[i] == ud)
            r = ud;
    if (!r)
        return;
    p->waiting--;
    NetResponse res = {.status = r->status, .raw_status = r->status};
    url_parse(r->url, NULL, &res.url);
    headers_add(&res.headers, S("content-type"), str_c(r->type));
    if (r->status && r->cb.headers)
        r->cb.headers(r->cb.ud, &res);
    if (r->status && !r->dead && r->body.n && r->cb.data)
        r->cb.data(r->cb.ud, r->body);
    if (!r->dead && r->cb.done)
        r->cb.done(r->cb.ud, r->status ? NULL : "connect: refused");
    url_free(&res.url);
    headers_free(&res.headers);
    free((char*)r->type);
    fake_req_free(r);
}

/**
 * Answer a request from the test files, in a later task.
 * @param p (Page*)
 * @param who (const CspWorker*) not looked at
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* page_fetch_for(Page* p, const CspWorker* who, const NetFetch* f,
                           const NetCallbacks* cb) {
    UNUSED(who);
    NetRequest* r = xcalloc(1, sizeof *r);
    Buf b         = {0};
    const char* type;
    r->p      = p;
    r->cb     = *cb;
    r->module = str_eq(f->dest, S("script"));
    r->url    = (Str){str_dupz(f->url), f->url.n};
    r->status = fake_get(p, f->url, &b, &type);
    r->type   = str_dupz(str_c(type));
    r->body   = buf_str(&b);
    vec_push(&p->reqs, r);
    p->waiting++;
    fake_post(p, fake_req_run, NULL, r);
    return r;
}

/**
 * Drop the callbacks of a request; its task frees it.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @return (void)
 */
void page_fetch_cancel(Page* p, NetRequest* r) {
    for (size_t i = 0; i < p->reqs.n; i++)
        if (p->reqs.p[i] == r) {
            memset(&r->cb, 0, sizeof r->cb);
            r->dead = true;
        }
}

/**
 * Block until a request is over.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @param timeout_ms (f64)
 * @return (bool)
 */
bool page_fetch_wait(Page* p, NetRequest* r, f64 timeout_ms) {
    return net_wait(browser_net(page_browser(p)), r, timeout_ms);
}

/**
 * Do nothing: all of a body is there at once.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @param n (ptrdiff_t)
 * @return (void)
 */
void page_fetch_unread(Page* p, NetRequest* r, ptrdiff_t n) {
    UNUSED(p);
    UNUSED(r);
    UNUSED(n);
}

/**
 * Do nothing: there is no layout.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_control_text_changed(Page* p, Element* e) {}

/**
 * Return the element itself.
 * @param p (Page*)
 * @param e (Element*)
 * @return (Element*)
 */
Element* page_focus_target(Page* p, Element* e) { return e; }

/**
 * Return an empty address: no page is that of an extension.
 * @param p (Page*)
 * @return (const Url*)
 */
const Url* page_url(Page* p) {
    static const Url none;
    return &none;
}

/**
 * Return 0: no web fonts here.
 * @param p (Page*)
 * @param id (u32)
 * @return (int)
 */
int page_font_state(Page* p, u32 id) { return 0; }

/**
 * Do nothing: there is no printer.
 * @param p (Page*)
 * @return (void)
 */
void page_print(Page* p) {}

/**
 * Do nothing: no web fonts here.
 * @param p (Page*)
 * @param id (u32)
 * @return (void)
 */
void page_font_load(Page* p, u32 id) {}

/**
 * Do nothing: there is no layout.
 * @param p (Page*)
 * @param e (Element*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_element(Page* p, Element* e, f32 x, f32 y, bool smooth) {}

/**
 * Remember the scroll position without clamping it.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_to(Page* p, f32 x, f32 y, bool smooth) {
    p->sx = x;
    p->sy = y;
}

/**
 * Scroll the page: a step of it ends where it says; of an element, do nothing.
 * @param p (Page*)
 * @param e (Element*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_step(Page* p, Element* e, f32 x, f32 y, bool smooth) {
    if (!e)
        page_scroll_to(p, x, y, smooth);
}

/**
 * Do nothing: there is no style engine.
 * @param p (Page*)
 * @param scope (Node*)
 * @param sheets (Sheet* const*)
 * @param n (int)
 * @return (void)
 */
void page_set_adopted_sheets(Page* p, Node* scope, Sheet* const* sheets, int n) {}

/**
 * Return 0: no style sheets here.
 * @param p (Page*)
 * @param scope (Node*)
 * @param out (Sheet**)
 * @param cap (int)
 * @return (int)
 */
int page_adopted_sheets(Page* p, Node* scope, Sheet** out, int cap) { return 0; }

/**
 * Return NULL: no style sheets here.
 * @param p (Page*)
 * @param owner (Element*)
 * @return (Sheet*)
 */
Sheet* page_sheet_of(Page* p, Element* owner) { return NULL; }

/**
 * Return NULL: no style sheets here.
 * @param p (Page*)
 * @param s (Sheet*)
 * @return (Element*)
 */
Element* page_sheet_owner(Page* p, Sheet* s) { return NULL; }

/**
 * Return 0: no style sheets here.
 * @param p (Page*)
 * @param scope (Node*)
 * @param out (Sheet**)
 * @param cap (int)
 * @return (int)
 */
int page_sheets(Page* p, Node* scope, Sheet** out, int cap) { return 0; }

/**
 * Do nothing: there is no style engine.
 * @param p (Page*)
 * @param scope (Node*)
 * @return (void)
 */
void page_sheets_changed(Page* p, Node* scope) {}

/**
 * Do nothing: there is no screen.
 * @param p (Page*)
 * @param control (Element*)
 * @return (void)
 */
void page_show_picker(Page* p, Element* control) {}

/**
 * Ignore a form submission.
 * @param p (Page*)
 * @param method (Str)
 * @param url (Str)
 * @param content_type (Str)
 * @param body (Str)
 * @param target (Str)
 * @param noopener (bool)
 * @param noreferrer (bool)
 * @return (void)
 */
void page_submit_rel(Page* p, Str method, Str url, Str content_type, Str body, Str target,
                     bool noopener, bool noreferrer) {}

/**
 * Ignore a form submission.
 * @param p (Page*)
 * @param method (Str)
 * @param url (Str)
 * @param content_type (Str)
 * @param body (Str)
 * @param target (Str)
 * @param how (u32)
 * @return (void)
 */
void page_submit_how(Page* p, Str method, Str url, Str content_type, Str body, Str target,
                     u32 how) {}

/**
 * Allow every navigation.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @return (bool)
 */
bool page_may_navigate(Page* p, Page* from, Str url) { return true; }

/**
 * Return false: every page loads completely.
 * @param p (Page*)
 * @return (bool)
 */
bool page_incomplete(Page* p) { return false; }

/**
 * Return false: every page counts as visible.
 * @param p (Page*)
 * @return (bool)
 */
bool page_hidden(Page* p) { return false; }

/**
 * Return false: every page counts as visible.
 * @param p (Page*)
 * @return (bool)
 */
bool page_rests(Page* p) { return false; }

/**
 * Tell that no page keeps the pace of its timers.
 * @param p (Page*)
 * @return (bool)
 */
bool page_keeps_pace(Page* p) { return false; }

/**
 * Do nothing: there is no style engine.
 * @param p (Page*)
 * @return (void)
 */
void page_update_style(Page* p) {}

/**
 * Return a viewport of 800 by 600; each pointer may be NULL.
 * @param p (Page*)
 * @param w (f32*)
 * @param h (f32*)
 * @param dpr (f32*)
 * @return (void)
 */
void page_viewport(Page* p, f32* w, f32* h, f32* dpr) {
    if (w)
        *w = 800;
    if (h)
        *h = 600;
    if (dpr)
        *dpr = 1;
}

/**
 * Hide nothing: scripts see true values.
 * @param p (Page*)
 * @return (u64)
 */
u64 page_mask(Page* p) { return 0; }

/**
 * Hash names with nothing.
 * @param p (Page*)
 * @param out (Buf*)
 * @return (void)
 */
void page_salt(Page* p, Buf* out) {}

/**
 * Return the size of a window without a frame.
 * @param p (Page*)
 * @return (Point)
 */
Point page_outer(Page* p) { return (Point){800, 600}; }

/**
 * Return the size of a screen that the window fills.
 * @param p (Page*)
 * @return (Point)
 */
Point page_screen(Page* p) { return (Point){800, 600}; }

/**
 * Tell that no page is isolated.
 * @param p (Page*)
 * @return (bool)
 */
bool page_isolated(Page* p) { return false; }

/**
 * Tell that every page may have what it likes of others.
 * @param p (const Page*)
 * @return (EmbedMode)
 */
EmbedMode page_embeds(const Page* p) { return EMBED_ALL; }

/**
 * Tell that no page is in an <iframe credentialless>.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_bare(const Page* p) { return false; }

/**
 * Tell that no page is in a tab of its own.
 * @param p (Page*)
 * @return (bool)
 */
bool page_apart(Page* p) { return false; }

/**
 * Tell whether a MIME type is a JavaScript type.
 * @param t (Str)
 * @return (bool)
 */
static bool fake_js_type(Str t) {
    static const char* const js[] = {"application/ecmascript",
                                     "application/javascript",
                                     "application/x-ecmascript",
                                     "application/x-javascript",
                                     "text/ecmascript",
                                     "text/javascript",
                                     "text/javascript1.0",
                                     "text/javascript1.1",
                                     "text/javascript1.2",
                                     "text/javascript1.3",
                                     "text/javascript1.4",
                                     "text/javascript1.5",
                                     "text/jscript",
                                     "text/livescript",
                                     "text/x-ecmascript",
                                     "text/x-javascript"};
    for (size_t i = 0; i < ARRAY_LEN(js); i++)
        if (str_ieq(t, str_c(js[i])))
            return true;
    return false;
}

/**
 * Tell whether a script element is a module script.
 * @param e (Element*)
 * @return (bool)
 */
static bool fake_is_module(Element* e) { return str_ieq(str_trim(el_get(e, A_type)), S("module")); }

/**
 * Run a classic or module script element; ud set forbids document.write().
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_script_run(Page* p, Element* e, void* ud) {
    Str src = el_get(e, A_src);
    Buf b   = {0};
    Arena a = {0};
    if (!src.p && e->ns == NS_SVG)
        src = el_has(e, A_href) ? el_get(e, A_href) : el_get(e, A_xlink_href);
    bool module = fake_is_module(e), old = p->no_write;
    if (ud)
        p->no_write = true;
    if (src.p) {
        const char* type;
        Str u = src.n ? url_resolve(&a, p->doc->base_url, src) : (Str){0};
        if (!u.p || fake_get(p, u, &b, &type) != 200)
            web_dispatch_simple(p->web, &e->n, S("error"), (EventInit){0});
        else if (module && !fake_js_type(str_trim(str_sub(str_c(type), 0, strcspn(type, ";")))))
            web_dispatch_simple(p->web, &e->n, S("error"), (EventInit){0});
        else if (module)
            web_run_module(p->web, buf_str(&b), u, e);
        else {
            u32 gen = p->gen;
            web_run_script(p->web, buf_str(&b), u, 1, e);
            if (gen == p->gen)
                web_dispatch_simple(p->web, &e->n, S("load"), (EventInit){0});
        }
    } else {
        for (Node* n = e->n.first; n; n = n->next)
            if (is_text(n))
                buf_puts(&b, buf_str(&as_text(n)->data));
        if (module)
            web_run_module(p->web, buf_str(&b), p->doc->url, e);
        else {
            int line = p->hp && e->n.parser_inserted ? html_parser_line(p->hp) : 1;
            for (size_t i = 0; i < b.n; i++)
                line -= b.p[i] == '\n';
            web_run_script(p->web, buf_str(&b), p->doc->url, MAX(line, 1), e);
        }
    }
    p->no_write = old;
    buf_free(&b);
    arena_free(&a);
}

/**
 * Run a script element from a task.
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_async_script(Page* p, Element* e, void* ud) {
    p->waiting--;
    fake_script_run(p, e, ud);
}

/**
 * Prepare a script element (HTML standard) and run it now or queue it.
 * @param p (Page*)
 * @param e (Element*)
 * @param parser (bool)
 * @param force_async (bool)
 * @return (void)
 */
static void fake_prepare(Page* p, Element* e, bool parser, bool force_async) {
    bool svg = e->ns == NS_SVG;
    if (parser)
        e->n.parser_inserted = 0;
    if (e->n.already_started || !e->n.in_document || !p->web)
        return;
    bool src  = el_has(e, A_src) || (svg && (el_has(e, A_href) || el_has(e, A_xlink_href))),
         text = false;
    for (Node* n = e->n.first; n; n = n->next)
        text |= is_text(n) && as_text(n)->data.n;
    if (!src && !text)
        return;
    Str t = el_get(e, A_type), lang = el_get(e, ATOM("language"));
    bool map = str_ieq(str_trim(t), S("importmap")), module = fake_is_module(e);
    char of_lang[64];
    if (!t.p && lang.n)
        t = str_n(of_lang, (size_t)snprintf(of_lang, sizeof of_lang, "text/%.*s",
                                            (int)MIN(lang.n, 50), lang.p));
    if (t.n && !fake_js_type(str_trim(t)) && !map && !module)
        return;
    e->n.already_started = 1;
    e->n.parser_inserted = parser;
    if (!module && !map && !svg && el_has(e, A_nomodule))
        return;
    Attr *on = el_attr(e, ATOM("event")), *whose = el_attr(e, A_for);
    if (!module && !map && !svg && on && whose &&
        !(str_ieq(str_trim(whose->value), S("window")) &&
          (str_ieq(str_trim(on->value), S("onload")) ||
           str_ieq(str_trim(on->value), S("onload()")))))
        return;
    if (map) {
        Buf b = {0};
        for (Node* n = e->n.first; n; n = n->next)
            if (is_text(n))
                buf_puts(&b, buf_str(&as_text(n)->data));
        web_set_import_map(p->web, buf_str(&b));
        buf_free(&b);
        return;
    }
    bool async = el_has(e, A_async) || (!parser && force_async);
    if ((src || module) && (async || !parser)) {
        p->waiting++;
        fake_post(p, fake_async_script, e, p);
    } else if (parser && (module || (src && el_has(e, A_defer)))) {
        e->n.pins++;
        vec_push(&p->defer, e);
    } else
        fake_script_run(p, e, NULL);
}

/**
 * Prepare a script element that a script inserted.
 * @param p (Page*)
 * @param e (Element*)
 * @param force_async (bool)
 * @return (void)
 */
void page_prepare_script(Page* p, Element* e, bool force_async) {
    fake_prepare(p, e, false, force_async);
}

/**
 * Run a script the parser has finished, never pausing it (HtmlParserHooks.script).
 * @param ud (void*)
 * @param e (Element*)
 * @return (bool)
 */
static bool fake_on_script(void* ud, Element* e) {
    Page* p = ud;
    p->in_parser++;
    web_microtasks(p->web);
    fake_prepare(p, e, true, false);
    p->in_parser--;
    return false;
}

/**
 * Set the form owner of a parsed control (HtmlParserHooks.form_owner).
 * @param ud (void*)
 * @param c (Element*)
 * @param f (Element*)
 * @return (void)
 */
static void fake_on_form(void* ud, Element* c, Element* f) {
    web_set_form_owner(((Page*)ud)->web, c, f);
}

static void fake_begin(Page* p, Str url, bool html);
static void fake_parse(Page* p, Str text, const char* type);
static void fake_navigate(Page* p, Str url);

/**
 * Return the page of a frame element, or NULL.
 * @param p (Page*)
 * @param e (Element*)
 * @return (Page*)
 */
static Page* fake_child(Page* p, Element* e) {
    for (size_t i = 0; i < p->kids.n; i++)
        if (p->kids.p[i]->frame == e)
            return p->kids.p[i];
    return NULL;
}

/**
 * Create a page; root is the directory of test files, parent and frame may be NULL.
 * @param rt (JSRuntime*)
 * @param root (const char*)
 * @param parent (Page*)
 * @param frame (Element*)
 * @return (Page*)
 */
Page* fake_page(JSRuntime* rt, const char* root, Page* parent, Element* frame) {
    Page* p   = xcalloc(1, sizeof *p);
    p->rt     = rt;
    p->root   = root;
    p->parent = parent;
    p->frame  = frame;
    p->ready  = "complete";
    if (parent) {
        p->console = parent->console;
        p->setup   = parent->setup;
        p->ud      = parent->ud;
        vec_push(&parent->kids, p);
    }
    return p;
}

/**
 * Tell whether a node is an iframe or a frame.
 * @param n (const Node*)
 * @return (bool)
 */
static bool fake_is_frame(const Node* n) { return el_is(n, T_iframe) || el_is(n, T_frame); }

/**
 * Load about:blank without events.
 * @param p (Page*)
 * @return (void)
 */
static void fake_blank(Page* p) {
    fake_begin(p, S("about:blank"), true);
    html_parser_feed(p->hp, S("<html><head></head><body></body></html>"));
    html_parser_finish(p->hp);
    html_parser_free(p->hp);
    p->hp          = NULL;
    p->doc->quirks = QUIRKS_YES;
    p->parsed = p->loaded = true;
    p->ready              = "complete";
}

/**
 * Load what a frame element's srcdoc or src names.
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_frame_load(Page* p, Element* e, void* ud) {
    p->waiting--;
    if (!e->n.in_document || e->n.doc != p->doc)
        return;
    Page* f = page_of_frame(e);
    Str doc = el_get(e, A_srcdoc), src = el_get(e, A_src);
    Arena a = {0};
    if (f && doc.p) {
        fake_begin(f, S("about:srcdoc"), true);
        f->doc->mode_locked = true;
        Str copy            = arena_str(&a, doc);
        fake_parse(f, copy, "text/html");
    } else {
        Str u = src.n ? url_resolve(&a, p->doc->base_url, src) : (Str){0};
        if (f && u.p && !str_starts(u, S("about:blank")))
            fake_navigate(f, u);
        else
            web_dispatch_simple(p->web, &e->n, S("load"), (EventInit){0});
    }
    arena_free(&a);
}

/**
 * Read the resource of an img or link and fire load or error.
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_resource(Page* p, Element* e, void* ud) {
    p->waiting--;
    Str u   = el_get(e, el_is(&e->n, T_link) ? A_href : A_src);
    Arena a = {0};
    Buf b   = {0};
    const char* type;
    Str full = u.n ? url_resolve(&a, p->doc->base_url, u) : (Str){0};
    bool ok  = full.p && fake_get(p, full, &b, &type) == 200;
    web_dispatch_simple(p->web, &e->n, ok ? S("load") : S("error"), (EventInit){0});
    buf_free(&b);
    arena_free(&a);
}

/**
 * Queue the load of a frame, style sheet or image; a style element loads at once.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
static void fake_look(Page* p, Element* e) {
    if (fake_is_frame(&e->n)) {
        p->waiting++;
        fake_post(p, fake_frame_load, e, NULL);
    } else if (el_is(&e->n, T_link) && e->n.in_document &&
               str_ieq(el_get(e, A_rel), S("stylesheet")) && el_get(e, A_href).n) {
        p->waiting++;
        fake_post(p, fake_resource, e, NULL);
    } else if (el_is(&e->n, T_img) && el_has(e, A_src)) {
        p->waiting++;
        fake_post(p, fake_resource, e, NULL);
    } else if (el_is(&e->n, T_style) && e->n.in_document)
        web_dispatch_simple(p->web, &e->n, S("load"), (EventInit){0});
}

/**
 * Look at an element again from a task, if it still matters.
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_look_task(Page* p, Element* e, void* ud) {
    p->waiting--;
    if (e->n.in_document || el_is(&e->n, T_img))
        fake_look(p, e);
}

/**
 * Queue loads for the frames and links in an inserted tree (DomObserver.inserted).
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void fake_inserted(void* ud, Node* n) {
    Page* p = ud;
    if (!n->in_document || n->doc != p->doc || (p->web && web_moving(p->web)))
        return;
    for (Node* x = n; x; x = node_walk(x, n, false))
        if (is_el(x) && (fake_is_frame(x) || el_is(x, T_link))) {
            p->waiting++;
            if (fake_is_frame(x))
                fake_post(p, fake_frame_load, (Element*)x, NULL);
            else
                fake_post(p, fake_look_task, (Element*)x, NULL);
        }
}

static void fake_drop(Page* p);

/**
 * Free the page at ud from a task.
 * @param f (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_kill(Page* f, Element* e, void* ud) { fake_drop(ud); }

/**
 * Drop focus and frames of a removed tree (DomObserver.removed).
 * @param ud (void*)
 * @param n (Node*)
 * @param parent (Node*)
 * @param prev (Node*)
 * @param next (Node*)
 * @return (void)
 */
static void fake_removed(void* ud, Node* n, Node* parent, Node* prev, Node* next) {
    Page* p = ud;
    if (p->web && web_moving(p->web))
        return;
    if (p->focus && !p->focus->n.in_document)
        p->focus = NULL;
    if (!parent->in_document)
        return;
    for (Node* x = n; x; x = node_walk(x, n, false))
        if (fake_is_frame(x)) {
            Page* f = fake_child(p, (Element*)x);
            if (!f)
                continue;
            for (size_t i = 0; i < p->kids.n; i++)
                if (p->kids.p[i] == f) {
                    vec_remove(&p->kids, i);
                    break;
                }
            f->frame = NULL;
            f->dead  = true;
            fake_post(p, fake_kill, NULL, f);
        }
}

/**
 * Queue a load when src, srcdoc, href or rel changes (DomObserver.attr_changed).
 * @param ud (void*)
 * @param e (Element*)
 * @param a (const Attr*)
 * @param old (Str)
 * @param had (bool)
 * @return (void)
 */
static void fake_attr(void* ud, Element* e, const Attr* a, Str old, bool had) {
    Page* p = ud;
    if (!a->value.p || a->ns_uri)
        return;
    if (a->local == A_src && el_is(&e->n, T_img)) {
        p->waiting++;
        fake_post(p, fake_look_task, e, NULL);
    }
    if (e->n.in_document && fake_is_frame(&e->n) && (a->local == A_src || a->local == A_srcdoc)) {
        p->waiting++;
        fake_post(p, fake_frame_load, e, NULL);
    }
    if (e->n.in_document && el_is(&e->n, T_link) && (a->local == A_href || a->local == A_rel)) {
        p->waiting++;
        fake_post(p, fake_look_task, e, NULL);
    }
}

/**
 * Drop all tasks, requests and deferred scripts of the document.
 * @param p (Page*)
 * @return (void)
 */
static void fake_tasks_clear(Page* p) {
    for (size_t i = 0; i < p->tasks.n; i++) {
        if (p->tasks.p[i].e)
            p->tasks.p[i].e->n.pins--;
        if (p->tasks.p[i].fn == fake_kill)
            fake_drop(p->tasks.p[i].ud);
    }
    p->tasks.n = 0;
    while (p->reqs.n) {
        free((char*)p->reqs.p[0]->type);
        fake_req_free(p->reqs.p[0]);
    }
    for (size_t i = 0; i < p->defer.n; i++)
        p->defer.p[i]->n.pins--;
    p->defer.n = 0;
}

/**
 * Free the document with its frames, scripts and requests; the page stays usable.
 * @param p (Page*)
 * @return (void)
 */
static void fake_end(Page* p) {
    while (p->kids.n) {
        Page* k = p->kids.p[p->kids.n - 1];
        p->kids.n--;
        fake_drop(k);
    }
    if (p->web)
        web_free(p->web);
    p->web = NULL;
    if (p->doc)
        fake_tasks_clear(p);
    if (p->hp)
        html_parser_free(p->hp);
    p->hp = NULL;
    if (p->doc)
        doc_free(p->doc);
    p->doc    = NULL;
    p->focus  = NULL;
    p->anchor = p->caret = (DomPoint){0};
    p->waiting           = 0;
    p->gen++;
    p->parsed = p->loaded = p->opened = false;
}

/**
 * Free a page.
 * @param p (Page*)
 * @return (void)
 */
static void fake_drop(Page* p) {
    fake_end(p);
    url_free(&p->url);
    for (size_t i = 0; i < p->hist.n; i++) {
        js_clone_free(p->hist.p[i].state);
        free((char*)p->hist.p[i].url.p);
    }
    vec_free(&p->hist);
    vec_free(&p->tasks);
    vec_free(&p->defer);
    vec_free(&p->kids);
    vec_free(&p->reqs);
    free((char*)p->name.p);
    free((char*)p->next.p);
    web_session_end(p->rt, p);
    free(p);
}

/**
 * Free a page made by fake_page().
 * @param p (Page*)
 * @return (void)
 */
void fake_free(Page* p) { fake_drop(p); }

/**
 * Replace an owned string by a copy of v.
 * @param at (Str*)
 * @param v (Str)
 * @return (void)
 */
static void fake_set(Str* at, Str v) {
    char* z = str_dupz(v);
    free((char*)at->p);
    *at = (Str){z, v.n};
}

/**
 * Replace the document by an empty one that is loading url.
 * @param p (Page*)
 * @param url (Str)
 * @param html (bool)
 * @return (void)
 */
static void fake_begin(Page* p, Str url, bool html) {
    Str keep = {str_dupz(url), url.n}, base = {0};
    if (p->parent && p->parent->doc && str_starts(url, S("about:")))
        base = (Str){str_dupz(p->parent->doc->base_url), p->parent->doc->base_url.n};
    fake_end(p);
    url_free(&p->url);
    if (!url_parse(keep, NULL, &p->url))
        memset(&p->url, 0, sizeof p->url);
    p->doc = doc_new(html);
    fake_set(&p->doc->url, p->url.href);
    fake_set(&p->doc->base_url, base.p ? base : p->url.href);
    free((char*)base.p);
    free((char*)keep.p);
    p->ready = "loading";
    p->web   = web_new(p, p->rt);
    doc_observe(p->doc, (DomObserver){.ud           = p,
                                      .inserted     = fake_inserted,
                                      .removed      = fake_removed,
                                      .attr_changed = fake_attr});
    if (p->setup)
        p->setup(p);
    HtmlParserHooks h = {.ud = p, .script = fake_on_script, .form_owner = fake_on_form};
    if (html)
        p->hp = html_parser_new(p->doc, &h, true);
    else
        p->doc->scripting = true;
}

/**
 * Set the ready state and fire readystatechange.
 * @param p (Page*)
 * @param s (const char*)
 * @return (void)
 */
static void fake_ready(Page* p, const char* s) {
    p->ready = s;
    web_dispatch_simple(p->web, &p->doc->n, S("readystatechange"), (EventInit){0});
}

/**
 * Deferred scripts one after the other: the next one waits until the modules the last one imports
 * have arrived.
 * @param p (Page*)
 * @param unused (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_deferred(Page* p, Element* unused, void* ud) {
    u32 gen = p->gen;
    while (p->defer.n) {
        for (size_t i = 0; i < p->reqs.n; i++)
            if (p->reqs.p[i]->module) {
                fake_post(p, fake_deferred, NULL, NULL);
                return;
            }
        Element* e = p->defer.p[0];
        vec_remove(&p->defer, 0);
        fake_script_run(p, e, p);
        e->n.pins--;
        if (gen != p->gen)
            return;
    }
    web_dispatch_simple(p->web, &p->doc->n, S("DOMContentLoaded"), (EventInit){.bubbles = true});
    if (gen == p->gen)
        p->parsed = true;
}

/**
 * Free the parser and go on with interactive and the deferred scripts.
 * @param p (Page*)
 * @return (void)
 */
static void fake_parsed(Page* p) {
    u32 gen = p->gen;
    if (p->hp)
        html_parser_free(p->hp);
    p->hp = NULL;
    fake_ready(p, "interactive");
    if (gen == p->gen)
        fake_deferred(p, NULL, NULL);
}

/**
 * Set :target to the element that the URL's fragment names.
 * @param p (Page*)
 * @return (void)
 */
static void fake_target(Page* p) {
    for (Node* n = &p->doc->n; n; n = node_next(n, &p->doc->n))
        if (is_el(n) && ((Element*)n)->state & EL_TARGET)
            el_set_state((Element*)n, EL_TARGET, false);
    ptrdiff_t h = str_find_ch(p->doc->url, '#');
    Element* e =
        h < 0 ? NULL : doc_by_id(p->doc, atom(str_sub(p->doc->url, (size_t)h + 1, p->doc->url.n)));
    if (e)
        el_set_state(e, EL_TARGET, true);
}

/**
 * Parse the whole text into the document begun, as HTML or XML.
 * @param p (Page*)
 * @param text (Str)
 * @param type (const char*)
 * @return (void)
 */
static void fake_parse(Page* p, Str text, const char* type) {
    u32 gen = p->gen;
    if (p->hp) {
        html_parser_feed(p->hp, text);
        if (gen != p->gen)
            return;
        html_parser_finish(p->hp);
    } else {
        Str t          = str_c(type);
        ptrdiff_t semi = str_find_ch(t, ';');
        fake_set(&p->doc->content_type, semi < 0 ? t : str_trim(str_sub(t, 0, (size_t)semi)));
        p->doc->is_xhtml  = str_starts(t, S("application/xhtml+xml"));
        HtmlParserHooks h = {.ud = p, .script = fake_on_script};
        XmlParser* x      = xml_parser_new(p->doc, text, &h);
        while (!xml_parser_run(x)) {
        }
        xml_parser_free(x);
    }
    if (gen == p->gen) {
        fake_target(p);
        fake_parsed(p);
    }
}

/**
 * Decode a body to UTF-8 by its sniffed encoding.
 * @param body (Str)
 * @param type (const char*)
 * @param html (bool)
 * @param out (Buf*)
 * @return (void)
 */
static void fake_decode(Str body, const char* type, bool html, Buf* out) {
    EncDecoder* d = enc_decoder_new(
        html ? enc_sniff_html(body, str_c(type)) : enc_sniff_xml(body, str_c(type)), false, false);
    enc_decode(d, body, true, out);
    enc_decoder_free(d);
}

/**
 * Load a URL in place of the document; a missing file gives a 404 page.
 * @param p (Page*)
 * @param url (Str)
 * @return (void)
 */
static void fake_navigate(Page* p, Str url) {
    Buf b = {0}, t = {0}, u = {0};
    const char* type;
    buf_puts(&u, url);
    if (str_starts(url, S("about:blank")) || !url.n) {
        fake_blank(p);
        if (p->frame && !p->dead && p->parent)
            web_dispatch_simple(p->parent->web, &p->frame->n, S("load"), (EventInit){0});
        buf_free(&u);
        return;
    }
    if (fake_get(p, url, &b, &type) != 200) {
        b.n = 0;
        buf_puts(&b, S("<!doctype html><title>404</title>not found"));
        type = "text/html";
    }
    char* ty  = str_dupz(str_c(type));
    bool html = !strstr(ty, "xml") && !strstr(ty, "svg"), plain = html && !strstr(ty, "html");
    if (plain) {
        Buf w = {0};
        buf_puts(&w, S("<html><head></head><body><pre>"));
        buf_puts(&w, buf_str(&b));
        buf_puts(&w, S("</pre></body></html>"));
        buf_free(&b);
        b = w;
    }
    fake_decode(buf_str(&b), ty, html, &t);
    fake_begin(p, buf_str(&u), html);
    if (html) {
        Str m          = str_c(ty);
        ptrdiff_t semi = str_find_ch(m, ';');
        fake_set(&p->doc->content_type,
                 atom_str(atom_lower(str_trim(semi < 0 ? m : str_sub(m, 0, (size_t)semi)))));
    }
    if (html && p->doc)
        fake_set(&p->doc->encoding, str_c(enc_sniff_html(buf_str(&b), str_c(ty))));
    fake_parse(p, buf_str(&t), ty);
    free(ty);
    buf_free(&b);
    buf_free(&t);
    buf_free(&u);
}

/**
 * Load a URL into the page.
 * @param p (Page*)
 * @param url (Str)
 * @return (void)
 */
void fake_load(Page* p, Str url) { fake_navigate(p, url); }

/**
 * Load markup into the page as if it came from url.
 * @param p (Page*)
 * @param html (Str)
 * @param url (Str)
 * @return (void)
 */
void fake_load_html(Page* p, Str html, Str url) {
    fake_begin(p, url, true);
    fake_parse(p, html, "text/html");
}

/**
 * Run one turn of the event loop, frames included; true when anything happened.
 * @param p (Page*)
 * @param now (f64)
 * @param frame (bool)
 * @return (bool)
 */
static bool fake_turn(Page* p, f64 now, bool frame) {
    if (p->dead)
        return false;
    if (p->next.p) {
        Str u   = p->next;
        p->next = (Str){0};
        fake_navigate(p, u);
        free((char*)u.p);
        return true;
    }
    if (!p->web)
        return false;
    bool any = false;
    u32 gen  = p->gen;
    for (size_t n = p->tasks.n; n-- > 0 && p->tasks.n && gen == p->gen;) {
        FakeTask t = p->tasks.p[0];
        vec_remove(&p->tasks, 0);
        any = true;
        if (t.gen == p->gen)
            t.fn(p, t.e, t.ud);
        if (gen != p->gen)
            return true;
        if (t.e)
            t.e->n.pins--;
        if (p->web)
            web_microtasks(p->web);
    }
    if (gen != p->gen || !p->web)
        return true;
    if (web_next_timer(p->web) <= now)
        any |= web_run_timers(p->web, now);
    if (gen != p->gen || !p->web)
        return true;
    if (frame && web_wants_frame(p->web))
        any |= web_run_animation_frames(p->web, now);
    for (size_t i = 0; i < p->kids.n && gen == p->gen; i++)
        any |= fake_turn(p->kids.p[i], now, frame);
    if (gen != p->gen || !p->web)
        return true;
    bool kids = true;
    for (size_t i = 0; i < p->kids.n; i++)
        kids &= p->kids.p[i]->loaded;
    if (p->parsed && !p->loaded && !p->waiting && kids) {
        p->loaded = any = true;
        fake_ready(p, "complete");
        if (gen == p->gen)
            web_dispatch_simple(p->web, NULL, S("load"), (EventInit){0});
        if (gen == p->gen)
            web_dispatch_custom(p->web, NULL, S("PageTransitionEvent"), S("pageshow"),
                                (EventInit){0}, JS_UNDEFINED);
        if (gen == p->gen && p->frame && p->parent && p->parent->web)
            web_dispatch_simple(p->parent->web, &p->frame->n, S("load"), (EventInit){0});
    }
    return any;
}

/**
 * Runs until *stop, or nothing is left to do, or time is up.
 * @param p (Page*)
 * @param ms (f64)
 * @param stop (const bool*)
 * @return (bool)
 */
static bool fake_run(Page* p, f64 ms, const bool* stop) {
    f64 end = now_ms() + ms, next = 0;
    while (!(stop && *stop)) {
        f64 now = now_ms();
        if (now > end)
            return false;
        bool frame = now >= next;
        if (frame)
            next = now + 16;
        if (fake_turn(p, now, frame))
            continue;
        f64 wake   = p->web ? web_next_timer(p->web) : INFINITY;
        bool wants = p->web && web_wants_frame(p->web);
        for (size_t i = 0; i < p->kids.n; i++)
            if (p->kids.p[i]->web) {
                wake = MIN(wake, web_next_timer(p->kids.p[i]->web));
                wants |= web_wants_frame(p->kids.p[i]->web);
            }
        if (wants)
            wake = MIN(wake, next);
        if (wake == INFINITY)
            return true;
        f64 wait = MIN(MIN(wake, end) - now, 100);
        if (wait > 0)
            os_sleep(wait + .05);
    }
    return true;
}

/**
 * Return the current document.
 * @param p (Page*)
 * @return (Document*)
 */
Document* page_document(Page* p) { return p->doc; }

/**
 * Return the script world of the current document.
 * @param p (Page*)
 * @return (Web*)
 */
Web* page_web(Page* p) { return p->web; }

/**
 * Tell whether the page's frame was removed.
 * @param p (Page*)
 * @return (bool)
 */
bool page_closed(Page* p) { return p->dead; }

/**
 * Return the page around a frame, or NULL.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_parent(Page* p) { return p->parent; }

/**
 * Return the outermost page.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_top(Page* p) {
    while (p->parent)
        p = p->parent;
    return p;
}

/**
 * Return the opener, or NULL.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_opener(Page* p) { return p->opener; }

/**
 * Stand in for the number of the pages that can get hold of each other: all of them.
 * @param p (const Page*)
 * @return (u64)
 */
u64 page_group(const Page* p) { return 1; }

/**
 * Read only noopener from a window feature string.
 * @param f (Str)
 * @return (WindowFeatures)
 */
WindowFeatures page_window_features(Str f) {
    return (WindowFeatures){.noopener = str_find(f, S("noopener")) >= 0};
}

/**
 * Return false: no popups here.
 * @param p (Page*)
 * @return (bool)
 */
bool page_is_popup(Page* p) { return false; }

/**
 * Return the frame element that shows the page, or NULL.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_frame_element(Page* p) { return p->frame; }

/**
 * Return false: no load event is pending.
 * @param e (Element*)
 * @return (bool)
 */
bool page_take_blank_load(Element* e) { return false; }

/**
 * Return the page of a connected frame element, made as about:blank when new.
 * @param e (Element*)
 * @return (Page*)
 */
Page* page_of_frame(Element* e) {
    Web* w  = web_of_node(&e->n);
    Page* p = w ? w->page : NULL;
    if (!p || !e->n.in_document || !fake_is_frame(&e->n))
        return NULL;
    Page* f = fake_child(p, e);
    if (!f) {
        f = fake_page(p->rt, p->root, p, e);
        if (el_get(e, A_name).p)
            fake_set(&f->name, el_get(e, A_name));
        fake_blank(f);
    }
    return f;
}

/**
 * window[i] and window.length see frames in tree order.
 * @param p (Page*)
 * @param want (int)
 * @param out (Page**)
 * @return (int)
 */
static int fake_frames(Page* p, int want, Page** out) {
    int n = 0;
    for (Node* x = p->doc ? &p->doc->n : NULL; x; x = node_next(x, &p->doc->n))
        if (fake_is_frame(x)) {
            if (n == want)
                *out = page_of_frame((Element*)x);
            n++;
        }
    return n;
}

/**
 * Return the number of child frames in tree order.
 * @param p (Page*)
 * @return (int)
 */
int page_nframes(Page* p) { return fake_frames(p, -1, NULL); }

/**
 * Return a child frame by index, or NULL.
 * @param p (Page*)
 * @param i (int)
 * @return (Page*)
 */
Page* page_frame(Page* p, int i) {
    Page* f = NULL;
    fake_frames(p, i, &f);
    return f;
}

/**
 * Return document.readyState.
 * @param p (Page*)
 * @return (Str)
 */
Str page_ready_state(Page* p) { return str_c(p->ready); }

/**
 * Return the URL of the parent document, or "".
 * @param p (Page*)
 * @return (Str)
 */
Str page_referrer(Page* p) { return p->parent && p->parent->doc ? p->parent->doc->url : S(""); }

/**
 * Append the text between two points, without line breaks from layout.
 * @param p (Page*)
 * @param a (DomPoint)
 * @param b (DomPoint)
 * @param out (Buf*)
 * @return (void)
 */
void page_selection_text(Page* p, DomPoint a, DomPoint b, Buf* out) {
    web_range_text(web_range_new(p->web, (Bound){a.node, a.off}, (Bound){b.node, b.off}), out);
}

/**
 * Return false: no editing here.
 * @param p (Page*)
 * @param cmd (Str)
 * @param value (Str)
 * @return (bool)
 */
bool page_exec_command(Page* p, Str cmd, Str value) { return false; }

/**
 * Return false: no editing here.
 * @param p (Page*)
 * @param cmd (Str)
 * @param what (int)
 * @param out (Buf*)
 * @return (bool)
 */
bool page_query_command(Page* p, Str cmd, int what, Buf* out) { return false; }

/**
 * Return false: no layout to move through.
 * @param p (Page*)
 * @param extend (bool)
 * @param dir (Str)
 * @param unit (Str)
 * @return (bool)
 */
bool page_modify_selection(Page* p, bool extend, Str dir, Str unit) { return false; }

/**
 * Tell whether a sandbox attribute gives the page an opaque origin.
 * @param p (Page*)
 * @return (bool)
 */
bool page_sandboxed_origin(Page* p) {
    return p->frame && el_has(p->frame, A_sandbox) &&
           str_find(el_get(p->frame, A_sandbox), S("allow-same-origin")) < 0;
}

/**
 * Tell whether a sandbox attribute is on the frame of a page.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_in_sandbox(const Page* p) { return p->frame && el_has(p->frame, A_sandbox); }

/**
 * The engine keeps track of who created a blank document; here it is always the parent.
 * @param p (Page*)
 * @return (Str)
 */
Str page_origin(Page* p) {
    static char out[4][512];
    static int at;
    char* o = out[at++ & 3];
    for (; p && !page_sandboxed_origin(p); p = p->parent) {
        Str u = p->doc ? p->doc->url : S("about:blank");
        if (str_starts(u, S("about:")))
            continue;
        Url url;
        if (!url_parse(u, NULL, &url))
            break;
        Buf b = {0};
        url_origin(&url, &b);
        url_free(&url);
        snprintf(o, sizeof *out, "%.*s", STR_ARG(buf_str(&b)));
        buf_free(&b);
        return str_c(o);
    }
    return S("null");
}

/**
 * Return the origin of the top-level page around a page.
 * @param p (Page*)
 * @return (Str)
 */
Str page_top_origin(Page* p) { return page_origin(page_top(p)); }

/**
 * Return the number of the page's origin: every fake page has one of its own.
 * @param p (Page*)
 * @return (u64)
 */
u64 page_origin_serial(Page* p) { return page_serial(p); }

/**
 * Tell whether two pages share an origin that is not opaque.
 * @param a (Page*)
 * @param b (Page*)
 * @return (bool)
 */
bool page_same_origin(Page* a, Page* b) {
    return a == b || (!str_eq(page_origin(a), S("null")) && str_eq(page_origin(a), page_origin(b)));
}

/**
 * Tell whether scripts may run: until the page is dropped.
 * @param p (Page*)
 * @return (bool)
 */
bool page_scripting(Page* p) { return !p->dead; }

/**
 * Run a javascript: URL, move to a fragment, or load url in the next turn.
 * @param p (Page*)
 * @param from (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_navigate_from(Page* p, Page* from, Str url, bool replace) {
    ptrdiff_t h = str_find_ch(url, '#'), o = str_find_ch(p->doc->url, '#');
    if (str_starts(url, S("javascript:"))) {
        Buf b = {0};
        url_percent_decode(str_sub(url, 11, url.n), &b);
        web_run_script(p->web, buf_str(&b), p->doc->url, 1, NULL);
        buf_free(&b);
        return;
    }
    if (h >= 0 && str_eq(str_sub(url, 0, (size_t)h),
                         o < 0 ? p->doc->url : str_sub(p->doc->url, 0, (size_t)o))) {
        fake_set(&p->doc->url, url);
        fake_target(p);
        return;
    }
    fake_set(&p->next, url);
}

/**
 * Navigate a page by itself, as page_navigate_from() does.
 * @param p (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_navigate_web(Page* p, Str url, bool replace) { page_navigate_from(p, p, url, replace); }

/**
 * Load the document's URL again in the next turn.
 * @param p (Page*)
 * @param bypass (bool)
 * @return (void)
 */
void page_reload(Page* p, bool bypass) { fake_set(&p->next, p->doc->url); }

/**
 * Do nothing: loads finish within a turn.
 * @param p (Page*)
 * @return (void)
 */
void page_stop(Page* p) {}

/**
 * Do nothing: nobody signs in here.
 * @param p (Page*)
 * @param url (Str)
 * @param body (Str)
 * @return (void)
 */
void page_login_sends(Page* p, Str url, Str body) {}

/**
 * Return false: history cannot be traversed here.
 * @param p (Page*)
 * @param d (int)
 * @return (bool)
 */
bool page_go(Page* p, int d) { return false; }

/**
 * Store a clone of a history state and set the URL; does nothing when cloning throws.
 * @param p (Page*)
 * @param state (JSValue)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_push_state(Page* p, JSValue state, Str url, bool replace) {
    JSCloned* c = js_clone_write(web_context(p->web), state, NULL, 0, NULL);
    if (!c)
        return;
    if (!p->hist.n || !replace) {
        vec_reserve(&p->hist, p->hist.n + 1);
        memset(&p->hist.p[p->hist.n++], 0, sizeof *p->hist.p);
        p->at = (int)p->hist.n - 1;
    }
    js_clone_free(p->hist.p[p->at].state);
    p->hist.p[p->at].state = c;
    fake_set(&p->doc->url, url);
}

/**
 * Return the current history state, or null.
 * @param p (Page*)
 * @return (JSValue)
 */
JSValue page_history_state(Page* p) {
    return p->hist.n && p->hist.p[p->at].state
               ? js_clone_read(web_context(p->web), p->hist.p[p->at].state, NULL)
               : JS_NULL;
}

/**
 * Return the number of history entries.
 * @param p (Page*)
 * @return (int)
 */
int page_history_length(Page* p) { return (int)p->hist.n + 1; }

/**
 * Return the top page's frame named target, loading url in it, or NULL.
 * @param p (Page*)
 * @param url (Str)
 * @param target (Str)
 * @param features (Str)
 * @param created (bool*)
 * @return (Page*)
 */
Page* page_open_window(Page* p, Str url, Str target, Str features, bool* created) {
    for (Page* t = page_top(p); t; t = NULL)
        for (size_t i = 0; i < t->kids.n; i++)
            if (str_eq(t->kids.p[i]->name, target)) {
                if (url.n)
                    fake_set(&t->kids.p[i]->next, url);
                return t->kids.p[i];
            }
    return NULL;
}

/**
 * Do nothing: there is no window.
 * @param p (Page*)
 * @return (void)
 */
void page_close(Page* p) {}

/**
 * Return window.name.
 * @param p (Page*)
 * @return (Str)
 */
Str page_name(Page* p) { return p->name.p ? p->name : S(""); }

/**
 * Set window.name.
 * @param p (Page*)
 * @param name (Str)
 * @return (void)
 */
void page_set_name(Page* p, Str name) { fake_set(&p->name, name); }

/**
 * Return 0: every dialog is dismissed.
 * @param p (Page*)
 * @param kind (int)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @return (int)
 */
int page_dialog(Page* p, int kind, Str msg, Str deflt, Buf* out) { return 0; }

/**
 * Pass a console message to the test, if it listens.
 * @param p (Page*)
 * @param level (int)
 * @param text (Str)
 * @param file (Str)
 * @param line (int)
 * @return (void)
 */
void page_console(Page* p, int level, Str text, Str file, int line) {
    if (p->console)
        p->console(p, level, text);
}

/**
 * Return true: no content security policy here.
 * @param p (Page*)
 * @param dest (Str)
 * @param url (Str)
 * @return (bool)
 */
bool page_csp_url(Page* p, Str dest, Str url) { return true; }

/**
 * Return true: no content security policy here.
 * @param p (Page*)
 * @param who (const CspWorker*)
 * @param url (Str)
 * @param dest (Str)
 * @return (bool)
 */
bool page_csp_socket(Page* p, const CspWorker* who, Str url, Str dest) { return true; }

/**
 * Return c, which is always NULL here.
 * @param c (Csp*)
 * @return (Csp*)
 */
Csp* csp_ref(Csp* c) { return c; }

/**
 * Do nothing: there is no policy to release.
 * @param c (Csp*)
 * @return (void)
 */
void csp_unref(Csp* c) {}

/**
 * Tell of no policy.
 * @param who (const CspWorker*)
 * @param dest (Str)
 * @param url (Str)
 * @param tell (void (*)(void* ud, const CspBreach* b))
 * @param ud (void*)
 * @return (void)
 */
void csp_breaches(const CspWorker* who, Str dest, Str url,
                  void (*tell)(void* ud, const CspBreach* b), void* ud) {}

/**
 * Return no limits: no content security policy here.
 * @param p (const Page*)
 * @return (CspWorker)
 */
CspWorker page_csp_worker(const Page* p) { return (CspWorker){.evals = true}; }

/**
 * Return no limits: no content security policy here.
 * @param r (const NetResponse*)
 * @param secure (bool)
 * @return (CspWorker)
 */
CspWorker csp_of_worker(const NetResponse* r, bool secure) { return (CspWorker){.evals = true}; }

/**
 * Return true: document.domain works.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_domain_relaxes(const Page* p) { return true; }

/**
 * Return true: no Permissions Policy here.
 * @param p (Page*)
 * @param feature (Str)
 * @return (bool)
 */
bool page_feature_open(Page* p, Str feature) { return true; }

/**
 * Return false: beacons are sent.
 * @param p (Page*)
 * @param url (Str)
 * @param beacon (bool)
 * @return (bool)
 */
bool page_withholds(Page* p, Str url, bool beacon) { return false; }

/**
 * Return true: no content security policy here.
 * @param p (Page*)
 * @param what (CspInline)
 * @param e (Element*)
 * @param source (Str)
 * @return (bool)
 */
bool page_csp_inline(Page* p, CspInline what, Element* e, Str source) { return true; }

/**
 * Return true: no content security policy here.
 * @param p (Page*)
 * @param source (Str)
 * @return (bool)
 */
bool page_csp_eval(Page* p, Str source) { return true; }

/**
 * Return false: the engine has no tasks of its own here.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_tasks_wait(const Page* p) { return false; }

/**
 * Return CSP_TRUST_FREE: no content security policy here.
 * @param p (const Page*)
 * @return (CspTrust)
 */
CspTrust page_csp_trust(const Page* p) { return CSP_TRUST_FREE; }

/**
 * Do nothing: no content security policy here.
 * @param p (Page*)
 * @param sink (Str)
 * @param source (Str)
 * @return (void)
 */
void page_csp_untrusted(Page* p, Str sink, Str source) {}

/**
 * Return true: no content security policy here.
 * @param p (Page*)
 * @param name (Str)
 * @param again (bool)
 * @return (bool)
 */
bool page_csp_type_policy(Page* p, Str name, bool again) { return true; }

/**
 * Return the running HTML parser, or NULL.
 * @param p (Page*)
 * @return (HtmlParser*)
 */
HtmlParser* page_parser(Page* p) { return p->hp; }

/**
 * Empty the document for writing, unless its parser is running a script.
 * @param p (Page*)
 * @return (void)
 */
void page_document_open(Page* p) {
    if (p->no_write || !p->doc->is_html || (p->hp && p->in_parser))
        return;
    if (p->hp)
        html_parser_free(p->hp);
    p->hp = NULL;
    while (p->doc->n.first)
        node_remove(p->doc->n.first);
    if (!p->doc->mode_locked)
        p->doc->quirks = QUIRKS_NO;
    HtmlParserHooks h = {.ud = p, .script = fake_on_script, .form_owner = fake_on_form};
    p->hp             = html_parser_new(p->doc, &h, true);
    p->opened         = true;
    p->parsed = p->loaded = false;
    p->ready              = "loading";
}

/**
 * End a document that document.open() began.
 * @param p (Page*)
 * @param e (Element*)
 * @param ud (void*)
 * @return (void)
 */
static void fake_close_task(Page* p, Element* e, void* ud) {
    if (p->hp && p->opened)
        html_parser_finish(p->hp);
    if (p->opened) {
        p->opened = false;
        fake_parsed(p);
    }
}

/**
 * Finish the input of document.write(); load events come from a task.
 * @param p (Page*)
 * @return (void)
 */
void page_document_close(Page* p) {
    if (!p->hp || !p->opened)
        return;
    if (!p->in_parser) {
        html_parser_finish(p->hp);
        html_parser_free(p->hp);
        p->hp = NULL;
    }
    fake_post(p, fake_close_task, NULL, NULL);
}

/**
 * Return the focused element, or NULL.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_focused(Page* p) { return p->focus; }

/**
 * Dispatch a focus event with its related target.
 * @param p (Page*)
 * @param e (Element*)
 * @param other (Element*)
 * @param type (const char*)
 * @param bubbles (bool)
 * @return (void)
 */
static void fake_focus_event(Page* p, Element* e, Element* other, const char* type, bool bubbles) {
    JSContext* cx = web_context(p->web);
    JSValue o     = js_object(cx);
    js_set(cx, o, S("relatedTarget"), web_wrap_node(p->web, other ? &other->n : NULL));
    web_dispatch_custom(p->web, &e->n, S("FocusEvent"), str_c(type),
                        (EventInit){.bubbles = bubbles, .composed = true}, o);
}

/**
 * Move focus and fire blur, focusout, focus and focusin.
 * @param p (Page*)
 * @param e (Element*)
 * @param visible (bool)
 * @return (void)
 */
void page_set_focus(Page* p, Element* e, bool visible) {
    Element* old = p->focus;
    if (old == e)
        return;
    p->focus = e;
    if (old) {
        el_set_state(old, EL_FOCUS, false);
        fake_focus_event(p, old, e, "blur", false);
        fake_focus_event(p, old, e, "focusout", true);
    }
    if (e && p->focus == e) {
        el_set_state(e, EL_FOCUS, true);
        fake_focus_event(p, e, old, "focus", false);
        fake_focus_event(p, e, old, "focusin", true);
    }
}

/**
 * Follow a link.
 * @param p (Page*)
 * @param e (Element*)
 * @param m (const MouseInfo*)
 * @return (void)
 */
void page_activate(Page* p, Element* e, const MouseInfo* m) {
    Str h   = el_has(e, A_href) ? el_get(e, A_href) : el_get(e, A_xlink_href);
    Arena a = {0};
    Str u   = url_resolve(&a, p->doc->base_url, str_trim(h));
    if (u.p)
        page_navigate_from(p, p, u, false);
    arena_free(&a);
}

/**
 * Return the selection's anchor and focus.
 * @param p (Page*)
 * @param a (DomPoint*)
 * @param f (DomPoint*)
 * @return (void)
 */
void page_selection(Page* p, DomPoint* a, DomPoint* f) {
    *a = p->anchor;
    *f = p->caret;
}

/**
 * Set the selection's anchor and focus.
 * @param p (Page*)
 * @param a (DomPoint)
 * @param f (DomPoint)
 * @return (void)
 */
void page_set_selection(Page* p, DomPoint a, DomPoint f) {
    p->anchor = a;
    p->caret  = f;
}

/**
 * Return the remembered scroll position.
 * @param p (Page*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
void page_scroll_pos(Page* p, f32* x, f32* y) {
    *x = p->sx;
    *y = p->sy;
}

/**
 * Do nothing: there is no layout.
 * @param p (Page*)
 * @param e (Element*)
 * @param block (Str)
 * @param inl (Str)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_into_view(Page* p, Element* e, Str block, Str inl, bool smooth) {}

/**
 * Do nothing: there is no layout.
 * @param p (Page*)
 * @return (void)
 */
void page_update_rendering(Page* p) {}

/**
 * Do nothing: there are no frames.
 * @param p (Page*)
 * @return (void)
 */
void page_update_frame(Page* p) {}

/**
 * Do nothing: nothing is painted.
 * @param p (Page*)
 * @return (void)
 */
void page_mark_dirty(Page* p) {}

/**
 * Return NULL: there is no layout.
 * @param p (Page*)
 * @return (Layout*)
 */
Layout* page_layout(Page* p) { return NULL; }

/**
 * Return NULL: there is no style engine.
 * @param p (Page*)
 * @return (StyleEngine*)
 */
StyleEngine* page_style(Page* p) { return NULL; }

/**
 * Return NULL: there is no browser.
 * @param p (Page*)
 * @return (Browser*)
 */
Browser* page_browser(Page* p) { return NULL; }

/**
 * Return NULL: there is no network.
 * @param b (Browser*)
 * @return (Net*)
 */
Net* browser_net(Browser* b) { return NULL; }

/**
 * Do nothing: there is no clipboard.
 * @param p (Page*)
 * @param text (Str)
 * @return (void)
 */
void page_clipboard_write(Page* p, Str text) {}

/**
 * Block all that could do harm: there is nobody to ask.
 * @param p (Page*)
 * @param what (Permission)
 * @return (PermState)
 */
PermState page_permission(Page* p, Permission what) {
    return what < PERM_POPUPS ? PERM_BLOCK : PERM_ALLOW;
}

/**
 * Allow every feature: there is no Permissions Policy.
 * @param p (Page*)
 * @param feature (Str)
 * @return (bool)
 */
bool page_feature(Page* p, Str feature) { return true; }

/**
 * Ask nobody.
 * @param p (Page*)
 * @param what (u32)
 * @return (u32)
 */
u32 page_request(Page* p, u32 what) { return 0; }

/**
 * Do nothing: there are no positions.
 * @param p (Page*)
 * @param on (bool)
 * @return (void)
 */
void page_locate(Page* p, bool on) {}

/**
 * Show nothing.
 * @param p (Page*)
 * @param n (WebNotice*)
 * @return (u32)
 */
u32 page_notify(Page* p, WebNotice* n) { return 0; }

/**
 * Do nothing: there are no notifications.
 * @param p (Page*)
 * @param id (u32)
 * @return (void)
 */
void page_notify_close(Page* p, u32 id) {}

/**
 * Find neither cameras nor microphones.
 * @param p (Page*)
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
int page_devices(Page* p, CaptureDevice* out, int max) { return 0; }

/**
 * Do nothing: nothing is recorded.
 * @param p (Page*)
 * @param what (u32)
 * @return (void)
 */
void page_capture(Page* p, u32 what) {}

/**
 * Do nothing: nobody is asked.
 * @param p (Page*)
 * @param ticket (u32)
 * @return (void)
 */
void page_unrequest(Page* p, u32 ticket) {}

/**
 * Open no device.
 * @param p (Page*)
 * @param wish (const CaptureWish*)
 * @return (struct LiveSource*) NULL
 */
struct LiveSource* page_record(Page* p, const CaptureWish* wish) { return NULL; }

/**
 * Refuse: there is no clipboard.
 * @param p (Page*)
 * @param out (Buf*)
 * @return (bool)
 */
bool page_clipboard_read(Page* p, Buf* out) { return false; }

/**
 * Return 0: the user never did anything.
 * @param p (Page*)
 * @return (f64)
 */
f64 page_last_activation(Page* p) { return 0; }

/**
 * Do nothing: there is no user activation.
 * @param p (Page*)
 * @return (void)
 */
void page_consume_activation(Page* p) {}

/**
 * Let every frame ask: there is no policy and no sandbox.
 * @param p (Page*)
 * @return (bool)
 */
bool page_may_ask_storage(Page* p) { return true; }

/**
 * Refuse: there is nobody to ask.
 * @param p (Page*)
 * @return (bool)
 */
bool page_ask_storage_access(Page* p) { return false; }

/**
 * Return a number that names the page for its life, 0 for NULL.
 * @param p (const Page*)
 * @return (u32)
 */
u32 page_serial(const Page* p) {
    static u32 last;
    if (p && !p->serial)
        ((Page*)p)->serial = ++last;
    return p ? p->serial : 0;
}

/**
 * Cancel a request that would outlive its page.
 * @param p (Page*)
 * @param r (NetRequest*)
 * @return (void)
 */
void page_fetch_leave(Page* p, NetRequest* r) { page_fetch_cancel(p, r); }

/**
 * Do nothing: there is no pointer.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_set_pointer_capture(Page* p, Element* e) {}

/**
 * Return NULL: there is no pointer.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_pointer_capture(Page* p) { return NULL; }

/**
 * Refuse: there is no pointer.
 * @param p (Page*)
 * @param e (Element*)
 * @return (const char*)
 */
const char* page_lock_pointer(Page* p, Element* e) { return "NotSupportedError"; }

/**
 * Do nothing: there is no pointer.
 * @param p (Page*)
 * @return (void)
 */
void page_unlock_pointer(Page* p) {}

/**
 * Return NULL: there is no pointer.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_pointer_locked(Page* p) { return NULL; }

/**
 * Return 0: there are no game controllers.
 * @param p (Page*)
 * @param out (PadState*)
 * @return (u32)
 */
u32 page_pads(Page* p, PadState* out) { return 0; }

/**
 * Do nothing: there is no controller to shake.
 * @param p (Page*)
 * @param pad (int)
 * @param strong (f32)
 * @param weak (f32)
 * @param ms (u32)
 * @return (void)
 */
void page_rumble(Page* p, int pad, f32 strong, f32 weak, u32 ms) {}

/**
 * Return true: the page never has the keyboard.
 * @param p (Page*)
 * @return (bool)
 */
bool page_pads_away(Page* p) { return true; }

/**
 * Return false: there is no pointer.
 * @param p (Page*)
 * @return (bool)
 */
bool page_lock_known(Page* p) { return false; }

/**
 * Return false: there is no pointer.
 * @param p (Page*)
 * @return (bool)
 */
bool page_button_down(Page* p) { return false; }

/**
 * Return the page itself.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_with_focus(Page* p) { return p; }

/**
 * Return true for every element.
 * @param p (Page*)
 * @param e (Element*)
 * @param by_tab (bool)
 * @return (bool)
 */
bool page_is_focusable(Page* p, Element* e, bool by_tab) { return true; }

/**
 * canvas: nothing is shown and <img> has no pixels
 * @param p (Page*)
 * @param canvas (Element*)
 * @param s (Surface*)
 * @return (void)
 */
void page_set_canvas(Page* p, Element* canvas, Surface* s) {}

/**
 * Do nothing: nothing is painted.
 * @param p (Page*)
 * @param canvas (Element*)
 * @return (void)
 */
void page_canvas_changed(Page* p, Element* canvas) {}

/**
 * Report a complete image without size or pixels.
 * @param p (Page*)
 * @param img (Element*)
 * @param nw (int*)
 * @param nh (int*)
 * @param complete (bool*)
 * @param broken (bool*)
 * @return (Surface*)
 */
Surface* page_image_surface(Page* p, Element* img, int* nw, int* nh, bool* complete, bool* broken) {
    *nw = *nh = 0;
    *complete = true;
    *broken   = false;
    return NULL;
}

/**
 * Return "": no image source is chosen.
 * @param p (Page*)
 * @param img (Element*)
 * @return (Str)
 */
Str page_image_src(Page* p, Element* img) { return S(""); }

/**
 * No picture of the tests is partly transparent.
 * @param img (Element*)
 * @return (Surface*)
 */
Surface* page_image_straight(Element* img) { return NULL; }

/**
 * Pictures of the tests are all of the page's own origin.
 * @param img (Element*)
 * @return (bool)
 */
bool page_image_foreign(Element* img) { return false; }

/**
 * Return NULL: no fonts here.
 * @param p (Page*)
 * @return (FontSet*)
 */
FontSet* page_fonts(Page* p) { return NULL; }

/**
 * Do nothing: no fonts here.
 * @param p (Page*)
 * @param d (const FontDesc*)
 * @param text (Str)
 * @return (void)
 */
void page_need_fonts(Page* p, const FontDesc* d, Str text) {}

/**
 * Return NULL: controls have no list here.
 * @param e (Element*)
 * @return (Element*)
 */
Element* input_datalist(Element* e) { return NULL; }

/**
 * Do nothing: video has no picture here.
 * @param p (Page*)
 * @param video (Element*)
 * @param f (struct MediaFrame*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void page_set_video(Page* p, Element* video, struct MediaFrame* f, int w, int h) {}

/**
 * Say that a video has no box: there is no layout.
 * @param p (Page*)
 * @param video (Element*)
 * @param w (int*)
 * @param h (int*)
 * @return (bool)
 */
bool page_video_box(Page* p, Element* video, int* w, int* h) { return false; }

/**
 * Do nothing: nobody looks at what plays.
 * @param p (Page*)
 * @return (void)
 */
void page_media_changed(Page* p) {}

/**
 * Do nothing: nobody is told of protected media.
 * @param p (Page*)
 * @return (void)
 */
void page_protected_media(Page* p) {}

/**
 * Do nothing: there is no note at a control.
 * @param p (Page*)
 * @param control (Element*)
 * @param text (Str)
 * @return (void)
 */
void page_tell_invalid(Page* p, Element* control, Str text) {}

/**
 * Do nothing: there is no small window.
 * @param p (Page*)
 * @param e (Element*)
 * @param f (struct MediaFrame*)
 * @return (void)
 */
void page_pip(Page* p, Element* e, struct MediaFrame* f) {}

/**
 * Say no: there are no passkeys here.
 * @param p (Page*)
 * @param a (AuthnAsk*)
 * @param token (u32*)
 * @return (AuthnResult)
 */
AuthnResult page_authn_ask(Page* p, AuthnAsk* a, u32* token) { return AUTHN_DENIED; }

/**
 * Do nothing: there are no passkeys here.
 * @param p (Page*)
 * @param token (u32)
 * @return (void)
 */
void page_authn_cancel(Page* p, u32 token) {}

/**
 * Say no: there are no passkeys here.
 * @param p (Page*)
 * @param s (const AuthnSignal*)
 * @return (AuthnResult)
 */
AuthnResult page_authn_signal(Page* p, const AuthnSignal* s) { return AUTHN_DENIED; }

/**
 * Return 0: the fake tells nothing about its history.
 * @param p (Page*)
 * @param now (int*)
 * @return (int)
 */
int page_places(Page* p, int* now) { return 0; }

/**
 * Return false: there are no places.
 * @param p (Page*)
 * @param i (int)
 * @param out (PagePlace*)
 * @return (bool)
 */
bool page_place(Page* p, int i, PagePlace* out) { return false; }

/**
 * Do nothing: there are no places.
 * @param p (Page*)
 * @param state (JSCloned*)
 * @return (void)
 */
void page_place_state(Page* p, JSCloned* state) {}

/**
 * Return false: there are no places.
 * @param p (Page*)
 * @param i (int)
 * @return (bool)
 */
bool page_go_place(Page* p, int i) { return false; }

/**
 * Return 0: a document of the fake comes after nothing.
 * @param p (Page*)
 * @param from (PagePlace*)
 * @return (int)
 */
int page_came(Page* p, PagePlace* from) { return 0; }

/**
 * Do nothing: the fake goes nowhere.
 * @param p (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @param push (bool)
 * @return (void)
 */
void page_navigate_api(Page* p, Str url, bool replace, bool push) {}

/**
 * Do nothing: the fake goes nowhere.
 * @param p (Page*)
 * @param url (Str)
 * @param replace (bool)
 * @param n (Navigate*)
 * @return (void)
 */
void page_navigate_commit(Page* p, Str url, bool replace, Navigate* n) {}

/**
 * Do nothing: the fake goes nowhere.
 * @param p (Page*)
 * @param back (bool)
 * @return (void)
 */
void page_navigate_scroll(Page* p, bool back) {}

/**
 * Return true: the fake has no history to protect.
 * @param p (Page*)
 * @param url (Str)
 * @return (bool)
 */
bool page_may_rewrite(Page* p, Str url) { return true; }

/**
 * Return 0: nobody asks after a navigation.
 * @param p (const Page*)
 * @return (u32)
 */
u32 page_focus_moves(const Page* p) { return 0; }

/**
 * Return false: the fake fires no unload events.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_unloads(const Page* p) { return false; }

/**
 * Do nothing: no element has autofocus.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_autofocus(Page* p, Element* e) {}

/**
 * Do nothing: the fake gives no element the focus by itself.
 * @param p (Page*)
 * @return (void)
 */
void page_autofocus_over(Page* p) {}

/**
 * Do nothing: the fake takes no pictures.
 * @param p (Page*)
 * @return (void)
 */
void page_transition_begin(Page* p) {}

/**
 * Return why the fake shows no pictures.
 * @param p (Page*)
 * @return (const char*)
 */
const char* page_transition_show(Page* p) { return "there are no pictures"; }

/**
 * Do nothing: there are no pictures.
 * @param p (Page*)
 * @return (void)
 */
void page_transition_end(Page* p) {}

/**
 * Do nothing: no selector asks.
 * @param p (Page*)
 * @param on (bool)
 * @param types (const Atom*)
 * @param n (int)
 * @return (void)
 */
void page_transition_types(Page* p, bool on, const Atom* types, int n) {}

/**
 * Return NULL: there is no browser.
 * @param b (Browser*)
 * @return (JSRuntime*)
 */
JSRuntime* browser_runtime(Browser* b) { return NULL; }

/**
 * Send nothing.
 * @param b (Browser*)
 * @param a (const ServiceAsk*)
 * @param f (const NetFetch*)
 * @param cb (const NetCallbacks*)
 * @return (NetRequest*)
 */
NetRequest* browser_service_fetch(Browser* b, const ServiceAsk* a, const NetFetch* f,
                                  const NetCallbacks* cb) {
    return NULL;
}

/**
 * Make nothing up.
 * @param b (Browser*)
 * @param top (Str)
 * @return (u64)
 */
u64 browser_service_mask(Browser* b, Str top) { return 0; }

/**
 * Allow nothing.
 * @param b (Browser*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
PermState browser_service_permission(Browser* b, Str origin, Permission what) { return PERM_BLOCK; }

/**
 * Tell that service workers run here.
 * @param b (const Browser*)
 * @return (bool) false
 */
bool browser_service_apart(const Browser* b) { return false; }

/**
 * Do nothing: no push message goes elsewhere.
 * @param b (Browser*)
 * @param key (Str)
 * @param scope (Str)
 * @param has (bool)
 * @param data (Str)
 * @return (void)
 */
void browser_service_pushed(Browser* b, Str key, Str scope, bool has, Str data) {}

/**
 * Show nothing.
 * @param b (Browser*)
 * @param n (WebNotice*)
 * @return (u32)
 */
u32 browser_service_notify(Browser* b, WebNotice* n) { return 0; }

/**
 * Do nothing: there are no notifications.
 * @param b (Browser*)
 * @param id (u32)
 * @return (void)
 */
void browser_service_unnotify(Browser* b, u32 id) {}

/**
 * Open nothing.
 * @param b (Browser*)
 * @param p (Page*)
 * @param url (Str)
 * @return (Page*)
 */
Page* browser_service_open(Browser* b, Page* p, Str url) { return NULL; }

/**
 * Stub: there is no push service.
 * @param b (const Browser*)
 * @return (const char*)
 */
const char* browser_push_service(const Browser* b) { return ""; }

/**
 * Allow no socket.
 * @param b (Browser*)
 * @param a (const ServiceAsk*)
 * @param url (Str)
 * @param dest (Str)
 * @return (bool)
 */
bool browser_service_socket(Browser* b, const ServiceAsk* a, Str url, Str dest) { return false; }

/**
 * Have no policy.
 * @param a (const ServiceAsk*)
 * @return (CspWorker)
 */
CspWorker browser_service_csp(const ServiceAsk* a) { return (CspWorker){.evals = true}; }

/**
 * Know no page by its number.
 * @param b (Browser*)
 * @param serial (u32)
 * @return (Page*) NULL
 */
Page* browser_page(Browser* b, u32 serial) { return NULL; }

/**
 * All documents are here.
 * @param p (const Page*)
 * @return (bool) false
 */
bool page_is_away(const Page* p) { return false; }

/**
 * All that is around a page is here too.
 * @param p (const Page*)
 * @param seen (Rect*)
 * @return (bool) false
 */
bool page_is_root(const Page* p, Rect* seen) { return false; }

/**
 * Pretend nothing.
 * @param p (const Page*)
 * @return (const PageActs*)
 */
const PageActs* page_acts(const Page* p) {
    static const PageActs none = {.motion = -1, .contrast = -1, .forced = -1};
    return &none;
}
