#include "sw.h"
#include "json.h"
#include <stdlib.h>

enum { CONDITIONS_MAX = 256, DEPTH_MAX = 8, ROUTES_BYTES_MAX = 64 << 10 };

#define MATCH_MS 50.0

typedef struct Put {
    WCall* w;
    Str base;
    Buf* out;
    int left;
} Put;

static bool condition(Put* p, const WVal* c, int depth);

/**
 * Tell whether a member of a dictionary was given.
 * @param v (const WVal*)
 * @return (bool)
 */
static bool given(const WVal* v) { return v->has && v->kind != WT_UNDEF; }

/**
 * Return how script spells a value of an enumeration.
 * @param v (const WVal*)
 * @param type (const char*) the name of the enumeration
 * @return (Str)
 */
static Str spelled(const WVal* v, const char* type) {
    const WebEnum* e = web_enums;
    while (strcmp(e->name, type) != 0)
        e++;
    return str_c(e->v[v->e]);
}

/**
 * Append the name of a member.
 * @param p (Put*)
 * @param name (const char*)
 * @return (void)
 */
static void member(Put* p, const char* name) {
    if (p->out->p[p->out->n - 1] != '{')
        buf_putc(p->out, ',');
    buf_printf(p->out, "\"%s\":", name);
}

/**
 * Append the request method of a condition, spelled as requests spell it.
 * @param p (Put*)
 * @param m (Str)
 * @return (bool) false: threw
 */
static bool method(Put* p, Str m) {
    if (!header_name_ok(m) || method_forbidden(m)) {
        web_type_error(p->w, "'" STR_FMT "' is not a valid HTTP method.", STR_ARG(m));
        return false;
    }
    member(p, "method");
    json_quote(p->out, method_normalize(m));
    return true;
}

/**
 * Append the members of a condition that stand for themselves.
 * @param p (Put*)
 * @param d (const WVal*) the members of a RouterCondition
 * @return (bool) false: threw
 */
static bool plain(Put* p, const WVal* d) {
    const WVal* url = &d[WD_RouterCondition_urlPattern];
    if (given(url)) {
        member(p, "url");
        if (!web_pattern_put(p->w, url, p->base, p->out))
            return false;
    }
    if (given(&d[WD_RouterCondition_requestMethod]) &&
        !method(p, d[WD_RouterCondition_requestMethod].s))
        return false;
    if (given(&d[WD_RouterCondition_requestMode])) {
        member(p, "mode");
        json_quote(p->out, spelled(&d[WD_RouterCondition_requestMode], "RequestMode"));
    }
    if (given(&d[WD_RouterCondition_requestDestination])) {
        member(p, "dest");
        json_quote(p->out,
                   spelled(&d[WD_RouterCondition_requestDestination], "RequestDestination"));
    }
    if (given(&d[WD_RouterCondition_runningStatus])) {
        member(p, "running");
        buf_puts(p->out, d[WD_RouterCondition_runningStatus].e == WE_RunningStatus_running
                             ? S("true")
                             : S("false"));
    }
    return true;
}

/**
 * Append a condition as JSON.
 * @param p (Put*)
 * @param c (const WVal*) a RouterCondition
 * @param depth (int)
 * @return (bool) false: threw
 */
static bool condition(Put* p, const WVal* c, int depth) {
    const WVal* d  = c->dict;
    const WVal *or = &d[WD_RouterCondition_or], *not = &d[WD_RouterCondition_not];
    if (depth > DEPTH_MAX || !p->left--) {
        web_type_error(p->w, "The condition is too large.");
        return false;
    }
    buf_putc(p->out, '{');
    if (!plain(p, d))
        return false;
    bool some = p->out->p[p->out->n - 1] != '{';
    if ((some && (given(or) || given(not))) || (given(or) && given(not)) ||
        (!some && !given(or) && !given(not))) {
        web_type_error(p->w, "A condition needs members, and '_or' and 'not' stand alone.");
        return false;
    }
    if (given(or)) {
        member(p, "or");
        buf_putc(p->out, '[');
        for (u32 i = 0; i < or->seq.n; i++) {
            if (i)
                buf_putc(p->out, ',');
            if (!condition(p, &or->seq.v[i], depth + 1))
                return false;
        }
        buf_putc(p->out, ']');
    }
    if (given(not)) {
        member(p, "not");
        if (!condition(p, not, depth + 1))
            return false;
    }
    buf_putc(p->out, '}');
    return true;
}

/**
 * Append where a rule sends requests.
 * @param p (Put*)
 * @param s (const WVal*) a RouterSource
 * @param handles (bool) the worker has a fetch listener
 * @return (bool) false: threw
 */
static bool source(Put* p, const WVal* s, bool handles) {
    if (s->kind == WT_DICT) {
        const WVal* name = &s->dict[WD_RouterSourceDict_cacheName];
        member(p, "cache");
        json_quote(p->out, given(name) ? name->s : S(""));
        return true;
    }
    Str v = spelled(s, "RouterSourceEnum");
    if (!handles && !str_eq(v, S("network")) && !str_eq(v, S("cache"))) {
        web_type_error(p->w, "The source needs a fetch listener.");
        return false;
    }
    member(p, "source");
    json_quote(p->out, v);
    return true;
}

/**
 * Write the rules of addRoutes() as lines of JSON.
 * @param w (WCall*)
 * @param rules (const WVal*) a RouterRule or a sequence of them
 * @param out (Buf*)
 * @return (bool) false: threw
 */
bool sw_routes_put(WCall* w, const WVal* rules, Buf* out) {
    Put p           = {w, web_url(w->w), out, CONDITIONS_MAX};
    bool many       = rules->kind == WT_SEQ;
    const WVal* all = many ? rules->seq.v : rules;
    bool handles    = web_has_listener(w->w, S("fetch"));
    for (u32 i = 0, n = many ? rules->seq.n : 1; i < n; i++) {
        const WVal* r = all[i].dict;
        buf_putc(out, '{');
        member(&p, "if");
        if (!condition(&p, &r[WD_RouterRule_condition], 0) ||
            !source(&p, &r[WD_RouterRule_source], handles))
            return false;
        buf_puts(out, S("}\n"));
    }
    return true;
}

/**
 * Keep the rules of a version, unless there are too many.
 * @param v (SwVersion*)
 * @param lines (Str) from sw_routes_put
 * @return (bool)
 */
bool sw_routes_add(SwVersion* v, Str lines) {
    if (v->routes.n + lines.n > ROUTES_BYTES_MAX)
        return false;
    Buf all = {0};
    buf_puts(&all, v->routes);
    buf_puts(&all, lines);
    free((char*)v->routes.p);
    v->routes = sw_own(buf_str(&all));
    buf_free(&all);
    return true;
}

typedef struct Request {
    const NetFetch* f;
    bool running;
    f64 until;
} Request;

/**
 * Callback of the matcher: true when patterns have taken too long.
 * @param ud (void*) Request*
 * @return (bool)
 */
static bool late(void* ud) { return now_ms() > ((Request*)ud)->until; }

/**
 * Return how script spells the mode of a request of the network.
 * @param mode (int) MODE_
 * @return (Str)
 */
static Str mode_name(int mode) {
    return str_c(mode == MODE_NAVIGATE      ? "navigate"
                 : mode == MODE_SAME_ORIGIN ? "same-origin"
                 : mode == MODE_NO_CORS     ? "no-cors"
                                            : "cors");
}

/**
 * Tell whether a request meets a condition.
 * @param c (const Json*)
 * @param r (Request*)
 * @return (bool)
 */
static bool meets(const Json* c, Request* r) {
    const Json* x;
    Str dest = str_eq(r->f->dest, S("empty")) ? S("") : r->f->dest;
    if ((x = json_get(c, "method")) && !str_eq(x->text, r->f->method.n ? r->f->method : S("GET")))
        return false;
    if ((x = json_get(c, "mode")) && !str_eq(x->text, mode_name(r->f->mode)))
        return false;
    if ((x = json_get(c, "dest")) && !str_eq(x->text, dest))
        return false;
    if (json_get(c, "running") && json_true(c, "running") != r->running)
        return false;
    if ((x = json_get(c, "url")) && !web_pattern_fits(x, r->f->url, late, r))
        return false;
    if ((x = json_get(c, "not")) && meets(x, r))
        return false;
    if (!(x = json_get(c, "or")))
        return true;
    for (x = x->child; x; x = x->next)
        if (meets(x, r))
            return true;
    return false;
}

/**
 * Tell where the first rule that a request meets sends it.
 * @param v (const SwVersion*)
 * @param f (const NetFetch*)
 * @param a (Arena*)
 * @param cache (Str*) for SW_TO_CACHE: the name of the cache, in a, or empty for any
 * @return (SwRoute)
 */
SwRoute sw_route(const SwVersion* v, const NetFetch* f, Arena* a, Str* cache) {
    Request r = {f, v->th != NULL, now_ms() + MATCH_MS};
    Str rest  = v->routes;
    *cache    = (Str){0};
    while (rest.n) {
        ptrdiff_t end    = str_find_ch(rest, '\n');
        Str line         = end < 0 ? rest : str_sub(rest, 0, (size_t)end);
        rest             = str_sub(rest, MIN(line.n + 1, rest.n), rest.n);
        const Json* rule = json_parse(a, line);
        const Json* when = rule ? json_get(rule, "if") : NULL;
        if (!when || !meets(when, &r))
            continue;
        Str to = json_text(rule, "source");
        if (json_get(rule, "cache"))
            *cache = json_text(rule, "cache");
        else if (str_eq(to, S("network")))
            return SW_TO_NETWORK;
        else if (str_eq(to, S("race-network-and-fetch-handler")))
            return SW_TO_RACE;
        else if (!str_eq(to, S("cache")))
            return SW_TO_HANDLER;
        return SW_TO_CACHE;
    }
    return SW_UNROUTED;
}
