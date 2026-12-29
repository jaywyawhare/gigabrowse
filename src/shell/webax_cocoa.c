#include "webax_cocoa.h"
#include "cocoa.h"
#include "mirror.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define FORGET 60000
#define M(cls, name, fn, types) class_addMethod(cls, sel_registerName(name), (IMP)fn, types)
#define RECT_ "{CGRect={CGPoint=dd}{CGSize=dd}}"

extern void NSAccessibilityPostNotification(id element, id name);

typedef struct WebRef {
    WebTree* t;
    int i;
    bool seen;
    u8 news;
    u32 is;
    bool on;
    f32 now;
    u64 chosen;
} WebRef;

enum { NEWS_VALUE = 1, NEWS_OPEN = 2, NEWS_CHOSEN = 4, NEWS_WRONG = 8, NEWS_BUSY = 16 };

struct WebTree {
    Win* w;
    WebAx l;
    VEC(id) elems;
    Map known;
    const Document* doc;
    f64 made, asked, wait;
    bool stale;
    WebAxLive* live;
    u64 heard;
    WebAxWatch last;
};

typedef struct Marker {
    const Node* node;
    u32 role, off;
    u32 nth, zero;
} Marker;

static struct {
    CFTypeRef (*make)(CFAllocatorRef, const u8*, CFIndex);
    CFTypeRef (*range)(CFAllocatorRef, CFTypeRef, CFTypeRef);
    CFTypeRef (*start)(CFTypeRef);
    CFTypeRef (*end)(CFTypeRef);
    CFIndex (*length)(CFTypeRef);
    const u8* (*bytes)(CFTypeRef);
    CFTypeID (*type)(void);
    CFTypeID (*range_type)(void);
} tm_;

static WebTree* (*area_tree)(id area);

/**
 * Return an autoreleased NSString for a C string.
 * @param z (const char*)
 * @return (id)
 */
static id ns(const char* z) {
    id s = z ? MSG(id, CLS("NSString"), "stringWithUTF8String:", z) : NULL;
    return s ? s : MSG(id, CLS("NSString"), "string");
}

/**
 * Return an NSNumber for a whole number.
 * @param n (long)
 * @return (id)
 */
static id num(long n) { return MSG(id, CLS("NSNumber"), "numberWithLong:", n); }

/**
 * Return an NSNumber for a truth.
 * @param on (bool)
 * @return (id)
 */
static id yesno(bool on) { return MSG(id, CLS("NSNumber"), "numberWithBool:", (BOOL)on); }

/**
 * Return an empty autoreleased NSMutableArray.
 * @return (id)
 */
static id list_new(void) { return MSG(id, CLS("NSMutableArray"), "array"); }

/**
 * Return what an element stands for, or NULL.
 * @param e (id)
 * @return (WebRef*)
 */
static WebRef* ref_of(id e) {
    void* r = NULL;
    object_getInstanceVariable(e, "ref", &r);
    return r;
}

/**
 * Return the page on show.
 * @param t (const WebTree*)
 * @return (Page*) or NULL
 */
static Page* page_on(const WebTree* t) {
    Tab* tab = t && t->w ? win_tab(t->w) : NULL;
    return tab ? tab->page : NULL;
}

/**
 * Release the elements that are not in the list any more, or all.
 * @param t (WebTree*)
 * @param all (bool)
 * @return (void)
 */
static void drop(WebTree* t, bool all) {
    for (size_t i = 0; i < t->known.cap; i++) {
        if (!t->known.ents[i].used)
            continue;
        id e      = t->known.ents[i].val;
        WebRef* r = ref_of(e);
        if (!all && r->seen)
            continue;
        r->t    = NULL;
        Buf key = {0};
        buf_puts(&key, t->known.ents[i].key);
        map_del(&t->known, buf_str(&key));
        buf_free(&key);
        MSG(void, e, "autorelease");
        i--;
    }
}

/**
 * Tell what of an item is not as it was at the last look.
 * @param was (const WebRef*)
 * @param it (const WebRef*) as it is now
 * @return (u8) NEWS_ bits
 */
static u8 news_of(const WebRef* was, const WebRef* it) {
    u32 other = was->is ^ it->is;
    u8 news   = other & (WAS_EXPANDED | WAS_COLLAPSED) ? NEWS_OPEN : 0;
    if (was->on != it->on || was->now != it->now || was->chosen != it->chosen || other & WAS_MIXED)
        news |= NEWS_VALUE;
    news |= other & WAS_SELECTED ? NEWS_CHOSEN : 0;
    news |= other & WAS_INVALID ? NEWS_WRONG : 0;
    news |= other & WAS_BUSY ? NEWS_BUSY : 0;
    return news;
}

/**
 * Give each item its element: the one it had, or a new one.
 * @param t (WebTree*)
 * @return (void)
 */
static void name_elements(WebTree* t) {
    for (size_t i = 0; i < t->known.cap; i++)
        if (t->known.ents[i].used)
            ref_of(t->known.ents[i].val)->seen = false;
    t->elems.n = 0;
    for (size_t i = 0, again = 0; i < t->l.n; i++) {
        const WebAxItem* it = &t->l.p[i];
        id e                = NULL;
        const bool twin     = i && it->node == it[-1].node && it->role == it[-1].role;
        for (again = twin ? again + 1 : 0; !e; again += !e) {
            char k[60];
            Str key = str_n(k, (size_t)snprintf(k, sizeof k, "%p.%d.%zu", (const void*)it->node,
                                                it->role, again));
            e       = map_get(&t->known, key);
            if (e && ref_of(e)->seen)
                e = NULL;
            else if (!e) {
                e = NEW("CBWebItem");
                object_setInstanceVariable(e, "ref", xcalloc(1, sizeof(WebRef)));
                map_set(&t->known, key, e);
            }
        }
        WebRef* r  = ref_of(e);
        WebRef now = {t, (int)i, true, 0, it->is, it->on, it->now, 0};
        now.chosen = it->role == WAX_POPUP ? webax_mixed(1, str_c(it->value)) : 0;
        now.news   = r->t ? r->news | news_of(r, &now) : 0;
        *r         = now;
        vec_push(&t->elems, e);
    }
    drop(t, false);
}

/**
 * Bring the list up to date, unless the page is at work.
 * @param t (WebTree*)
 * @param exact (bool) it has to be the page as it is now, not that of a moment ago
 * @return (bool) whether there is a page, and with exact, whether the list is that of now
 */
static bool fresh(WebTree* t, bool exact) {
    Page* p           = page_on(t);
    const Document* d = p ? page_document(p) : NULL;
    if (!d || app.in_page)
        return t && t->doc && !exact;
    f64 age   = now_ms() - t->made;
    bool same = t->doc == d && !t->stale;
    t->asked  = now_ms();
    if (same && ((age < t->wait && !exact) || (t->l.stamp == webax_stamp(p) && age < 5000)))
        return true;
    webax_free(&t->l);
    app.in_page++;
    f64 from = now_ms();
    webax_collect(p, &t->l);
    app.in_page--;
    if (t->doc != d) {
        Buf none = {0};
        webax_live_news(t->live, &t->l, d, &none);
        buf_free(&none);
        t->heard = t->l.stamp;
    }
    t->doc   = d;
    t->made  = now_ms();
    t->stale = false;
    name_elements(t);
    t->wait = CLAMP(20 * (now_ms() - from), 250, 3000);
    return true;
}

/**
 * Return the item of an element and its tree, NULL when it is gone.
 * @param e (id)
 * @param t (WebTree**)
 * @return (const WebAxItem*)
 */
static const WebAxItem* item_of(id e, WebTree** t) {
    WebRef* r = ref_of(e);
    if (!r || !r->t || !r->t->w)
        return NULL;
    app_enter(r->t->w->owner);
    fresh(r->t, false);
    if (!r->t || (size_t)r->i >= r->t->l.n)
        return NULL;
    if (t)
        *t = r->t;
    return &r->t->l.p[r->i];
}

/**
 * Return the items directly in one, in an array.
 * @param t (const WebTree*)
 * @param up (int) -1 for those of the page
 * @param role (int) only those with this ARIA role, or -1
 * @return (id)
 */
static id kids_of(const WebTree* t, int up, int role) {
    id out = list_new();
    int hi = up < 0 ? (int)t->l.n : t->l.p[up].end;
    for (int i = up + 1; i < hi; i = t->l.p[i].end)
        if (role < 0 || t->l.p[i].aria == role)
            MSG(void, out, "addObject:", t->elems.p[i]);
    return out;
}

/**
 * Return the elements at the top of the page.
 * @param t (WebTree*)
 * @return (id)
 */
id web_tree_kids(WebTree* t) { return fresh(t, false) ? kids_of(t, -1, -1) : list_new(); }

/**
 * Return a tree for the pages of a window.
 * @param w (Win*)
 * @return (WebTree*)
 */
WebTree* web_tree_new(Win* w) {
    WebTree* t = xcalloc(1, sizeof *t);
    t->w       = w;
    t->wait    = 250;
    t->live    = webax_live_new();
    return t;
}

/**
 * Free a tree and cut its elements off from it, which others may still hold.
 * @param t (WebTree*) may be NULL
 * @return (void)
 */
void web_tree_free(WebTree* t) {
    if (!t)
        return;
    drop(t, true);
    map_free(&t->known);
    vec_free(&t->elems);
    webax_free(&t->l);
    webax_live_free(t->live);
    free(t);
}

/**
 * Look at the page again when next asked.
 * @param t (WebTree*) may be NULL
 * @return (void)
 */
void web_tree_stale(WebTree* t) {
    if (t)
        t->stale = true;
}

/**
 * Turn a place in the window into one on the screen.
 * @param t (const WebTree*)
 * @param r (Rect) window points
 * @return (CGRect)
 */
static CGRect on_screen(const WebTree* t, Rect r) {
    id window = plat_native(t->w);
    return window ? MSG_RECT(window,
                             "convertRectToScreen:", CGRectMake(r.x, t->w->h - r.y - r.h, r.w, r.h))
                  : CGRectZero;
}

/**
 * Return where a place of the page is on the screen.
 * @param t (const WebTree*)
 * @param r (Rect) CSS px
 * @return (CGRect)
 */
static CGRect page_on_screen(const WebTree* t, Rect r) {
    return on_screen(t, webax_rect(t->w, &(WebAxItem){.r = r}));
}

/**
 * Turn a point of the screen into one of the page.
 * @param t (const WebTree*)
 * @param at (CGPoint)
 * @return (Rect) CSS px, only a place
 */
static Rect from_screen(const WebTree* t, CGPoint at) {
    CGRect o = on_screen(t, (Rect){0, 0, 1, 1});
    f32 x = (f32)(at.x - o.origin.x), y = (f32)(o.origin.y + 1 - at.y), sx, sy;
    Page* p = page_on(t);
    f32 z   = page_zoom(p);
    page_scroll_pos(p, &sx, &sy);
    return (Rect){(x - mirror_rect(t->w, t->w->g.page).x) / z + sx, (y - t->w->g.page.y) / z + sy,
                  0, 0};
}

/**
 * Return the smallest element at a point of the screen.
 * @param t (WebTree*)
 * @param screen (CGPoint)
 * @return (id) or NULL
 */
id web_tree_at(WebTree* t, CGPoint screen) {
    if (!fresh(t, false) || !page_on(t))
        return NULL;
    Rect at  = from_screen(t, screen);
    int best = -1;
    f32 area = INFINITY;
    for (int i = 0; (size_t)i < t->l.n; i++) {
        Rect r = t->l.p[i].r;
        if (at.x >= r.x && at.y >= r.y && at.x < r.x + r.w && at.y < r.y + r.h &&
            r.w * r.h <= area) {
            best = i;
            area = r.w * r.h;
        }
    }
    return best >= 0 ? t->elems.p[best] : NULL;
}

/**
 * Return the element that has the focus.
 * @param t (WebTree*) may be NULL
 * @return (id) or NULL
 */
id web_tree_focused(WebTree* t) {
    if (!t || !t->asked || !fresh(t, false))
        return NULL;
    for (size_t i = t->l.n; i-- > 0;)
        if (t->l.p[i].focused)
            return t->elems.p[i];
    return NULL;
}

/**
 * Find the functions of the system for text markers.
 * @return (bool)
 */
static bool have_markers(void) {
    static bool looked;
    if (!looked) {
        looked                   = true;
        *(void**)&tm_.make       = dlsym(RTLD_DEFAULT, "AXTextMarkerCreate");
        *(void**)&tm_.range      = dlsym(RTLD_DEFAULT, "AXTextMarkerRangeCreate");
        *(void**)&tm_.start      = dlsym(RTLD_DEFAULT, "AXTextMarkerRangeCopyStartMarker");
        *(void**)&tm_.end        = dlsym(RTLD_DEFAULT, "AXTextMarkerRangeCopyEndMarker");
        *(void**)&tm_.length     = dlsym(RTLD_DEFAULT, "AXTextMarkerGetLength");
        *(void**)&tm_.bytes      = dlsym(RTLD_DEFAULT, "AXTextMarkerGetBytePtr");
        *(void**)&tm_.type       = dlsym(RTLD_DEFAULT, "AXTextMarkerGetTypeID");
        *(void**)&tm_.range_type = dlsym(RTLD_DEFAULT, "AXTextMarkerRangeGetTypeID");
    }
    return tm_.make && tm_.range && tm_.start && tm_.end && tm_.length && tm_.bytes && tm_.type &&
           tm_.range_type;
}

/**
 * Return a marker for a place in the text.
 * @param t (const WebTree*)
 * @param at (u32)
 * @return (id) or NULL
 */
static id marker(const WebTree* t, u32 at) {
    int i = webax_item_at(&t->l, at);
    if (!have_markers() || !t->l.n)
        return NULL;
    const WebAxItem* it = &t->l.p[i < 0 ? 0 : i];
    Marker m            = {it->node, it->role, at > it->at ? at - it->at : 0, 0, 0};
    for (const WebAxItem* o = t->l.p; o < it; o++)
        m.nth += o->node == it->node && o->role == it->role;
    return MSG(id, (id)tm_.make(NULL, (const u8*)&m, sizeof m), "autorelease");
}

/**
 * Return a range of markers.
 * @param t (const WebTree*)
 * @param from (u32)
 * @param to (u32)
 * @return (id) or NULL
 */
static id marker_range(const WebTree* t, u32 from, u32 to) {
    id a = marker(t, from), b = marker(t, to);
    return a && b ? MSG(id, (id)tm_.range(NULL, (CFTypeRef)a, (CFTypeRef)b), "autorelease") : NULL;
}

/**
 * Turn a marker back into a place in the text.
 * @param t (const WebTree*)
 * @param of (id) whatever the other side has sent
 * @param at (u32*)
 * @return (bool) false when it is none, or what it was in is gone
 */
static bool marker_at(const WebTree* t, id of, u32* at) {
    Marker m;
    if (!of || !have_markers() || CFGetTypeID((CFTypeRef)of) != tm_.type() ||
        tm_.length((CFTypeRef)of) != sizeof m)
        return false;
    memcpy(&m, tm_.bytes((CFTypeRef)of), sizeof m);
    const WebAxItem* last = NULL;
    for (size_t i = 0; i < t->l.n; i++)
        if (t->l.p[i].node == m.node && t->l.p[i].role == m.role) {
            last = &t->l.p[i];
            if (!m.nth--)
                break;
        }
    if (last)
        *at = last->at + MIN(m.off, last->n);
    return last != NULL;
}

/**
 * Turn a range of markers back into two places in the text, in order.
 * @param t (const WebTree*)
 * @param of (id)
 * @param from (u32*)
 * @param to (u32*)
 * @return (bool)
 */
static bool range_at(const WebTree* t, id of, u32* from, u32* to) {
    if (!of || !have_markers() || CFGetTypeID((CFTypeRef)of) != tm_.range_type())
        return false;
    CFTypeRef a = tm_.start((CFTypeRef)of), b = tm_.end((CFTypeRef)of);
    u32 x = 0, y = 0;
    bool ok = a && b && marker_at(t, (id)a, &x) && marker_at(t, (id)b, &y);
    if (a)
        CFRelease(a);
    if (b)
        CFRelease(b);
    *from = MIN(x, y);
    *to   = MAX(x, y);
    return ok;
}

/**
 * Return a stretch of the text.
 * @param t (const WebTree*)
 * @param from (u32)
 * @param to (u32)
 * @return (id) an NSString
 */
static id text_of(const WebTree* t, u32 from, u32 to) {
    u32 n = (u32)t->l.text.n;
    from  = MIN(from, n);
    to    = CLAMP(to, from, n);
    static const u16 none;
    return MSG(id, CLS("NSString"), "stringWithCharacters:length:",
               (const unsigned short*)(to > from ? t->l.text.p + from : &none),
               (unsigned long)(to - from));
}

/**
 * Return a stretch of the text with the languages, links and headings in it.
 * @param t (const WebTree*)
 * @param from (u32)
 * @param to (u32)
 * @return (id) an NSAttributedString
 */
static id styled_text(const WebTree* t, u32 from, u32 to) {
    id s = MSG(id,
               MSG(id, MSG(id, CLS("NSMutableAttributedString"), "alloc"),
                   "initWithString:", text_of(t, from, to)),
               "autorelease");
    to   = MIN(to, (u32)t->l.text.n);
    for (size_t i = 0; i < t->l.n; i++) {
        const WebAxItem* it = &t->l.p[i];
        if (it->at >= to)
            break;
        u32 a = MAX(it->at, from), z = MIN(it->at + it->n, to);
        if (a >= z)
            continue;
        NSRange_ r = {a - from, z - a};
        if (it->lang && it->role == WAX_TEXT)
            MSG(void, s, "addAttribute:value:range:", ns("AXLanguage"), ns(it->lang), r);
        if (it->role == WAX_LINK)
            MSG(void, s, "addAttribute:value:range:", ns("AXLink"), t->elems.p[i], r);
        if (it->role == WAX_HEADING)
            MSG(void, s, "addAttribute:value:range:", ns("AXHeadingLevel"), num(it->level), r);
    }
    return s;
}

/**
 * Return a member of a dictionary.
 * @param d (id)
 * @param key (const char*)
 * @return (id) or NULL
 */
static id member(id d, const char* key) { return MSG(id, d, "objectForKey:", ns(key)); }

/**
 * Tell whether an object is of a class.
 * @param o (id)
 * @param name (const char*)
 * @return (bool)
 */
static bool is_a(id o, const char* name) { return o && MSG(BOOL, o, "isKindOfClass:", CLS(name)); }

/**
 * Find the item of an element that the other side has sent.
 * @param t (const WebTree*)
 * @param e (id)
 * @return (int) -1 when it is none of this page
 */
static int index_of(const WebTree* t, id e) {
    if (!is_a(e, "CBWebItem"))
        return -1;
    WebRef* r = ref_of(e);
    return r && r->t == t && (size_t)r->i < t->l.n ? r->i : -1;
}

/**
 * Answer the rotor: the elements of some kinds from a place on.
 * @param t (const WebTree*)
 * @param q (id) an NSDictionary
 * @param within (int) an item, or -1 for the page
 * @return (id) an array, or NULL when the question is none
 */
static id search(const WebTree* t, id q, int within) {
    if (!is_a(q, "NSDictionary"))
        return NULL;
    id key = member(q, "AXSearchKey"), limit = member(q, "AXResultsLimit"),
       dir = member(q, "AXDirection"), words = member(q, "AXSearchText");
    if (is_a(key, "NSString"))
        key = MSG(id, CLS("NSArray"), "arrayWithObject:", key);
    Str keys[40], text = S("");
    int n = 0;
    for (unsigned long i = 0; is_a(key, "NSArray") && i < MSG(unsigned long, key, "count"); i++) {
        id k = MSG(id, key, "objectAtIndex:", i);
        if (is_a(k, "NSString") && n < (int)ARRAY_LEN(keys))
            keys[n++] = str_c(MSG(const char*, k, "UTF8String"));
    }
    if (is_a(words, "NSString"))
        text = str_c(MSG(const char*, words, "UTF8String"));
    bool forward = !is_a(dir, "NSString") ||
                   strcmp(MSG(const char*, dir, "UTF8String"), "AXDirectionPrevious") != 0;
    long most    = is_a(limit, "NSNumber") ? MSG(long, limit, "longValue") : -1;
    bool near_   = is_a(member(q, "AXImmediateDescendantsOnly"), "NSNumber") &&
                   MSG(BOOL, member(q, "AXImmediateDescendantsOnly"), "boolValue");
    id out       = list_new();
    int i        = index_of(t, member(q, "AXStartElement"));
    for (long found = 0; most < 0 || found < most;) {
        i = webax_search(&t->l, i, forward, keys, n, text, within);
        if (i < 0)
            break;
        if (near_ && t->l.p[i].up != within)
            continue;
        MSG(void, out, "addObject:", t->elems.p[i]);
        found++;
    }
    return out;
}

typedef enum { WANT_LEFT, WANT_RIGHT, WANT_NEXT, WANT_PREVIOUS, WANT_AROUND } Want;

/**
 * Answer a question about the units of the text around a marker.
 * @param t (const WebTree*)
 * @param q (Str) the name of the question
 * @param at (u32)
 * @param done (bool*) set when it is one
 * @return (id)
 */
static id unit_answer(const WebTree* t, Str q, u32 at, bool* done) {
    static const struct {
        const char* name;
        u8 unit, want;
    } asks[] = {
        {"AXNextTextMarkerForTextMarker", WEBAX_CHAR, WANT_NEXT},
        {"AXPreviousTextMarkerForTextMarker", WEBAX_CHAR, WANT_PREVIOUS},
        {"AXLeftWordTextMarkerRangeForTextMarker", WEBAX_WORD, WANT_LEFT},
        {"AXRightWordTextMarkerRangeForTextMarker", WEBAX_WORD, WANT_RIGHT},
        {"AXNextWordEndTextMarkerForTextMarker", WEBAX_WORD, WANT_NEXT},
        {"AXPreviousWordStartTextMarkerForTextMarker", WEBAX_WORD, WANT_PREVIOUS},
        {"AXLineTextMarkerRangeForTextMarker", WEBAX_LINE, WANT_AROUND},
        {"AXLeftLineTextMarkerRangeForTextMarker", WEBAX_LINE, WANT_LEFT},
        {"AXRightLineTextMarkerRangeForTextMarker", WEBAX_LINE, WANT_RIGHT},
        {"AXNextLineEndTextMarkerForTextMarker", WEBAX_LINE, WANT_NEXT},
        {"AXPreviousLineStartTextMarkerForTextMarker", WEBAX_LINE, WANT_PREVIOUS},
        {"AXSentenceTextMarkerRangeForTextMarker", WEBAX_SENTENCE, WANT_AROUND},
        {"AXNextSentenceEndTextMarkerForTextMarker", WEBAX_SENTENCE, WANT_NEXT},
        {"AXPreviousSentenceStartTextMarkerForTextMarker", WEBAX_SENTENCE, WANT_PREVIOUS},
        {"AXParagraphTextMarkerRangeForTextMarker", WEBAX_PARAGRAPH, WANT_AROUND},
        {"AXNextParagraphEndTextMarkerForTextMarker", WEBAX_PARAGRAPH, WANT_NEXT},
        {"AXPreviousParagraphStartTextMarkerForTextMarker", WEBAX_PARAGRAPH, WANT_PREVIOUS}};

    Page* p = page_on(t);
    for (size_t i = 0; i < ARRAY_LEN(asks); i++) {
        if (!str_eq(q, str_c(asks[i].name)))
            continue;
        WebAxUnit unit = (WebAxUnit)asks[i].unit;
        u32 from, to;
        *done = true;
        if (asks[i].want == WANT_NEXT || asks[i].want == WANT_PREVIOUS)
            return marker(t, webax_step(&t->l, p, at, unit, asks[i].want == WANT_NEXT));
        u32 about = asks[i].want == WANT_LEFT && at ? at - 1 : at;
        webax_around(&t->l, p, about, unit, &from, &to);
        return marker_range(t, from, to);
    }
    return NULL;
}

/**
 * Answer a question that comes with a marker.
 * @param t (const WebTree*)
 * @param q (Str)
 * @param of (id)
 * @param done (bool*)
 * @return (id)
 */
static id marker_answer(const WebTree* t, Str q, id of, bool* done) {
    u32 at;
    if (!str_ends(q, S("ForTextMarker")) && !str_eq(q, S("AXTextMarkerIsValid")))
        return NULL;
    bool good = marker_at(t, of, &at);
    if (str_eq(q, S("AXTextMarkerIsValid"))) {
        *done = true;
        return yesno(good);
    }
    if (!good)
        return NULL;
    if (str_eq(q, S("AXIndexForTextMarker"))) {
        *done = true;
        return num(at);
    }
    if (str_eq(q, S("AXUIElementForTextMarker"))) {
        *done = true;
        int i = webax_item_at(&t->l, at);
        return i >= 0 ? t->elems.p[i] : NULL;
    }
    return unit_answer(t, q, at, done);
}

/**
 * Return a rectangle as AppKit wraps it.
 * @param r (CGRect)
 * @return (id) an NSValue
 */
static id boxed(CGRect r) { return MSG(id, CLS("NSValue"), "valueWithRect:", r); }

/**
 * Answer a question that comes with a range of markers.
 * @param t (const WebTree*)
 * @param q (Str)
 * @param of (id)
 * @param done (bool*)
 * @return (id)
 */
static id range_answer(const WebTree* t, Str q, id of, bool* done) {
    u32 from, to;
    if (!str_ends(q, S("ForTextMarkerRange")) || !range_at(t, of, &from, &to))
        return NULL;
    *done = true;
    if (str_eq(q, S("AXStringForTextMarkerRange")))
        return text_of(t, from, to);
    if (str_eq(q, S("AXAttributedStringForTextMarkerRange")))
        return styled_text(t, from, to);
    if (str_eq(q, S("AXLengthForTextMarkerRange")))
        return num(to - from);
    if (str_eq(q, S("AXBoundsForTextMarkerRange")))
        return boxed(page_on_screen(t, webax_bounds(&t->l, page_on(t), from, to)));
    *done = false;
    return NULL;
}

/**
 * Return the cell of a table at a place, one that spans it too.
 * @param t (const WebTree*)
 * @param table (int)
 * @param at (id) an NSArray of column and row
 * @return (id) or NULL
 */
static id cell_at(const WebTree* t, int table, id at) {
    if (!is_a(at, "NSArray") || MSG(unsigned long, at, "count") != 2)
        return NULL;
    id x = MSG(id, at, "objectAtIndex:", 0UL), y = MSG(id, at, "objectAtIndex:", 1UL);
    if (!is_a(x, "NSNumber") || !is_a(y, "NSNumber"))
        return NULL;
    long col = MSG(long, x, "longValue"), row = MSG(long, y, "longValue");
    for (int i = table + 1; i < t->l.p[table].end; i++) {
        const WebAxItem* it = &t->l.p[i];
        if (it->cols && col >= it->col && col < it->col + it->cols && row >= it->row &&
            row < it->row + it->rows)
            return t->elems.p[i];
        if (it->cols)
            i = it->end - 1;
    }
    return NULL;
}

/**
 * Return a range as AppKit wraps it.
 * @param from (u32)
 * @param to (u32)
 * @return (id) an NSValue
 */
static id span_of(u32 from, u32 to) {
    return MSG(id, CLS("NSValue"), "valueWithRange:", ((NSRange_){from, to - from}));
}

/**
 * Cut a rectangle where the field ends that it is in, unless it is scrolled out of it.
 * @param it (const WebAxItem*)
 * @param r (Rect)
 * @return (Rect)
 */
static Rect seen_part(const WebAxItem* it, Rect r) {
    Rect in = rect_intersect(r, it->r);
    return it->role == WAX_TEXT || rect_empty(in) ? r : in;
}

/**
 * Answer the questions about the text of one field by number.
 * @param t (const WebTree*)
 * @param i (int)
 * @param q (Str)
 * @param of (id) an NSValue with a range, or an NSNumber
 * @param done (bool*)
 * @return (id)
 */
static id field_answer(const WebTree* t, int i, Str q, id of, bool* done) {
    const WebAxItem* it = &t->l.p[i];
    if (it->role != WAX_FIELD && it->role != WAX_AREA && it->role != WAX_TEXT)
        return NULL;
    Page* p = page_on(t);
    u32 a, z;
    *done = true;
    if (is_a(of, "NSNumber")) {
        long k = CLAMP(MSG(long, of, "longValue"), 0, (long)it->n);
        if (str_eq(q, S("AXLineForIndex")))
            return num(webax_field_line(&t->l, p, i, (u32)k));
        if (str_eq(q, S("AXRangeForLine")))
            return webax_field_line_range(&t->l, p, i, (int)k, &a, &z) ? span_of(a, z) : NULL;
        if (str_eq(q, S("AXRangeForIndex"))) {
            webax_around(&t->l, p, it->at + (u32)k, WEBAX_CHAR, &a, &z);
            return span_of(a - it->at, z - it->at);
        }
        if (str_eq(q, S("AXStyleRangeForIndex")))
            return span_of(0, it->n);
    }
    if (str_eq(q, S("AXRangeForPosition")) && is_a(of, "NSValue")) {
        Rect at = from_screen(t, MSG(CGPoint, of, "pointValue"));
        u32 off = 0;
        if (!webax_offset_at(&t->l, p, at.x, at.y, &off) || off < it->at || off > it->at + it->n)
            return NULL;
        webax_around(&t->l, p, off, WEBAX_CHAR, &a, &z);
        return span_of(a - it->at, z - it->at);
    }
    if (is_a(of, "NSValue") && !is_a(of, "NSNumber")) {
        NSRange_ r = MSG(NSRange_, of, "rangeValue");
        u32 from = it->at + (u32)MIN(r.location, it->n), left = it->at + it->n - from;
        u32 to = from + (u32)MIN(r.length, left);
        if (str_eq(q, S("AXStringForRange")))
            return text_of(t, from, to);
        if (str_eq(q, S("AXAttributedStringForRange")))
            return styled_text(t, from, to);
        if (str_eq(q, S("AXBoundsForRange")))
            return boxed(page_on_screen(t, seen_part(it, webax_bounds(&t->l, p, from, to))));
    }
    *done = false;
    return NULL;
}

/**
 * Answer a question with a parameter.
 * @param t (WebTree*)
 * @param i (int) the item that is asked, -1 for the page
 * @param q (Str)
 * @param of (id)
 * @param done (bool*) whether it was one of ours
 * @return (id)
 */
static id answer(WebTree* t, int i, Str q, id of, bool* done) {
    if (str_eq(q, S("AXUIElementsForSearchPredicate"))) {
        *done = true;
        return search(t, of, i);
    }
    if (str_eq(q, S("AXUIElementCountForSearchPredicate"))) {
        *done    = true;
        id found = search(t, of, i);
        return num(found ? (long)MSG(unsigned long, found, "count") : 0);
    }
    if (str_eq(q, S("AXTextMarkerRangeForUIElement"))) {
        int k = index_of(t, of);
        *done = true;
        return k >= 0 ? marker_range(t, t->l.p[k].at, t->l.p[k].at + t->l.p[k].n)
               : of == plat_web_area(t->w) ? marker_range(t, 0, (u32)t->l.text.n)
                                           : NULL;
    }
    if (str_eq(q, S("AXTextMarkerForIndex")) && is_a(of, "NSNumber")) {
        *done = true;
        return marker(t, (u32)CLAMP(MSG(long, of, "longValue"), 0, (long)t->l.text.n));
    }
    if (str_eq(q, S("AXTextMarkerForPosition")) && is_a(of, "NSValue")) {
        Rect at = from_screen(t, MSG(CGPoint, of, "pointValue"));
        u32 off;
        *done = true;
        return webax_offset_at(&t->l, page_on(t), at.x, at.y, &off) ? marker(t, off) : NULL;
    }
    if (str_eq(q, S("AXTextMarkerRangeForUnorderedTextMarkers")) && is_a(of, "NSArray") &&
        MSG(unsigned long, of, "count") == 2) {
        u32 a, b;
        *done = true;
        return marker_at(t, MSG(id, of, "objectAtIndex:", 0UL), &a) &&
                       marker_at(t, MSG(id, of, "objectAtIndex:", 1UL), &b)
                   ? marker_range(t, MIN(a, b), MAX(a, b))
                   : NULL;
    }
    if (i >= 0 && str_eq(q, S("AXCellForColumnAndRow"))) {
        *done = true;
        return cell_at(t, i, of);
    }
    id out = marker_answer(t, q, of, done);
    if (!*done)
        out = range_answer(t, q, of, done);
    if (!*done && i >= 0)
        out = field_answer(t, i, q, of, done);
    return out;
}

/**
 * Return the header cells of a table, or those of one cell.
 * @param t (const WebTree*)
 * @param table (int)
 * @param cell (int) or -1 for all
 * @param role (AriaRole) ARIA_columnheader or ARIA_rowheader
 * @return (id)
 */
static id headers(const WebTree* t, int table, int cell, AriaRole role) {
    id out              = list_new();
    const WebAxItem* of = cell >= 0 ? &t->l.p[cell] : NULL;
    for (int i = table + 1; i < t->l.p[table].end; i++) {
        const WebAxItem* it = &t->l.p[i];
        if (!it->cols)
            continue;
        bool col = role == ARIA_columnheader,
             hit = !of || (i != cell &&
                           (col ? it->col < of->col + of->cols && of->col < it->col + it->cols
                                : it->row < of->row + of->rows && of->row < it->row + it->rows));
        if (it->aria == role && hit)
            MSG(void, out, "addObject:", t->elems.p[i]);
        i = it->end - 1;
    }
    return out;
}

/**
 * Return the table that an item is in, or is.
 * @param t (const WebTree*)
 * @param i (int)
 * @return (int) -1 when there is none
 */
static int table_of(const WebTree* t, int i) {
    for (; i >= 0; i = t->l.p[i].up)
        if (t->l.p[i].aria == ARIA_table || t->l.p[i].aria == ARIA_grid ||
            t->l.p[i].aria == ARIA_treegrid)
            return i;
    return -1;
}

/**
 * Return the rows of a table.
 * @param t (const WebTree*)
 * @param table (int)
 * @return (id)
 */
static id rows_of(const WebTree* t, int table) {
    id out = list_new();
    for (int i = table + 1; i < t->l.p[table].end; i++)
        if (t->l.p[i].aria == ARIA_row || t->l.p[i].aria == ARIA_treeitem) {
            MSG(void, out, "addObject:", t->elems.p[i]);
            i = t->l.p[i].aria == ARIA_row ? t->l.p[i].end - 1 : i;
        }
    return out;
}

/**
 * Return what is selected in a list, a tree, a table or the like, not in one that is in it.
 * @param t (const WebTree*)
 * @param i (int)
 * @return (id)
 */
static id chosen_in(const WebTree* t, int i) {
    id out = list_new();
    for (int k = i + 1; k < t->l.p[i].end; k++) {
        const WebAxItem* it = &t->l.p[k];
        if (it->is & WAS_SELECTED)
            MSG(void, out, "addObject:", t->elems.p[k]);
        if (it->count && it->role == WAX_GROUP && it->aria != ARIA_treeitem &&
            it->aria != ARIA_group)
            k = it->end - 1;
    }
    return out;
}

/**
 * Answer for what the cells of a table have.
 * @param t (const WebTree*)
 * @param i (int)
 * @param q (Str)
 * @param done (bool*)
 * @return (id)
 */
static id cell_value(const WebTree* t, int i, Str q, bool* done) {
    const WebAxItem* it = &t->l.p[i];
    int table           = table_of(t, i);
    *done               = it->cols && table >= 0;
    if (!*done)
        return NULL;
    if (str_eq(q, S("AXRowIndexRange")))
        return MSG(id, CLS("NSValue"), "valueWithRange:",
                   ((NSRange_){(unsigned long)it->row, (unsigned long)it->rows}));
    if (str_eq(q, S("AXColumnIndexRange")))
        return MSG(id, CLS("NSValue"), "valueWithRange:",
                   ((NSRange_){(unsigned long)it->col, (unsigned long)it->cols}));
    if (str_eq(q, S("AXColumnHeaderUIElements")))
        return headers(t, table, i, ARIA_columnheader);
    if (str_eq(q, S("AXRowHeaderUIElements")))
        return headers(t, table, i, ARIA_rowheader);
    if (str_eq(q, S("AXSortDirection")))
        return ns(it->sort > 0   ? "AXAscendingSortDirection"
                  : it->sort < 0 ? "AXDescendingSortDirection"
                                 : "AXUnknownSortDirection");
    *done = false;
    return NULL;
}

/**
 * Answer for what tables and rows have, and lists.
 * @param t (const WebTree*)
 * @param i (int)
 * @param q (Str)
 * @param done (bool*)
 * @return (id)
 */
static id table_value(const WebTree* t, int i, Str q, bool* done) {
    const WebAxItem* it = &t->l.p[i];
    int table           = table_of(t, i);
    *done               = true;
    if (table == i || it->aria == ARIA_tree) {
        if (str_eq(q, S("AXRows")) || str_eq(q, S("AXVisibleRows")))
            return rows_of(t, i);
        if (str_eq(q, S("AXRowCount")))
            return num(it->row);
        if (str_eq(q, S("AXColumnCount")))
            return num(it->col);
        if (str_eq(q, S("AXColumnHeaderUIElements")))
            return headers(t, i, -1, ARIA_columnheader);
        if (str_eq(q, S("AXRowHeaderUIElements")))
            return headers(t, i, -1, ARIA_rowheader);
    }
    if (it->count && it->role == WAX_GROUP && str_eq(q, S("AXSelectedChildren")))
        return chosen_in(t, i);
    if (table == i && str_eq(q, S("AXSelectedRows")))
        return chosen_in(t, i);
    if (it->aria == ARIA_tablist && str_eq(q, S("AXTabs")))
        return kids_of(t, i, ARIA_tab);
    if (it->aria == ARIA_row && str_eq(q, S("AXIndex")))
        return num(it->row);
    if (it->aria == ARIA_treeitem && str_eq(q, S("AXDisclosureLevel")))
        return num(MAX(0, it->level - 1));
    if (it->aria == ARIA_treeitem && str_eq(q, S("AXDisclosing")))
        return yesno(it->is & WAS_EXPANDED);
    *done = false;
    return NULL;
}

/**
 * Answer for the text that the whole page has, and where the selection is.
 * @param t (const WebTree*)
 * @param i (int) an item, or -1 for the page
 * @param q (Str)
 * @param done (bool*)
 * @return (id)
 */
static id text_value(const WebTree* t, int i, Str q, bool* done) {
    u32 lo = i >= 0 ? t->l.p[i].at : 0, hi = i >= 0 ? lo + t->l.p[i].n : (u32)t->l.text.n, a, b;
    *done = true;
    if (str_eq(q, S("AXStartTextMarker")))
        return marker(t, lo);
    if (str_eq(q, S("AXEndTextMarker")))
        return marker(t, hi);
    if (str_eq(q, S("AXSelectedTextMarkerRange")))
        return webax_selection(&t->l, page_on(t), &a, &b) ? marker_range(t, a, b) : NULL;
    if (i < 0 && str_eq(q, S("AXSelectedText")))
        return webax_selection(&t->l, page_on(t), &a, &b) ? text_of(t, a, b) : ns("");
    *done = false;
    return NULL;
}

/**
 * Answer for the value of a field, its length and its caret.
 * @param t (const WebTree*)
 * @param i (int)
 * @param q (Str)
 * @param done (bool*)
 * @return (id)
 */
static id field_value(const WebTree* t, int i, Str q, bool* done) {
    const WebAxItem* it = &t->l.p[i];
    if (it->role != WAX_FIELD && it->role != WAX_AREA && it->role != WAX_TEXT)
        return NULL;
    u32 a = 0, b = 0;
    *done = true;
    if (str_eq(q, S("AXNumberOfCharacters")))
        return num(it->n);
    if (str_eq(q, S("AXVisibleCharacterRange")))
        return span_of(0, it->n);
    *done = it->role != WAX_TEXT &&
            (str_starts(q, S("AXSelectedText")) || str_eq(q, S("AXInsertionPointLineNumber")));
    if (!*done)
        return NULL;
    bool here = webax_field_range(&t->l, page_on(t), i, &a, &b);
    if (str_eq(q, S("AXSelectedTextRange")))
        return span_of(a, b);
    if (str_eq(q, S("AXSelectedText")))
        return it->is & WAS_SECRET ? ns("") : text_of(t, it->at + a, it->at + b);
    if (str_eq(q, S("AXInsertionPointLineNumber")))
        return here ? num(webax_field_line(&t->l, page_on(t), i, a)) : NULL;
    *done = false;
    return NULL;
}

/**
 * Return a text of an item or, when there is none, nothing.
 * @param z (const char*)
 * @return (id) or NULL
 */
static id maybe(const char* z) { return z && *z ? ns(z) : NULL; }

/**
 * Answer for the states and texts of an item that AppKit has no methods for.
 * @param t (const WebTree*)
 * @param it (const WebAxItem*)
 * @param q (Str)
 * @param done (bool*)
 * @return (id)
 */
static id state_value(const WebTree* t, const WebAxItem* it, Str q, bool* done) {
    const struct {
        const char* name;
        u32 is;
        bool here;
    } bits[] = {{"AXExpanded", WAS_EXPANDED, it->is & (WAS_EXPANDED | WAS_COLLAPSED)},
                {"AXRequired", WAS_REQUIRED, true},
                {"AXVisited", WAS_VISITED, it->role == WAX_LINK},
                {"AXHasPopup", WAS_MENU, true},
                {"AXElementBusy", WAS_BUSY, true},
                {"AXARIAAtomic", WAS_ATOMIC, it->is & (WAS_POLITE | WAS_ASSERTIVE)},
                {"AXSelected", WAS_SELECTED, true},
                {"AXModal", WAS_MODAL, true}};

    const struct {
        const char *name, *text;
    } texts[] = {{"AXLanguage", it->lang},
                 {"AXPlaceholderValue", it->hint},
                 {"AXKeyShortcutsValue", it->keys},
                 {"AXARIACurrent", it->current},
                 {"AXARIALive", it->is & WAS_ASSERTIVE ? "assertive"
                                : it->is & WAS_POLITE  ? "polite"
                                                       : NULL}};

    *done = true;
    for (size_t k = 0; k < ARRAY_LEN(bits); k++)
        if (str_eq(q, str_c(bits[k].name)))
            return bits[k].here ? yesno(it->is & bits[k].is) : NULL;
    for (size_t k = 0; k < ARRAY_LEN(texts); k++)
        if (str_eq(q, str_c(texts[k].name)))
            return maybe(texts[k].text);
    if (str_eq(q, S("AXInvalid")))
        return ns(it->is & WAS_INVALID ? "true" : "false");
    if (str_eq(q, S("AXURL")))
        return it->url ? MSG(id, CLS("NSURL"), "URLWithString:", ns(it->url)) : NULL;
    if (str_eq(q, S("AXARIAPosInSet")))
        return it->pos ? num(it->pos) : NULL;
    if (str_eq(q, S("AXARIASetSize")))
        return it->count ? num(it->count) : NULL;
    if (str_eq(q, S("AXTitle")) && (it->role == WAX_LINK || it->role == WAX_HEADING))
        return ns(it->label);
    *done = false;
    return NULL;
}

/**
 * Call an accessibility method that the class above has, for what is not ours.
 * @param self (id)
 * @param c (SEL)
 * @param a (id)
 * @return (id)
 */
static id above(id self, SEL c, id a) {
    struct objc_super s = {self, objc_getClass("NSAccessibilityElement")};
    return ((id (*)(struct objc_super*, SEL, id))objc_msgSendSuper)(&s, c, a);
}

/**
 * Find the tree and the item of an element of ours, the page itself being -1.
 * @param self (id)
 * @param i (int*)
 * @param exact (bool) the list has to be that of now
 * @return (WebTree*) NULL when it is gone
 */
static WebTree* tree_of(id self, int* i, bool exact) {
    WebTree* t = NULL;
    *i         = -1;
    if (!is_a(self, "CBWebItem")) {
        t = area_tree(self);
        return t && fresh(t, exact) && page_on(t) ? t : NULL;
    }
    WebRef* r = ref_of(self);
    if (!r || !(t = r->t) || !t->w)
        return NULL;
    app_enter(t->w->owner);
    if (!page_on(t) || !fresh(t, exact) || !r->t)
        return NULL;
    *i = r->i;
    return (size_t)r->i < t->l.n ? t : NULL;
}

static const struct {
    const char *name, *method;
    bool truth;
} methods[] = {{"AXRole", "accessibilityRole", false},
               {"AXSubrole", "accessibilitySubrole", false},
               {"AXRoleDescription", "accessibilityRoleDescription", false},
               {"AXDescription", "accessibilityLabel", false},
               {"AXHelp", "accessibilityHelp", false},
               {"AXValue", "accessibilityValue", false},
               {"AXValueDescription", "accessibilityValueDescription", false},
               {"AXMinValue", "accessibilityMinValue", false},
               {"AXMaxValue", "accessibilityMaxValue", false},
               {"AXParent", "accessibilityParent", false},
               {"AXChildren", "accessibilityChildren", false},
               {"AXEnabled", "isAccessibilityEnabled", true},
               {"AXFocused", "isAccessibilityFocused", true},
               {"AXSelected", "isAccessibilitySelected", true}};

/**
 * Answer for an attribute that AppKit has a method for.
 * @param self (id)
 * @param t (const WebTree*)
 * @param q (Str)
 * @param done (bool*)
 * @return (id)
 */
static id usual_value(id self, const WebTree* t, Str q, bool* done) {
    *done = true;
    for (size_t k = 0; k < ARRAY_LEN(methods); k++)
        if (str_eq(q, str_c(methods[k].name)))
            return methods[k].truth ? yesno(MSG(BOOL, self, methods[k].method))
                                    : MSG(id, self, methods[k].method);
    if (str_eq(q, S("AXWindow")) || str_eq(q, S("AXTopLevelUIElement")))
        return plat_native(t->w);
    CGRect r = MSG_RECT(self, "accessibilityFrame");
    if (str_eq(q, S("AXPosition")))
        return MSG(id, CLS("NSValue"), "valueWithPoint:", r.origin);
    if (str_eq(q, S("AXSize")))
        return MSG(id, CLS("NSValue"), "valueWithSize:", r.size);
    if (str_eq(q, S("AXFrame")))
        return boxed(r);
    *done = false;
    return NULL;
}

/**
 * Tell whether a question needs places in the document, which only a list of now has.
 * @param q (Str)
 * @return (bool)
 */
static bool wants_places(Str q) {
    return str_starts(q, S("AXSelectedText")) || str_starts(q, S("AXBounds")) ||
           str_starts(q, S("AXInsertion")) || str_starts(q, S("AXRangeFor")) ||
           str_ends(q, S("ForPosition")) || str_starts(q, S("AXLine")) ||
           str_ends(q, S("LineTextMarkerRangeForTextMarker")) || str_starts(q, S("AXNextLine")) ||
           str_starts(q, S("AXPreviousLine"));
}

/**
 * NSAccessibility: return an attribute by name.
 * @param self (id)
 * @param c (SEL)
 * @param name (id)
 * @return (id)
 */
static id attr_value(id self, SEL c, id name) {
    int i;
    Str q      = str_c(MSG(const char*, name, "UTF8String"));
    WebTree* t = tree_of(self, &i, wants_places(q));
    bool done  = false;
    id out     = NULL;
    if (!t)
        return NULL;
    if (i >= 0) {
        out = state_value(t, &t->l.p[i], q, &done);
        if (!done)
            out = cell_value(t, i, q, &done);
        if (!done)
            out = table_value(t, i, q, &done);
        if (!done)
            out = field_value(t, i, q, &done);
    }
    if (!done)
        out = text_value(t, i, q, &done);
    if (!done && i < 0 && str_eq(q, S("AXLoaded"))) {
        out  = yesno(!page_incomplete(page_on(t)));
        done = true;
    }
    if (!done)
        out = usual_value(self, t, q, &done);
    return done ? out : above(self, c, name);
}

/**
 * NSAccessibility: answer a question that has a parameter.
 * @param self (id)
 * @param c (SEL)
 * @param name (id)
 * @param of (id)
 * @return (id)
 */
static id param_value(id self, SEL c, id name, id of) {
    int i;
    Str q      = str_c(MSG(const char*, name, "UTF8String"));
    WebTree* t = tree_of(self, &i, wants_places(q));
    bool done  = false;
    id out     = t ? answer(t, i, q, of, &done) : NULL;
    return out;
}

/**
 * Append names to an array, those above first.
 * @param had (id) an array or NULL
 * @param names (const char* const*)
 * @param n (size_t)
 * @return (id)
 */
static id with_names(id had, const char* const* names, size_t n) {
    id out = had ? MSG(id, CLS("NSMutableArray"), "arrayWithArray:", had) : list_new();
    for (size_t i = 0; i < n; i++)
        if (!MSG(BOOL, out, "containsObject:", ns(names[i])))
            MSG(void, out, "addObject:", ns(names[i]));
    return out;
}

/**
 * NSAccessibility: list the attributes of an element.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id attr_names(id self, SEL c) {
    static const char *const
        all[] = {"AXStartTextMarker", "AXEndTextMarker", "AXSelectedTextMarkerRange", "AXLanguage"},
        *const page[]  = {"AXSelectedText", "AXLoaded"},
        *const items[] = {"AXInvalid",     "AXRequired",    "AXHasPopup",          "AXElementBusy",
                          "AXURL",         "AXVisited",     "AXExpanded",          "AXARIAPosInSet",
                          "AXARIASetSize", "AXARIACurrent", "AXKeyShortcutsValue", "AXTitle"},
        *const live[]  = {"AXARIALive", "AXARIAAtomic"},
        *const field[] = {"AXPlaceholderValue",      "AXNumberOfCharacters",
                          "AXSelectedText",          "AXSelectedTextRange",
                          "AXVisibleCharacterRange", "AXInsertionPointLineNumber"},
        *const table[] = {"AXRows",
                          "AXVisibleRows",
                          "AXRowCount",
                          "AXColumnCount",
                          "AXSelectedRows",
                          "AXColumnHeaderUIElements",
                          "AXRowHeaderUIElements"},
        *const cell[]  = {"AXRowIndexRange", "AXColumnIndexRange", "AXColumnHeaderUIElements",
                          "AXRowHeaderUIElements", "AXSortDirection"},
        *const set[] = {"AXSelectedChildren"}, *const tabs[] = {"AXTabs"},
        *const row[]    = {"AXIndex", "AXDisclosureLevel", "AXDisclosing", "AXSelected"};
    struct objc_super s = {self, objc_getClass("NSAccessibilityElement")};
    id out              = ((id (*)(struct objc_super*, SEL))objc_msgSendSuper)(&s, c);
    out                 = with_names(out, all, ARRAY_LEN(all));
    for (size_t k = 0; k < ARRAY_LEN(methods); k++)
        out = with_names(out, &methods[k].name, 1);
    static const char* const where[] = {"AXPosition", "AXSize", "AXFrame", "AXWindow",
                                        "AXTopLevelUIElement"};
    out                              = with_names(out, where, ARRAY_LEN(where));
    int i;
    WebTree* t = tree_of(self, &i, false);
    if (!t || i < 0)
        return with_names(out, page, ARRAY_LEN(page));
    const WebAxItem* it = &t->l.p[i];
    if (it->role != WAX_TEXT)
        out = with_names(out, items, ARRAY_LEN(items));
    if (it->is & (WAS_POLITE | WAS_ASSERTIVE))
        out = with_names(out, live, ARRAY_LEN(live));
    if (it->role == WAX_FIELD || it->role == WAX_AREA)
        out = with_names(out, field, ARRAY_LEN(field));
    if (table_of(t, i) == i || it->aria == ARIA_tree)
        out = with_names(out, table, ARRAY_LEN(table));
    if (it->count && it->role == WAX_GROUP)
        out = with_names(out, set, ARRAY_LEN(set));
    if (it->aria == ARIA_tablist)
        out = with_names(out, tabs, ARRAY_LEN(tabs));
    if (it->cols)
        out = with_names(out, cell, ARRAY_LEN(cell));
    if (it->aria == ARIA_row || it->aria == ARIA_treeitem)
        out = with_names(out, row, ARRAY_LEN(row));
    return out;
}

/**
 * NSAccessibility: list the questions with a parameter that an element answers.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id param_names(id self, SEL c) {
    static const char *const all[]          = {"AXUIElementsForSearchPredicate",
                                               "AXUIElementCountForSearchPredicate",
                                               "AXTextMarkerRangeForUIElement",
                                               "AXTextMarkerForIndex",
                                               "AXTextMarkerForPosition",
                                               "AXTextMarkerRangeForUnorderedTextMarkers",
                                               "AXTextMarkerIsValid",
                                               "AXIndexForTextMarker",
                                               "AXUIElementForTextMarker",
                                               "AXStringForTextMarkerRange",
                                               "AXAttributedStringForTextMarkerRange",
                                               "AXLengthForTextMarkerRange",
                                               "AXBoundsForTextMarkerRange",
                                               "AXNextTextMarkerForTextMarker",
                                               "AXPreviousTextMarkerForTextMarker",
                                               "AXLeftWordTextMarkerRangeForTextMarker",
                                               "AXRightWordTextMarkerRangeForTextMarker",
                                               "AXNextWordEndTextMarkerForTextMarker",
                                               "AXPreviousWordStartTextMarkerForTextMarker",
                                               "AXLineTextMarkerRangeForTextMarker",
                                               "AXLeftLineTextMarkerRangeForTextMarker",
                                               "AXRightLineTextMarkerRangeForTextMarker",
                                               "AXNextLineEndTextMarkerForTextMarker",
                                               "AXPreviousLineStartTextMarkerForTextMarker",
                                               "AXSentenceTextMarkerRangeForTextMarker",
                                               "AXNextSentenceEndTextMarkerForTextMarker",
                                               "AXPreviousSentenceStartTextMarkerForTextMarker",
                                               "AXParagraphTextMarkerRangeForTextMarker",
                                               "AXNextParagraphEndTextMarkerForTextMarker",
                                               "AXPreviousParagraphStartTextMarkerForTextMarker"},
                             *const text[]  = {"AXStringForRange",  "AXAttributedStringForRange",
                                               "AXBoundsForRange",  "AXLineForIndex",
                                               "AXRangeForLine",    "AXRangeForIndex",
                                               "AXRangeForPosition"},
                             *const table[] = {"AXCellForColumnAndRow"};
    int i;
    WebTree* t = tree_of(self, &i, false);
    id out     = with_names(NULL, all, ARRAY_LEN(all));
    if (t && i >= 0 && (t->l.p[i].role == WAX_FIELD || t->l.p[i].role == WAX_AREA))
        out = with_names(out, text, ARRAY_LEN(text));
    if (t && i >= 0 && table_of(t, i) == i)
        out = with_names(out, table, ARRAY_LEN(table));
    return out;
}

/**
 * Tell whether an item is a field that can be typed into.
 * @param it (const WebAxItem*)
 * @return (bool)
 */
static bool writable(const WebAxItem* it) {
    return (it->role == WAX_FIELD || it->role == WAX_AREA) && !it->disabled &&
           !(it->is & WAS_READONLY);
}

/**
 * NSAccessibility: tell whether an attribute can be set.
 * @param self (id)
 * @param c (SEL)
 * @param name (id)
 * @return (BOOL)
 */
static BOOL attr_settable(id self, SEL c, id name) {
    int i;
    Str q      = str_c(MSG(const char*, name, "UTF8String"));
    WebTree* t = tree_of(self, &i, false);
    if (!t)
        return NO;
    if (str_eq(q, S("AXSelectedTextMarkerRange")))
        return YES;
    if (str_eq(q, S("AXFocused")))
        return i < 0 || webax_can_focus(&t->l.p[i]);
    if (str_eq(q, S("AXValue")) || str_eq(q, S("AXSelectedTextRange")) ||
        str_eq(q, S("AXSelectedText")))
        return i >= 0 && writable(&t->l.p[i]);
    return NO;
}

/**
 * Click an item or only focus it.
 * @param t (WebTree*)
 * @param i (int)
 * @param focus (bool)
 * @return (void)
 */
static void touch(WebTree* t, int i, bool focus) {
    if (t->l.p[i].disabled)
        return;
    t->stale = true;
    win_web_press(t->w, t->l.p[i].node, focus);
    plat_wake();
}

/**
 * Tell whether a part of the page on show has the keyboard.
 * @param w (Win*)
 * @param node (const Node*) compare only
 * @return (bool)
 */
static bool has_keyboard(Win* w, const Node* node) {
    Page* p = win_tab(w) ? win_tab(w)->page : NULL;
    WebAxWatch now;
    if (!p || w->focus != FOCUS_PAGE)
        return false;
    webax_watch(p, &now, true);
    return now.focus == node;
}

/**
 * Type a text into a field in place of what is selected, or of all of it.
 * @param t (WebTree*)
 * @param i (int)
 * @param text (id)
 * @param all (bool)
 * @return (void)
 */
static void write_field(WebTree* t, int i, id text, bool all) {
    Win* w = t->w;
    if (!writable(&t->l.p[i]) || !is_a(text, "NSString") || app.in_page)
        return;
    Str s = str_c(MSG(const char*, text, "UTF8String"));
    u32 a, b;
    const Node* node = t->l.p[i].node;
    if (!webax_field_range(&t->l, page_on(t), i, &a, &b))
        touch(t, i, true);
    if (!has_keyboard(w, node))
        return;
    if (all)
        win_edit(w, "selectAll");
    if (s.n)
        win_insert_text(w, s);
    else
        win_edit(w, "deleteBackward");
    plat_wake();
}

/**
 * NSAccessibility: set an attribute: the selection, the text of a field, the focus.
 * @param self (id)
 * @param c (SEL)
 * @param value (id)
 * @param name (id)
 * @return (void)
 */
static void attr_set(id self, SEL c, id value, id name) {
    int i;
    u32 from, to;
    Str q      = str_c(MSG(const char*, name, "UTF8String"));
    WebTree* t = tree_of(self, &i, true);
    if (!t || app.in_page)
        return;
    if (str_eq(q, S("AXSelectedTextMarkerRange"))) {
        if (range_at(t, value, &from, &to) && webax_select(&t->l, page_on(t), from, to))
            plat_wake();
    } else if (str_eq(q, S("AXFocused"))) {
        if (i >= 0 && is_a(value, "NSNumber") && MSG(BOOL, value, "boolValue") &&
            webax_can_focus(&t->l.p[i]))
            touch(t, i, true);
        else if (i < 0)
            win_focus(t->w, FOCUS_PAGE);
    } else if (i >= 0 && str_eq(q, S("AXSelectedTextRange")) && is_a(value, "NSValue")) {
        NSRange_ r = MSG(NSRange_, value, "rangeValue");
        u32 n = t->l.p[i].n, a = (u32)MIN(r.location, n), b = a + (u32)MIN(r.length, n - a);
        if (writable(&t->l.p[i]) && webax_field_select(&t->l, page_on(t), i, a, b))
            plat_wake();
    } else if (i >= 0 && (str_eq(q, S("AXValue")) || str_eq(q, S("AXSelectedText"))))
        write_field(t, i, value, str_eq(q, S("AXValue")));
}

/**
 * NSAccessibility: return the role of an item.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_role(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    return ns(it ? webax_role(it) : "AXUnknown");
}

/**
 * NSAccessibility: return the subrole of an item.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_subrole(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    return it ? maybe(webax_subrole(it)) : NULL;
}

/**
 * NSAccessibility: return the role of an item in words.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_says(id self, SEL c) {
    extern id NSAccessibilityRoleDescription(id role, id subrole);
    const WebAxItem* it = item_of(self, NULL);
    if (!it)
        return NULL;
    const char* says = webax_says(it);
    return says ? ns(tr_text(str_c(says)).p)
                : NSAccessibilityRoleDescription(ns(webax_role(it)), maybe(webax_subrole(it)));
}

/**
 * NSAccessibility: return the label of an item, empty for text.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_label(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    return ns(it && it->role != WAX_TEXT ? it->label : "");
}

/**
 * NSAccessibility: return the description of an item, what is wrong with it first.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_help(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    if (!it || (!it->error && !it->help))
        return NULL;
    Buf b = {0};
    buf_puts(&b, str_c(it->error ? it->error : ""));
    if (it->error && it->help)
        buf_puts(&b, S(". "));
    buf_puts(&b, str_c(it->help ? it->help : ""));
    buf_putc(&b, 0);
    id out = ns(b.p);
    buf_free(&b);
    return out;
}

/**
 * NSAccessibility: return the value of an item: text, state or heading level.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_value(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    if (!it)
        return NULL;
    if (it->role == WAX_HEADING)
        return num(it->level);
    if (webax_has_state(it))
        return num(it->is & WAS_MIXED ? 2 : it->on);
    if ((it->role == WAX_SLIDER || it->role == WAX_METER) && it->max > it->min)
        return MSG(id, CLS("NSNumber"), "numberWithDouble:", (f64)it->now);
    if (it->aria == ARIA_option)
        return ns(it->label);
    return webax_has_value(it) ? ns(it->value) : NULL;
}

/**
 * NSAccessibility: return the value of a slider in words.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_value_says(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    return it && (it->role == WAX_SLIDER || it->role == WAX_METER) ? maybe(it->value) : NULL;
}

/**
 * NSAccessibility: return the least value of a slider; for the other selector the greatest.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_limit(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    if (!it || it->max <= it->min)
        return NULL;
    bool least = !strcmp(sel_getName(c), "accessibilityMinValue");
    return MSG(id, CLS("NSNumber"), "numberWithDouble:", (f64)(least ? it->min : it->max));
}

/**
 * NSAccessibility: return where an item is on the screen.
 * @param self (id)
 * @param c (SEL)
 * @return (CGRect)
 */
static CGRect web_frame(id self, SEL c) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    return it ? on_screen(t, webax_rect(t->w, it)) : CGRectZero;
}

/**
 * NSAccessibility: return the element an item is in.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_parent(id self, SEL c) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    return !it ? NULL : it->up >= 0 ? t->elems.p[it->up] : plat_web_area(t->w);
}

/**
 * NSAccessibility: return the elements in an item.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id web_children(id self, SEL c) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    return it ? kids_of(t, (int)(it - t->l.p), -1) : list_new();
}

/**
 * NSAccessibility: tell whether an item is enabled.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL web_enabled(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    return it && !it->disabled;
}

/**
 * NSAccessibility: tell whether an item has the keyboard focus.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL web_focused(id self, SEL c) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    return it && it->focused && t->w->focus == FOCUS_PAGE;
}

/**
 * NSAccessibility: tell whether an item is selected in its list or table.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL web_selected(id self, SEL c) {
    const WebAxItem* it = item_of(self, NULL);
    return it && it->is & WAS_SELECTED;
}

/**
 * NSAccessibility: click an item.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL web_press(id self, SEL c) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    if (!it || app.in_page)
        return NO;
    touch(t, (int)(it - t->l.p), false);
    return YES;
}

/**
 * NSAccessibility: focus an item that is a link or a control.
 * @param self (id)
 * @param c (SEL)
 * @param on (BOOL)
 * @return (void)
 */
static void web_set_focused(id self, SEL c, BOOL on) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    if (on && it && webax_can_focus(it) && !app.in_page)
        touch(t, (int)(it - t->l.p), true);
}

/**
 * Press an arrow key in a slider or a field with a number.
 * @param self (id)
 * @param up (bool)
 * @return (BOOL)
 */
static BOOL step_value(id self, bool up) {
    WebTree* t;
    const WebAxItem* it = item_of(self, &t);
    if (!it || (it->role != WAX_SLIDER && it->aria != ARIA_spinbutton) || it->disabled ||
        app.in_page)
        return NO;
    Win* w = t->w;
    touch(t, (int)(it - t->l.p), true);
    KeyInfo k = {.key     = up ? S("ArrowUp") : S("ArrowDown"),
                 .code    = up ? S("ArrowUp") : S("ArrowDown"),
                 .keycode = up ? 38 : 40};
    if (!win_key(w, &k, true))
        win_edit(w, up ? "moveUp" : "moveDown");
    win_key(w, &k, false);
    web_tree_stale(plat_web_tree(w));
    plat_wake();
    return YES;
}

/**
 * NSAccessibility: make the value of an item greater.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL web_more(id self, SEL c) { return step_value(self, true); }

/**
 * NSAccessibility: make the value of an item smaller.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL web_less(id self, SEL c) { return step_value(self, false); }

/**
 * NSAccessibility: list the actions of an item, with the one that brings it into view.
 * @param self (id)
 * @param c (SEL)
 * @return (id)
 */
static id action_names(id self, SEL c) {
    static const char *const show[] = {"AXPress", "AXScrollToVisible"}, *const step[] = {
                                                                            "AXIncrement",
                                                                            "AXDecrement"};
    const WebAxItem* it = item_of(self, NULL);
    id out              = with_names(NULL, show, ARRAY_LEN(show));
    return it && (it->role == WAX_SLIDER || it->aria == ARIA_spinbutton)
               ? with_names(out, step, ARRAY_LEN(step))
               : out;
}

/**
 * NSAccessibility: carry out an action by name.
 * @param self (id)
 * @param c (SEL)
 * @param name (id)
 * @return (void)
 */
static void do_action(id self, SEL c, id name) {
    WebTree* t;
    Str what = str_c(MSG(const char*, name, "UTF8String"));
    if (str_eq(what, S("AXPress")))
        MSG(BOOL, self, "accessibilityPerformPress");
    else if (str_eq(what, S("AXIncrement")) || str_eq(what, S("AXDecrement")))
        step_value(self, str_eq(what, S("AXIncrement")));
    if (!str_eq(what, S("AXScrollToVisible")))
        return;
    const WebAxItem* it = item_of(self, &t);
    Page* p             = it ? page_on(t) : NULL;
    if (!p || app.in_page)
        return;
    app.in_page++;
    webax_reveal(p, it->node);
    app.in_page--;
    plat_wake();
}

/**
 * Free what an element stands for, then the element.
 * @param self (id)
 * @param c (SEL)
 * @return (void)
 */
static void web_dealloc(id self, SEL c) {
    free(ref_of(self));
    struct objc_super s = {self, objc_getClass("NSAccessibilityElement")};
    ((void (*)(struct objc_super*, SEL))objc_msgSendSuper)(&s, c);
}

/**
 * NSAccessibility: say yes.
 * @param self (id)
 * @param c (SEL)
 * @return (BOOL)
 */
static BOOL yes(id self, SEL c) { return YES; }

/**
 * Add the methods that go by the names of attributes to a class.
 * @param x (Class)
 * @return (void)
 */
static void by_name_methods(Class x) {
    M(x, "accessibilityAttributeNames", attr_names, "@@:");
    M(x, "accessibilityAttributeValue:", attr_value, "@@:@");
    M(x, "accessibilityParameterizedAttributeNames", param_names, "@@:");
    M(x, "accessibilityAttributeValue:forParameter:", param_value, "@@:@@");
    M(x, "accessibilityIsAttributeSettable:", attr_settable, "B@:@");
    M(x, "accessibilitySetValue:forAttribute:", attr_set, "v@:@@");
}

/**
 * Let a class answer for a whole page.
 * @param x (Class)
 * @param tree (WebTree* (*)(id area)) finds the page of an element of it, or gives NULL
 * @return (void)
 */
void web_area_methods(Class x, WebTree* (*tree)(id area)) {
    area_tree = tree;
    by_name_methods(x);
}

/**
 * Register CBWebItem, the element of a part of a web page.
 * @return (void)
 */
void web_item_class(void) {
    Class x = objc_allocateClassPair((Class)CLS("NSAccessibilityElement"), "CBWebItem", 0);
    class_addIvar(x, "ref", sizeof(void*), 3, "^v");
    by_name_methods(x);
    M(x, "dealloc", web_dealloc, "v@:");
    M(x, "isAccessibilityElement", yes, "B@:");
    M(x, "accessibilityRole", web_role, "@@:");
    M(x, "accessibilitySubrole", web_subrole, "@@:");
    M(x, "accessibilityRoleDescription", web_says, "@@:");
    M(x, "accessibilityLabel", web_label, "@@:");
    M(x, "accessibilityHelp", web_help, "@@:");
    M(x, "accessibilityValue", web_value, "@@:");
    M(x, "accessibilityValueDescription", web_value_says, "@@:");
    M(x, "accessibilityMinValue", web_limit, "@@:");
    M(x, "accessibilityMaxValue", web_limit, "@@:");
    M(x, "accessibilityFrame", web_frame, RECT_ "@:");
    M(x, "accessibilityParent", web_parent, "@@:");
    M(x, "accessibilityChildren", web_children, "@@:");
    M(x, "isAccessibilityEnabled", web_enabled, "B@:");
    M(x, "isAccessibilityFocused", web_focused, "B@:");
    M(x, "isAccessibilitySelected", web_selected, "B@:");
    M(x, "setAccessibilityFocused:", web_set_focused, "v@:B");
    M(x, "accessibilityPerformPress", web_press, "B@:");
    M(x, "accessibilityPerformIncrement", web_more, "B@:");
    M(x, "accessibilityPerformDecrement", web_less, "B@:");
    M(x, "accessibilityActionNames", action_names, "@@:");
    M(x, "accessibilityPerformAction:", do_action, "v@:@");
    objc_registerClassPair(x);
}

/**
 * Speak the choice of a combobox whose field keeps the focus: "Berlin, 2 of 5".
 * @param t (WebTree*)
 * @param a (const Node*)
 * @return (void)
 */
static void say_choice(WebTree* t, const Node* a) {
    fresh(t, true);
    for (size_t i = 0; i < t->l.n; i++) {
        const WebAxItem* it = &t->l.p[i];
        if (it->node != a)
            continue;
        const char* what = *it->label ? it->label : it->value;
        if (it->pos && it->count)
            access_say(t->w, tr("%s, %d of %d"), what, it->pos, it->count);
        else
            access_say(t->w, "%s", what);
        return;
    }
}

/**
 * Tell of what has changed in the states of elements since they were last looked at.
 * @param t (WebTree*)
 * @return (void)
 */
static void tell_states(WebTree* t) {
    static const char* const names[] = {"AXValueChanged", "AXExpandedChanged", NULL,
                                        "AXInvalidStatusChanged", "AXElementBusyChanged"};
    int left                         = 40;
    for (size_t i = 0; i < t->l.n && i < t->elems.n; i++) {
        WebRef* r = ref_of(t->elems.p[i]);
        u8 news   = r->news;
        r->news   = 0;
        for (int k = 0; news >> k && left > 0; k++)
            if (news >> k & 1 && names[k]) {
                NSAccessibilityPostNotification(t->elems.p[i], ns(names[k]));
                left--;
            }
        int up = t->l.p[i].up;
        while (up >= 0 && !t->l.p[up].count)
            up = t->l.p[up].up;
        if (news & NEWS_CHOSEN && up >= 0 && left-- > 0)
            NSAccessibilityPostNotification(t->elems.p[up], ns("AXSelectedChildrenChanged"));
    }
}

/**
 * Tell of a change of the focus, or of the text and the caret of what has it.
 * @param t (WebTree*)
 * @param now (const WebAxWatch*)
 * @return (void)
 */
static void watch_focus(WebTree* t, const WebAxWatch* now) {
    const WebAxWatch was = t->last;
    const bool chose     = now->active != was.active;
    bool moved           = now->focus != was.focus || (chose && !now->types),
         typed = !moved && now->field != was.field, went = !moved && now->range != was.range;
    t->last = *now;
    if (chose && now->active && now->types && now->focus == was.focus)
        say_choice(t, now->active);
    if (!moved && !typed && !went)
        return;
    t->stale = t->stale || moved || typed;
    id at    = web_tree_focused(t);
    if (moved)
        plat_ax_changed(t->w);
    if (typed && at)
        NSAccessibilityPostNotification(at, ns("AXValueChanged"));
    if (went && at)
        NSAccessibilityPostNotification(at, ns("AXSelectedTextChanged"));
}

/**
 * Tell assistive technology what has changed since the last turn.
 * @param t (WebTree*) may be NULL
 * @return (f64) when to look again, in the time of now_ms(); INFINITY: after the next turn
 */
f64 web_tree_watch(WebTree* t) {
    Page* p = t && t->asked && (app.voiceover || now_ms() - t->asked < FORGET) ? page_on(t) : NULL;
    if (!p || app.in_page || !page_document(p))
        return INFINITY;
    const WebAxWatch was = t->last;
    const f64 asked      = t->asked;
    WebAxWatch now;
    webax_watch(p, &now, false);
    watch_focus(t, &now);
    if (now.anchor != was.anchor || now.anchor_off != was.anchor_off || now.caret != was.caret ||
        now.caret_off != was.caret_off) {
        id at = now.edits ? web_tree_focused(t) : NULL;
        NSAccessibilityPostNotification(at ? at : plat_web_area(t->w), ns("AXSelectedTextChanged"));
    }
    f64 again = t->made + t->wait;
    if (t->l.stamp == webax_stamp(p))
        again = INFINITY;
    else if (now_ms() >= again)
        again = fresh(t, true) ? INFINITY : now_ms() + t->wait;
    t->asked = asked;
    tell_states(t);
    if (t->heard == t->l.stamp)
        return again;
    t->heard       = t->l.stamp;
    Buf news       = {0};
    app.say_softly = !webax_live_news(t->live, &t->l, t->doc, &news);
    if (news.n)
        access_say(t->w, STR_FMT, STR_ARG(buf_str(&news)));
    app.say_softly = false;
    buf_free(&news);
    return again;
}
