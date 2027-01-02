#include "inspect.h"
#include "kit.h"
#include "words.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { ROWS = 100, SHOWN_LINES = 200 };

#define CALM_MS 300.0

typedef enum { P_SITE, P_COOKIES, P_LOCAL, P_SESSION, P_DB, P_STORE, P_CACHE, P_WORKERS } PlaceKind;

typedef struct KeptSite {
    char *frame, *url, *origin;
} KeptSite;

typedef struct Place {
    PlaceKind kind;
    int site;
    char *name, *part;
    f64 count;
} Place;

typedef struct Item {
    char *name, *value, *more;
    char* id;
    char* line;
    char* apart;
    IValue *key, *val;
    bool open;
} Item;

typedef struct Keep {
    VEC(KeptSite) sites;
    VEC(Place) places;
    VEC(Item*) items;
    int at;
    int chosen;
    f64 skip, total;
    bool fresh;
    f64 looked;
    bool adds;
    char* wrong;
} Keep;

typedef enum { DO_REFRESH, DO_ADD, DO_EDIT, DO_DROP, DO_WIPE, DO_UPDATE, DO_STOP, DO_SKIP } Doing;

/**
 * Return what the panel has.
 * @param v (Inspect*)
 * @return (Keep*)
 */
static Keep* own(Inspect* v) {
    if (!v->own[INSPECT_STORAGE]) {
        Keep* k                 = xcalloc(1, sizeof *k);
        k->chosen               = -1;
        k->at                   = 1;
        v->own[INSPECT_STORAGE] = k;
    }
    return v->own[INSPECT_STORAGE];
}

/**
 * Forget the lines of the right side.
 * @param k (Keep*)
 * @return (void)
 */
static void drop_items(Keep* k) {
    for (size_t i = 0; i < k->items.n; i++) {
        Item* x           = k->items.p[i];
        char* const all[] = {x->name, x->value, x->more, x->id, x->line, x->apart};
        for (size_t j = 0; j < ARRAY_LEN(all); j++)
            free(all[j]);
        if (x->key)
            inspect_value_free(x->key);
        if (x->val)
            inspect_value_free(x->val);
        free(x);
    }
    k->items.n = 0;
    k->chosen  = -1;
}

/**
 * Forget the lines of the left side.
 * @param k (Keep*)
 * @return (void)
 */
static void drop_places(Keep* k) {
    for (size_t i = 0; i < k->sites.n; i++) {
        free(k->sites.p[i].frame);
        free(k->sites.p[i].url);
        free(k->sites.p[i].origin);
    }
    for (size_t i = 0; i < k->places.n; i++) {
        free(k->places.p[i].name);
        free(k->places.p[i].part);
    }
    k->sites.n = k->places.n = 0;
}

/**
 * Add a line to the left side.
 * @param k (Keep*)
 * @param kind (PlaceKind)
 * @param name (Str)
 * @param part (Str)
 * @param count (f64)
 * @return (void)
 */
static void add_place(Keep* k, PlaceKind kind, Str name, Str part, f64 count) {
    vec_push(&k->places, (Place){kind, (int)k->sites.n - 1, str_dupz(name), str_dupz(part), count});
}

/**
 * Add the databases of a site, with their stores.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param frame (const char*)
 * @return (void)
 */
static void ask_dbs(Inspect* v, Keep* k, const char* frame) {
    enum { DBS_MAX = 100 };

    VEC(char*) names = {0};
    const Json* r    = inspect_want(v, "IndexedDB.requestDatabaseNames", "{'frameId':%z}", frame);
    const Json* l    = json_get(r, "databaseNames");
    for (const Json* e = l ? l->child : NULL; e && names.n < DBS_MAX; e = e->next)
        vec_push(&names, str_dupz(e->text));
    for (size_t i = 0; i < names.n; i++) {
        add_place(k, P_DB, str_c(names.p[i]), S(""), -1);
        r = inspect_want(v, "IndexedDB.requestDatabase", "{'frameId':%z,'databaseName':%z}", frame,
                         names.p[i]);
        l = json_get(json_get(r, "databaseWithObjectStores"), "objectStores");
        for (const Json* e = l ? l->child : NULL; e; e = e->next)
            add_place(k, P_STORE, str_c(names.p[i]), json_text(e, "name"), json_num(e, "count", 0));
        free(names.p[i]);
    }
    vec_free(&names);
}

/**
 * Ask which sites the page has in it, and what each of them keeps.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @return (void)
 */
static void ask_places(Inspect* v, Keep* k) {
    VEC(KeptSite) found = {0};
    const Json* r       = inspect_want(v, "DOMStorage.getSites", "{}");
    const Json* l       = json_get(r, "sites");
    for (const Json* e = l ? l->child : NULL; e; e = e->next)
        vec_push(&found,
                 (KeptSite){str_dupz(json_text(e, "frameId")), str_dupz(json_text(e, "url")),
                            str_dupz(json_text(e, "origin"))});
    drop_places(k);
    for (size_t i = 0; i < found.n; i++) {
        const char* frame = found.p[i].frame;
        vec_push(&k->sites, found.p[i]);
        add_place(k, P_SITE, str_c(found.p[i].origin), S(""), -1);
        add_place(k, P_COOKIES, S("Cookies"), S(""), -1);
        add_place(k, P_LOCAL, S("Local storage"), S(""), -1);
        add_place(k, P_SESSION, S("Session storage"), S(""), -1);
        ask_dbs(v, k, frame);
        r = inspect_want(v, "CacheStorage.requestCacheNames", "{'frameId':%z}", frame);
        l = json_get(r, "caches");
        for (const Json* e = l ? l->child : NULL; e; e = e->next)
            add_place(k, P_CACHE, json_text(e, "cacheName"), json_text(e, "cacheId"),
                      json_num(e, "count", 0));
        add_place(k, P_WORKERS, S("Service workers"), S(""), -1);
    }
    vec_free(&found);
    k->at = MIN(k->at, (int)k->places.n - 1);
}

/**
 * Add a line to the right side.
 * @param k (Keep*)
 * @param name (Str)
 * @param value (Str)
 * @return (Item*)
 */
static Item* add_item(Keep* k, Str name, Str value) {
    Item* x  = xcalloc(1, sizeof *x);
    x->name  = str_dupz(name);
    x->value = str_dupz(value);
    vec_push(&k->items, x);
    return x;
}

/**
 * Write a cookie as a server would set it, for changing it.
 * @param e (const Json*) a Cookie
 * @param out (Buf*)
 * @return (void)
 */
static void put_cookie(const Json* e, Buf* out) {
    const f64 till   = json_num(e, "expires", -1);
    const Str domain = json_text(e, "domain"), same = json_text(e, "sameSite");
    buf_printf(out, STR_FMT "=" STR_FMT, STR_ARG(json_text(e, "name")),
               STR_ARG(json_text(e, "value")));
    if (str_starts(domain, S(".")))
        buf_printf(out, "; Domain=" STR_FMT, STR_ARG(domain));
    buf_printf(out, "; Path=" STR_FMT, STR_ARG(json_text(e, "path")));
    if (till >= 0)
        buf_printf(out, "; Max-Age=%.0f", MAX(0, till - wall_ms() / 1000));
    if (json_true(e, "secure"))
        buf_puts(out, S("; Secure"));
    if (json_true(e, "httpOnly"))
        buf_puts(out, S("; HttpOnly"));
    if (same.n)
        buf_printf(out, "; SameSite=" STR_FMT, STR_ARG(same));
}

/**
 * Ask for the cookies that a site gets.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param s (const KeptSite*)
 * @return (void)
 */
static void ask_cookies(Inspect* v, Keep* k, const KeptSite* s) {
    const Json* r = inspect_want(v, "Network.getCookies", "{'urls':[%z],'allPaths':true}", s->url);
    const Json* l = json_get(r, "cookies");
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        const f64 till = json_num(e, "expires", -1);
        Item* x        = add_item(k, json_text(e, "name"), json_text(e, "value"));
        Buf b          = {0};
        const Str top  = json_text(json_get(e, "partitionKey"), "topLevelSite");
        put_cookie(e, &b);
        x->line  = str_dupz(buf_str(&b));
        x->apart = top.n ? str_dupz(top) : NULL;
        b.n      = 0;
        buf_printf(&b, "domain: " STR_FMT "\npath: " STR_FMT "\nexpires: ",
                   STR_ARG(json_text(e, "domain")), STR_ARG(json_text(e, "path")));
        if (till < 0)
            buf_puts(&b, S("session"));
        else
            inspect_put_date(till, &b);
        buf_printf(&b, "\nsecure: %s\nhttpOnly: %s\n", json_true(e, "secure") ? "yes" : "no",
                   json_true(e, "httpOnly") ? "yes" : "no");
        if (json_text(e, "sameSite").n)
            buf_printf(&b, "sameSite: " STR_FMT "\n", STR_ARG(json_text(e, "sameSite")));
        if (top.n)
            buf_printf(&b, "partition: " STR_FMT "\n", STR_ARG(top));
        x->more = str_dupz(buf_str(&b));
        buf_free(&b);
    }
}

/**
 * Ask for the items of localStorage or sessionStorage.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param frame (const char*)
 * @param local (bool)
 * @return (void)
 */
static void ask_area(Inspect* v, Keep* k, const char* frame, bool local) {
    const Json* r = inspect_want(v, "DOMStorage.getDOMStorageItems",
                                 "{'frameId':%z,'isLocalStorage':%b}", frame, local);
    const Json* l = json_get(r, "entries");
    for (const Json* e = l ? l->child : NULL; e; e = e->next)
        if (e->child && e->child->next) {
            Item* x = add_item(k, e->child->text, e->child->next->text);
            x->more = str_dupz(e->child->next->text);
        }
}

/**
 * Ask for some records of a store.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param frame (const char*)
 * @param p (const Place*)
 * @return (void)
 */
static void ask_records(Inspect* v, Keep* k, const char* frame, const Place* p) {
    const Json* r = inspect_want(v, "IndexedDB.requestData",
                                 "{'frameId':%z,'databaseName':%z,'objectStoreName':%z,"
                                 "'indexName':'','skipCount':%f,'pageSize':%d}",
                                 frame, p->name, p->part, k->skip, ROWS);
    const Json* l = json_get(r, "objectStoreDataEntries");
    k->total      = json_num(r, "total", 0);
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        Item* x = add_item(k, S(""), S(""));
        x->id   = str_dupz(json_text(e, "id"));
        x->key  = inspect_value(json_get(e, "primaryKey"), S(""), false);
        x->val  = inspect_value(json_get(e, "value"), str_c(x->key->text), false);
    }
}

/**
 * Ask for some responses of a cache.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param p (const Place*)
 * @return (void)
 */
static void ask_cached(Inspect* v, Keep* k, const Place* p) {
    const Json* r =
        inspect_want(v, "CacheStorage.requestEntries",
                     "{'cacheId':%z,'skipCount':%f,'pageSize':%d}", p->part, k->skip, ROWS);
    const Json* l = json_get(r, "cacheDataEntries");
    k->total      = p->count;
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        Buf b            = {0};
        const Json* head = json_get(e, "responseHeaders");
        size_text(&b, (i64)json_num(e, "size", 0));
        Item* x = add_item(k, json_text(e, "requestURL"), buf_str(&b));
        b.n     = 0;
        buf_printf(&b, "method: " STR_FMT "\nstatus: %d\n", STR_ARG(json_text(e, "requestMethod")),
                   (int)json_num(e, "responseStatus", 0));
        for (const Json* h = head ? head->child : NULL; h; h = h->next)
            buf_printf(&b, STR_FMT ": " STR_FMT "\n", STR_ARG(json_text(h, "name")),
                       STR_ARG(json_text(h, "value")));
        x->id   = str_dupz(json_text(e, "id"));
        x->more = str_dupz(buf_str(&b));
        buf_free(&b);
    }
}

/**
 * Ask for the service workers of a site.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param frame (const char*)
 * @return (void)
 */
static void ask_workers(Inspect* v, Keep* k, const char* frame) {
    const Json* r = inspect_want(v, "ServiceWorker.getRegistrations", "{'frameId':%z}", frame);
    const Json* l = json_get(r, "registrations");
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        static const char* const states[] = {"installing", "waiting", "active"};
        Buf b                             = {0};
        for (size_t i = 0; i < ARRAY_LEN(states); i++)
            if (json_text(e, states[i]).n)
                buf_printf(&b, "%s" STR_FMT, b.n ? ", " : "", STR_ARG(json_text(e, states[i])));
        buf_puts(&b, json_true(e, "running") ? S(" \xC2\xB7 running") : S(" \xC2\xB7 stopped"));
        Item* x = add_item(k, json_text(e, "scopeURL"), buf_str(&b));
        x->id   = str_dupz(json_text(e, "scopeURL"));
        b.n     = 0;
        buf_printf(&b, "script: " STR_FMT "\nfetch: %s\n", STR_ARG(json_text(e, "scriptURL")),
                   json_true(e, "fetches") ? "yes" : "no");
        x->more = str_dupz(buf_str(&b));
        x->open = true;
        buf_free(&b);
    }
}

/**
 * Return the place that is chosen.
 * @param k (const Keep*)
 * @return (const Place*) or NULL
 */
static const Place* here(const Keep* k) {
    return k && k->at >= 0 && k->at < (int)k->places.n ? &k->places.p[k->at] : NULL;
}

/**
 * Ask for what is in the chosen place.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @return (void)
 */
static void ask_items(Inspect* v, Keep* k) {
    const Place* p    = here(k);
    const int chosen  = k->chosen;
    VEC(char*) opened = {0};
    for (size_t i = 0; i < k->items.n; i++)
        if (k->items.p[i]->open)
            vec_push(&opened, str_dupz(str_c(k->items.p[i]->name)));
    drop_items(k);
    if (p) {
        const KeptSite* s = &k->sites.p[p->site];
        if (p->kind == P_COOKIES)
            ask_cookies(v, k, s);
        else if (p->kind == P_LOCAL || p->kind == P_SESSION)
            ask_area(v, k, s->frame, p->kind == P_LOCAL);
        else if (p->kind == P_STORE)
            ask_records(v, k, s->frame, p);
        else if (p->kind == P_CACHE)
            ask_cached(v, k, p);
        else if (p->kind == P_WORKERS)
            ask_workers(v, k, s->frame);
    }
    for (size_t o = 0; o < opened.n; o++) {
        for (size_t i = 0; i < k->items.n; i++)
            k->items.p[i]->open |= !strcmp(k->items.p[i]->name, opened.p[o]);
        free(opened.p[o]);
    }
    vec_free(&opened);
    k->chosen = chosen < (int)k->items.n ? chosen : -1;
}

/**
 * InspectPanel.again: an answer has come late.
 * @param v (Inspect*)
 * @return (void)
 */
static void again(Inspect* v) {
    own(v)->fresh  = false;
    own(v)->looked = 0;
}

/**
 * InspectPanel.shown: from now on the page says when it stores something.
 * @param v (Inspect*)
 * @return (void)
 */
static void shown(Inspect* v) {
    own(v)->fresh = false;
    inspect_ask(v, "DOMStorage.enable", "{}");
}

/**
 * InspectPanel.look.
 * @param v (Inspect*)
 * @return (void)
 */
static void look(Inspect* v) {
    Keep* k = own(v);
    if (k->fresh || now_ms() - k->looked < CALM_MS)
        return;
    k->fresh = true;
    ask_places(v, k);
    ask_items(v, k);
    k->looked = now_ms();
    v->stale  = true;
}

/**
 * Make the lines of an item.
 * @param v (Inspect*)
 * @param k (const Keep*)
 * @param i (int)
 * @return (void)
 */
static void item_rows(Inspect* v, const Keep* k, int i) {
    Item* x = k->items.p[i];
    if (i == k->chosen)
        v->right.sel = (int)v->right.rows.n;
    if (x->val) {
        irow_value(v, &v->right, x->val, 0);
        IRow* line = &v->right.rows.p[v->right.rows.n - 1];
        if (!x->val->open) {
            line->kind = IR_OWN;
            line->at   = x;
            line->id   = i;
        }
        return;
    }
    IRow* r = irow_add(&v->right, IR_OWN, x, 0);
    r->id   = i;
    r->fold = x->open;
    irow_text(r, itext_line(&v->rows, str_c(x->name)), INK_NAME);
    irow_text(r, S(": "), INK_DIM);
    irow_text(r, itext_line(&v->rows, str_c(x->value)), INK_TEXT);
    if (!x->open || !x->more)
        return;
    const size_t from = v->right.rows.n;
    const bool pairs  = here(k)->kind != P_LOCAL && here(k)->kind != P_SESSION;
    irow_lines(&v->right, str_c(x->more), pairs);
    if (v->right.rows.n > from + SHOWN_LINES)
        v->right.rows.n = from + SHOWN_LINES;
    for (size_t n = from; n < v->right.rows.n; n++)
        v->right.rows.p[n].indent = 14;
}

/**
 * Say what is in a place that has nothing in it.
 * @param p (const Place*)
 * @return (const char*)
 */
static const char* nothing_in(const Place* p) {
    return p->kind == P_SITE      ? "Choose what to look at"
           : p->kind == P_COOKIES ? "The site has no cookies here"
           : p->kind == P_DB      ? "Choose a store of this database"
           : p->kind == P_WORKERS ? "The site has no service workers"
                                  : "Nothing is stored here";
}

/**
 * Make the lines of the left side.
 * @param v (Inspect*)
 * @param k (const Keep*)
 * @return (void)
 */
static void place_rows(Inspect* v, const Keep* k) {
    static const u8 depth[] = {0, 1, 1, 1, 1, 2, 1, 1};
    for (size_t i = 0; i < k->places.n; i++) {
        const Place* q = &k->places.p[i];
        IRow* r        = irow_add(&v->left, IR_OWN, NULL, depth[q->kind]);
        r->id          = (int)i;
        r->plain       = true;
        r->top         = q->kind == P_SITE && i;
        if ((int)i == k->at)
            v->left.sel = (int)v->left.rows.n - 1;
        const Str name = str_c(q->kind == P_STORE ? q->part : q->name);
        irow_text(r,
                  q->kind == P_DB || q->kind == P_STORE || q->kind == P_CACHE || q->kind == P_SITE
                      ? name
                      : tr_text(name),
                  q->kind == P_SITE ? INK_DIM : INK_TEXT);
        if (q->count >= 0)
            r->end = arena_printf(&v->rows, "%.0f", q->count);
        else if (q->kind == P_DB)
            r->end = tr_text(S("database"));
    }
    if (!k->places.n)
        irow_note(&v->left, "This page may not store anything", INK_DIM);
}

/**
 * InspectPanel.rows.
 * @param v (Inspect*)
 * @return (void)
 */
static void rows(Inspect* v) {
    Keep* k        = own(v);
    const Str want = buf_str(&v->filter.text);
    const Place* p = here(k);
    int listed     = 0;
    place_rows(v, k);
    if (k->wrong)
        irow_text(irow_add(&v->right, IR_NOTE, NULL, 0), tr_text(str_c(k->wrong)), INK_BAD);
    if (!p)
        return;
    for (size_t i = 0; i < k->items.n; i++) {
        const Item* x = k->items.p[i];
        const Str a   = str_c(x->val ? x->val->name : x->name),
                  b   = str_c(x->val ? x->val->text : x->value);
        if (!itext_has(a, want) && !itext_has(b, want))
            continue;
        item_rows(v, k, (int)i);
        listed++;
    }
    const bool parts = p->kind == P_STORE || p->kind == P_CACHE;
    if (!listed)
        irow_note(&v->right, k->items.n ? "Nothing here has this in it" : nothing_in(p), INK_DIM);
    if (parts && k->skip > 0) {
        IRow* r = irow_add(&v->right, IR_OWN, NULL, 0);
        r->id   = -1;
        irow_text(r, tr_text(S("Those before")), INK_NAME);
    }
    if (parts && k->skip + (f64)k->items.n < k->total) {
        IRow* r = irow_add(&v->right, IR_OWN, NULL, 0);
        r->id   = -2;
        irow_text(r,
                  arena_printf(&v->rows, tr("More: %.0f of %.0f are shown"),
                               k->skip + (f64)k->items.n, k->total),
                  INK_NAME);
    }
}

/**
 * Take the next attribute off a cookie line.
 * @param line (Str*)
 * @param name (Str*)
 * @param value (Str*)
 * @return (bool)
 */
static bool next_part(Str* line, Str* name, Str* value) {
    if (!line->n)
        return false;
    const ptrdiff_t end = str_find_ch(*line, ';');
    const Str one       = str_trim(end < 0 ? *line : str_sub(*line, 0, (size_t)end));
    const ptrdiff_t is  = str_find_ch(one, '=');
    *line               = end < 0 ? S("") : str_sub(*line, (size_t)end + 1, line->n);
    *name               = is < 0 ? one : str_trim(str_sub(one, 0, (size_t)is));
    *value              = is < 0 ? S("") : str_trim(str_sub(one, (size_t)is + 1, one.n));
    return true;
}

/**
 * Store or delete a cookie.
 * @param v (Inspect*)
 * @param s (const KeptSite*)
 * @param line (Str) as a server would set it
 * @param apart (const char*) the site that keeps it for itself, or NULL
 * @param gone (bool)
 * @return (bool)
 */
static bool send_cookie(Inspect* v, const KeptSite* s, Str line, const char* apart, bool gone) {
    Str name = S(""), value = S(""), key, text;
    Buf b = {0};
    if (!next_part(&line, &name, &value) || !name.n) {
        return false;
    }
    dev_put(&b, "{'name':%s,'value':%s,'url':%z", name, value, s->url);
    while (next_part(&line, &key, &text)) {
        char num[24];
        if (str_ieq(key, S("domain")))
            dev_put(&b, ",'domain':%s", text);
        else if (str_ieq(key, S("path")))
            dev_put(&b, ",'path':%s", text);
        else if (str_ieq(key, S("max-age"))) {
            snprintf(num, sizeof num, STR_FMT, (int)MIN(text.n, 20), text.p);
            dev_put(&b, ",'expires':%f", wall_ms() / 1000 + strtod(num, NULL));
        } else if (str_ieq(key, S("secure")))
            dev_put(&b, ",'secure':true");
        else if (str_ieq(key, S("httponly")))
            dev_put(&b, ",'httpOnly':true");
        else if (str_ieq(key, S("samesite")))
            dev_put(&b, ",'sameSite':%s", text);
    }
    if (apart)
        dev_put(&b, ",'partitionKey':{'topLevelSite':%z,'hasCrossSiteAncestor':false}", apart);
    buf_putc(&b, '}');
    const bool ok = inspect_ask(v, gone ? "Network.deleteCookies" : "Network.setCookie", "%r",
                                buf_str(&b)) != NULL;
    buf_free(&b);
    return ok;
}

/**
 * Note whether a change went well, and look again.
 * @param v (Inspect*)
 * @param why (const char*) NULL: it did
 * @return (bool) it did
 */
static bool changed(Inspect* v, const char* why) {
    Keep* k = own(v);
    free(k->wrong);
    k->wrong  = why ? str_dupz(str_c(why)) : NULL;
    k->fresh  = false;
    k->looked = 0;
    v->stale  = true;
    return !why;
}

/**
 * InspectPanel.done: the edit field was entered.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param text (Str)
 * @return (bool)
 */
static bool done(Win* w, Inspect* v, Str text) {
    Keep* k        = own(v);
    const Place* p = here(k);
    const Item* x  = !k->adds && k->chosen >= 0 ? k->items.p[k->chosen] : NULL;
    UNUSED(w);
    if (!p || (!x && !k->adds))
        return true;
    const KeptSite* s = &k->sites.p[p->site];
    if (p->kind == P_COOKIES) {
        const bool ok = send_cookie(v, s, text, x ? x->apart : NULL, false);
        if (ok && x) {
            Str was = str_c(x->line), now = text, a, b, c, d;
            if (next_part(&was, &a, &b) && next_part(&now, &c, &d) && !str_eq(a, c))
                send_cookie(v, s, str_c(x->line), x->apart, true);
        }
        return changed(v, ok ? NULL : "The site could not have set such a cookie");
    }
    const ptrdiff_t is = x ? -1 : str_find_ch(text, '=');
    if (!x && is <= 0)
        return changed(v, "Write a name, = and a value");
    const Str name  = x ? str_c(x->name) : str_trim(str_sub(text, 0, (size_t)is));
    const Str value = x ? text : str_sub(text, (size_t)is + 1, text.n);
    return changed(v, inspect_ask(v, "DOMStorage.setDOMStorageItem",
                                  "{'frameId':%z,'isLocalStorage':%b,'key':%s,'value':%s}",
                                  s->frame, p->kind == P_LOCAL, name, value)
                          ? NULL
                          : "There is no room for this");
}

/**
 * Open the field for the chosen item, or for a new one.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param adds (bool)
 * @return (void)
 */
static void open_field(Win* w, Inspect* v, bool adds) {
    Keep* k        = own(v);
    const Place* p = here(k);
    const Item* x  = !adds && k->chosen >= 0 ? k->items.p[k->chosen] : NULL;
    if (!p || p->kind < P_COOKIES || p->kind > P_SESSION || (!adds && !x))
        return;
    const Str text = !x ? S("") : str_c(p->kind == P_COOKIES ? x->line : x->value);
    if (str_find_ch(text, '\n') >= 0) {
        set_z(&k->wrong, S("A value of several lines cannot be changed here"));
        v->stale = true;
        return;
    }
    k->adds = adds;
    inspect_edit_text(w, v, "storage", text, false);
}

/**
 * Delete the chosen item.
 * @param v (Inspect*)
 * @return (void)
 */
static void drop_item(Inspect* v) {
    Keep* k        = own(v);
    const Place* p = here(k);
    if (!p || k->chosen < 0 || k->chosen >= (int)k->items.n)
        return;
    const Item* x     = k->items.p[k->chosen];
    const KeptSite* s = &k->sites.p[p->site];
    bool ok           = false;
    if (p->kind == P_COOKIES)
        ok = send_cookie(v, s, str_c(x->line), x->apart, true);
    else if (p->kind == P_LOCAL || p->kind == P_SESSION)
        ok = inspect_ask(v, "DOMStorage.removeDOMStorageItem",
                         "{'frameId':%z,'isLocalStorage':%b,'key':%z}", s->frame,
                         p->kind == P_LOCAL, x->name);
    else if (p->kind == P_STORE)
        ok = inspect_ask(v, "IndexedDB.deleteObjectStoreEntries",
                         "{'frameId':%z,'databaseName':%z,'objectStoreName':%z,'id':%z}", s->frame,
                         p->name, p->part, x->id);
    else if (p->kind == P_CACHE)
        ok = inspect_ask(v, "CacheStorage.deleteEntry", "{'cacheId':%z,'request':%z,'id':%z}",
                         p->part, x->name, x->id);
    else if (p->kind == P_WORKERS)
        ok = inspect_ask(v, "ServiceWorker.unregister", "{'frameId':%z,'scopeURL':%z}", s->frame,
                         x->id);
    changed(v, ok ? NULL : "The page is working on this. Try again");
}

/**
 * Delete all that is in a place.
 * @param v (Inspect*)
 * @param k (Keep*)
 * @param p (const Place*)
 * @return (bool)
 */
static bool wipe(Inspect* v, Keep* k, const Place* p) {
    const KeptSite* s = &k->sites.p[p->site];
    bool ok           = true;
    if (p->kind == P_LOCAL || p->kind == P_SESSION)
        return inspect_ask(v, "DOMStorage.clear", "{'frameId':%z,'isLocalStorage':%b}", s->frame,
                           p->kind == P_LOCAL);
    if (p->kind == P_DB)
        return inspect_ask(v, "IndexedDB.deleteDatabase", "{'frameId':%z,'databaseName':%z}",
                           s->frame, p->name);
    if (p->kind == P_STORE)
        return inspect_ask(v, "IndexedDB.clearObjectStore",
                           "{'frameId':%z,'databaseName':%z,'objectStoreName':%z}", s->frame,
                           p->name, p->part);
    if (p->kind == P_CACHE)
        return inspect_ask(v, "CacheStorage.deleteCache", "{'cacheId':%z}", p->part);
    drop_items(k);
    if (p->kind == P_COOKIES)
        ask_cookies(v, k, s);
    else
        ask_workers(v, k, s->frame);
    for (size_t i = 0; i < k->items.n; i++) {
        const Item* x = k->items.p[i];
        ok &= p->kind == P_COOKIES
                  ? send_cookie(v, s, str_c(x->line), x->apart, true)
                  : inspect_ask(v, "ServiceWorker.unregister", "{'frameId':%z,'scopeURL':%z}",
                                s->frame, x->id) != NULL;
    }
    return ok;
}

/**
 * Delete all that is in the chosen place; for a site all that it keeps.
 * @param v (Inspect*)
 * @return (void)
 */
static void wipe_here(Inspect* v) {
    Keep* k        = own(v);
    const Place* p = here(k);
    bool ok        = p != NULL;
    if (p && p->kind == P_SITE) {
        const int site = p->site;
        for (size_t i = 0; i < k->places.n; i++) {
            const Place* q = &k->places.p[i];
            if (q->site == site && q->kind != P_SITE && q->kind != P_STORE)
                ok &= wipe(v, k, q);
        }
    } else if (p)
        ok = wipe(v, k, p);
    changed(v, ok ? NULL : "Not everything could be deleted: the page is working on it. Try again");
}

/**
 * Show another place.
 * @param v (Inspect*)
 * @param at (int)
 * @return (void)
 */
static void go(Inspect* v, int at) {
    Keep* k = own(v);
    if (at < 0 || at >= (int)k->places.n)
        return;
    k->at     = at;
    k->skip   = 0;
    k->chosen = -1;
    free(k->wrong);
    k->wrong        = NULL;
    v->right.scroll = 0;
    drop_items(k);
    ask_items(v, k);
    v->stale = true;
}

/**
 * InspectPanel.row.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (IRow)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void row(Win* w, Inspect* v, IRow r, IPart on, int clicks) {
    Keep* k = own(v);
    Item* x = r.at;
    if (!x && r.id >= 0) {
        go(v, r.id);
        return;
    }
    v->stale = true;
    if (!x) {
        k->skip         = MAX(0, k->skip + (r.id == -1 ? -ROWS : ROWS));
        v->right.scroll = 0;
        drop_items(k);
        ask_items(v, k);
        return;
    }
    k->chosen = r.id;
    if (on == ION_FOLD) {
        if (x->val)
            inspect_open_value(v, x->val);
        else
            x->open = !x->open;
    } else if (clicks == 2)
        open_field(w, v, false);
}

/**
 * InspectPanel.edit: go through the places and the items with the keys.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool edit(Win* w, Inspect* v, Str cmd) {
    const int by = str_eq(cmd, S("moveUp")) ? -1 : str_eq(cmd, S("moveDown")) ? 1 : 0;
    UNUSED(w);
    if (!by)
        return false;
    go(v, own(v)->at + by);
    return true;
}

/**
 * InspectPanel.key: Backspace deletes the item that is chosen.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param e (const KeyInfo*)
 * @param dn (bool)
 * @return (bool)
 */
static bool key(Win* w, Inspect* v, const KeyInfo* e, bool dn) {
    const Keep* k = v->own[INSPECT_STORAGE];
    if (w->focus != FOCUS_INSPECT || v->field != IF_NONE || !v->side || !k ||
        (!str_ieq(e->key, S("backspace")) && !str_ieq(e->key, S("delete"))))
        return false;
    if (dn && !v->stale && v->right.sel >= 0 && v->right.sel < (int)v->right.rows.n) {
        const IRow* r = &v->right.rows.p[v->right.sel];
        if (r->kind == IR_OWN && r->at) {
            own(v)->chosen = r->id;
            drop_item(v);
        }
    }
    return true;
}

/**
 * InspectPanel.tools.
 * @param v (const Inspect*)
 * @param out (ITool*)
 * @return (int)
 */
static int tools(const Inspect* v, ITool* out) {
    const Keep* k  = v->own[INSPECT_STORAGE];
    const Place* p = here(k);
    const bool one = k && k->chosen >= 0;
    int n          = 0;
    if (!p)
        return 0;
    out[n++] = (ITool){.name = "Refresh", .id = DO_REFRESH};
    if (p->kind >= P_COOKIES && p->kind <= P_SESSION) {
        out[n++] = (ITool){.name = "Add", .hint = "Add an item: name=value", .id = DO_ADD};
        if (one)
            out[n++] = (ITool){.name = "Change", .id = DO_EDIT};
    }
    if (p->kind == P_WORKERS && one) {
        out[n++] = (ITool){.name = "Update", .hint = "Look for a newer version", .id = DO_UPDATE};
        out[n++] = (ITool){.name = "Stop", .hint = "It starts again when needed", .id = DO_STOP};
        out[n++] = (ITool){
            .name = "Take over", .hint = "The version that waits becomes active", .id = DO_SKIP};
    }
    if (one)
        out[n++] = (ITool){.name = p->kind == P_WORKERS ? "Unregister" : "Delete", .id = DO_DROP};
    out[n++] = (ITool){.name = p->kind == P_SITE ? "Delete all of this site" : "Delete all",
                       .id   = DO_WIPE};
    return n;
}

/**
 * InspectPanel.act.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param id (int)
 * @return (void)
 */
static void act(Win* w, Inspect* v, int id) {
    Keep* k        = own(v);
    const Place* p = here(k);
    if (id == DO_REFRESH)
        changed(v, NULL);
    else if (id == DO_ADD || id == DO_EDIT)
        open_field(w, v, id == DO_ADD);
    else if (id == DO_DROP)
        drop_item(v);
    else if (id == DO_WIPE)
        wipe_here(v);
    else if (p && k->chosen >= 0 && k->chosen < (int)k->items.n) {
        const char* what = id == DO_UPDATE ? "ServiceWorker.updateRegistration"
                           : id == DO_STOP ? "ServiceWorker.stopWorker"
                                           : "ServiceWorker.skipWaiting";
        const Json* r    = inspect_ask(v, what, "{'frameId':%z,'scopeURL':%z}",
                                       k->sites.p[p->site].frame, k->items.p[k->chosen]->id);
        changed(v, r ? NULL : "The service worker is not there any more");
    }
}

/**
 * InspectPanel.place: the places have a third of the width.
 * @param v (Inspect*)
 * @param r (Rect)
 * @return (void)
 */
static void place(Inspect* v, Rect r) {
    const f32 left = roundf(MIN(r.w * .34f, 300)), high = roundf(r.h * .38f);
    if (inspect_tall(v)) {
        v->left.r  = (Rect){r.x, r.y, r.w, high};
        v->right.r = (Rect){r.x, r.y + high, r.w, r.h - high};
    } else {
        v->left.r  = (Rect){r.x, r.y, left, r.h};
        v->right.r = (Rect){r.x + left, r.y, r.w - left, r.h};
    }
}

/**
 * InspectPanel.event: the page has stored something.
 * @param v (Inspect*)
 * @param method (Str)
 * @param p (const Json*)
 * @return (void)
 */
static void event(Inspect* v, Str method, const Json* p) {
    Keep* k = v->own[INSPECT_STORAGE];
    if (!k || v->pane != INSPECT_STORAGE)
        return;
    const bool answer = str_eq(method, S("Network.responseReceivedExtraInfo"));
    const Json* h     = answer ? json_get(p, "headers") : NULL;
    bool stores       = str_eq(method, S("DOMStorage.storageChanged"));
    for (const Json* e = h ? h->child : NULL; e && !stores; e = e->next)
        stores = str_ieq(e->key, S("set-cookie"));
    if (stores) {
        k->fresh = false;
        v->stale = true;
    }
}

/**
 * InspectPanel.anew.
 * @param v (Inspect*)
 * @return (void)
 */
static void anew(Inspect* v) {
    Keep* k = v->own[INSPECT_STORAGE];
    if (!k)
        return;
    k->fresh = false;
    k->skip  = 0;
    v->stale |= v->pane == INSPECT_STORAGE;
}

/**
 * InspectPanel.end.
 * @param v (Inspect*)
 * @return (void)
 */
static void end(Inspect* v) {
    Keep* k = v->own[INSPECT_STORAGE];
    if (!k)
        return;
    drop_items(k);
    drop_places(k);
    vec_free(&k->items);
    vec_free(&k->places);
    vec_free(&k->sites);
    free(k->wrong);
    free(k);
    v->own[INSPECT_STORAGE] = NULL;
}

const InspectPanel inspect_storage = {.name  = "Storage",
                                      .find  = "Filter",
                                      .tools = tools,
                                      .act   = act,
                                      .place = place,
                                      .shown = shown,
                                      .look  = look,
                                      .again = again,
                                      .rows  = rows,
                                      .row   = row,
                                      .edit  = edit,
                                      .key   = key,
                                      .done  = done,
                                      .event = event,
                                      .anew  = anew,
                                      .end   = end};
