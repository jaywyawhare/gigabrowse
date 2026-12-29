#include "pages_priv.h"
#include "paint.h"
#include "mirror.h"
#include <math.h>
#include <stdio.h>

#define HUES 8
#define HUE_BG(r, g, b) D(background_color, RGBA(r, g, b, .16))
#define CIRCLE LD(0xffffff, 0x4a4a50)

static const CRule rules[] = {
    R(SEL(CLASS("private")), D(margin_top, PX(28)), D(padding, PX(0), PX(18))),
    R(SEL(CLASS("private"), DESC, TAG(h1)), D(display, KW(flex)), D(align_items, KW(center)),
      D(gap, PX(10)), D(font_size, PX(22))),
    R(SEL(CLASS("private"), DESC, CLASS("glyph")), D(color, LD(0x6a4fc0, 0xb9a5f5))),
    R(SEL(CLASS("private"), DESC, TAG(h2)), D(color, KW(inherit)), D(font_size, PX(14)),
      D(margin, PX(20), PX(0), PX(6))),
    R(SEL(CLASS("private"), DESC, TAG(ul)), D(margin, PX(0)),
      D(padding, PX(0), PX(0), PX(0), PX(18))),
    R(SEL(CLASS("private"), DESC, TAG(li)), D(margin, PX(0), PX(0), PX(5)), D(color, GREY)),
    R(SEL(CLASS("private"), DESC, TAG(b)), D(font_weight, NUM(500)),
      D(color, LD(0x1d1d1f, 0xf1f1f3))),
    R(SEL(CLASS("start")), D(max_width, PX(672)), D(padding, PX(0), PX(16), PX(48))),
    R(SEL(CLASS("top")), D(display, KW(flex)), D(flex_direction, KW(column)),
      D(justify_content, KW(flex_end)), D(align_items, KW(center)),
      D(height, FN(calc, DIM(15, vh), MINUS, PX(4)))),
    R(SEL(CLASS("time")), D(font_size, PX(40)), D(line_height, NUM(1)), D(font_weight, NUM(300)),
      D(letter_spacing, PX(-.5)), D(font_variant_numeric, KW(tabular_nums)),
      D(margin_bottom, PX(18))),
    R(SEL(CLASS("find")), D(display, KW(flex)), D(align_items, KW(center)), D(height, PX(54)),
      D(padding, PX(0), PX(18)), D(gap, PX(14)), D(border_radius, PX(13)), D(font_size, PX(17)),
      D(color, GREY), D(background_color, LD(0xf4f4f6, 0x27272a)), D(cursor, KW(text)),
      D(overflow, KW(hidden)), D(white_space, KW(nowrap))),
    R(SEL(CLASS("find"), IS_(hover)), D(background_color, LD(0xeeeef1, 0x2d2d31))),
    R(SEL(CLASS("find"), DESC, TAG(kbd)), D(margin_left, KW(auto)), D(font_family, KW(inherit)),
      D(font_size, PX(13))),
    R(SEL(CLASS("grid")), D(display, KW(flex)), D(flex_wrap, KW(wrap)),
      D(justify_content, KW(center)), D(margin_top, PX(24))),
    R(SEL(CLASS("tile")), D(position, KW(relative)), D(width, PCT(16.66)),
      D(transition, IDENT("transform"), DIM(.16, s))),
    M(CM_MAX_W(600), SEL(CLASS("tile")), D(width, PCT(25))),
    M(CM_MAX_W(320), SEL(CLASS("tile")), D(width, PCT(50))),
    M(CM_REDUCED_MOTION, SEL(CLASS("tile"), OR, CLASS("tool")), D(transition, KW(none))),
    R(SEL(CLASS("site")), D(display, KW(block)), D(text_align, KW(center)),
      D(padding, PX(14), PX(7), PX(11)), D(border_radius, PX(12))),
    R(SEL(CLASS("tile"), IS_(hover), DESC, CLASS("site")),
      D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("tile"), DESC, CLASS("site"), IS_(active)),
      D(background_color, LD(0xebebee, 0x2f2f33))),
    R(SEL(CLASS("site"), IS_(focus_visible)), D(outline_offset, PX(-2))),
    R(SEL(CLASS("blank"), DESC, TAG(a), IS_(focus_visible)), D(outline_offset, PX(3))),
    R(SEL(CLASS("badge")), D(display, KW(block)), D(width, PX(52)), D(height, PX(52)),
      D(line_height, PX(52)), D(border_radius, PX(13)), D(margin, PX(0), KW(auto), PX(8)),
      D(font_size, PX(21)), D(font_weight, NUM(600))),
    R(SEL(CLASS("fav")), D(background_color, LD(0xf0f0f3, 0x2e2e32)), D(padding, PX(12))),
    R(SEL(CLASS("fav"), DESC, TAG(img)), D(display, KW(block)), D(width, PX(28)), D(height, PX(28)),
      D(border_radius, PX(4))),
    R(SEL(CLASS("tile"), IS_(hover), DESC, CLASS("fav")),
      D(background_color, LD(0xffffff, 0x3a3a3f))),
    M(CM_LIGHT, SEL(CLASS("fav"), CLASS("pale")), DI(background_color, RGB(0x3c3d42))),
    M(CM_DARK, SEL(CLASS("fav"), CLASS("ink")), DI(background_color, RGB(0xe4e4e7))),
    R(SEL(CLASS("name")), D(display, KW(block)), D(font_size, PX(12)), D(line_height, PX(16)),
      ELLIPSIS),
    R(SEL(CLASS("name"), DESC, CLASS("glyph")), D(display, KW(inline_block)),
      D(vertical_align, PX(-1)), D(margin_right, PX(2)), D(color, GREY)),
    R(SEL(CLASS("tool")), D(position, KW(absolute)), D(top, PX(6)), D(width, PX(22)),
      D(height, PX(22)), D(padding, PX(5)), D(border_radius, PX(11)), D(opacity, NUM(0)),
      D(color, GREY), D(background_color, CIRCLE),
      D(box_shadow, PX(0), PX(1), PX(3), RGBA(0, 0, 0, .22)),
      D(transition, KW(opacity), DIM(.12, s))),
    R(SEL(CLASS("tile"), IS_(hover), DESC, CLASS("tool"), OR, CLASS("site"), IS_(focus_visible),
          SIB, CLASS("tool"), OR, CLASS("tool"), IS_(focus_visible)),
      D(opacity, NUM(1))),
    R(SEL(CLASS("tool"), CLASS("held")), D(color, LD(0x0a6cff, 0x6cb1ff))),
    R(SEL(CLASS("tool"), IS_(hover)), D(color, LD(0x1d1d1f, 0xf1f1f3))),
    R(SEL(CLASS("tool"), IS_(active)), D(background_color, LD(0xe4e4e9, 0x5a5a60))),
    R(SEL(CLASS("tool"), CLASS("pin")), D(left, FN(calc, PCT(50), MINUS, PX(39)))),
    R(SEL(CLASS("tool"), CLASS("drop")), D(right, FN(calc, PCT(50), MINUS, PX(39)))),
    R(SEL(CLASS("marks")), D(display, KW(flex)), D(flex_wrap, KW(wrap)),
      D(justify_content, KW(center)), D(gap, PX(2)), D(margin_top, PX(22)), D(padding_top, PX(18)),
      D(border_top, HAIR), D(font_size, PX(13))),
    R(SEL(CLASS("mark")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(7)),
      D(max_width, PX(184)), D(padding, PX(4), PX(10)), D(border_radius, PX(7))),
    R(SEL(CLASS("mark"), DESC, CLASS("t")), D(min_width, PX(0)), ELLIPSIS),
    R(SEL(CLASS("mark"), DESC, CLASS("badge")), D(width, PX(20)), D(height, PX(20)),
      D(line_height, PX(20)), D(border_radius, PX(5)), D(margin, PX(0)), D(padding, PX(2)),
      D(flex, KW(none)), D(font_size, PX(11)), D(text_align, KW(center))),
    R(SEL(CLASS("mark"), DESC, CLASS("badge"), NOT(CLASS("fav"))), D(padding, PX(0))),
    R(SEL(CLASS("mark"), DESC, CLASS("fav")), D(background_color, KW(transparent))),
    R(SEL(CLASS("mark"), DESC, TAG(img)), D(width, PX(16)), D(height, PX(16)),
      D(border_radius, PX(3))),
    R(SEL(CLASS("mark"), IS_(hover)), D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("mark"), IS_(active)), D(background_color, LD(0xebebee, 0x2f2f33))),
    R(SEL(CLASS("blank")), D(text_align, KW(center)), D(color, GREY), D(margin_top, PX(44))),
    R(SEL(CLASS("blank"), DESC, TAG(a)), D(display, KW(inline_block)), D(margin_top, PX(6)),
      D(color, LD(0x0a5ad6, 0x6cb1ff))),
    R(SEL(CLASS("blank"), DESC, TAG(a), IS_(hover)), D(text_decoration, KW(underline))),
    R(SEL(CLASS("hue0")), HUE_BG(61, 111, 217), D(color, LD(0x2b57b5, 0x9dbcff))),
    R(SEL(CLASS("hue1")), HUE_BG(47, 143, 107), D(color, LD(0x1f6b4f, 0x7fd6b3))),
    R(SEL(CLASS("hue2")), HUE_BG(196, 98, 52), D(color, LD(0x99441f, 0xf3ad89))),
    R(SEL(CLASS("hue3")), HUE_BG(122, 86, 194), D(color, LD(0x6340a8, 0xc6adf5))),
    R(SEL(CLASS("hue4")), HUE_BG(190, 64, 116), D(color, LD(0x9b2c59, 0xf5a3c5))),
    R(SEL(CLASS("hue5")), HUE_BG(75, 130, 145), D(color, LD(0x33606d, 0x93cbda))),
    R(SEL(CLASS("hue6")), HUE_BG(150, 120, 40), D(color, LD(0x745a14, 0xe0c57a))),
    R(SEL(CLASS("hue7")), HUE_BG(110, 116, 130), D(color, LD(0x4c515c, 0xbfc4cf))),
};

/**
 * Return what a site is known by here: its host without www., with a port if the address names one.
 * @param url (Str)
 * @return (Str) a slice of it, empty when it has no host
 */
static Str tile_host(Str url) {
    Str h = url_site_of(url);
    return str_starts(h, S("www.")) ? str_sub(h, 4, h.n) : h;
}

typedef struct Rank {
    Str url;
    f64 score, top;
} Rank;

typedef VEC(Rank) Ranks;

/**
 * Order hosts for qsort, the most used first.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_score(const void* a, const void* b) {
    const Rank *x = a, *y = b;
    return x->score != y->score ? (x->score > y->score ? -1 : 1) : str_cmp(x->url, y->url);
}

/**
 * Collect the hosts in the history that are neither pinned nor removed, most used first.
 * @param p (const Profile*)
 * @param out (Ranks*)
 * @return (void)
 */
static void rank_hosts(const Profile* p, Ranks* out) {
    Map at  = {0};
    f64 now = wall_ms();
    for (size_t i = 0; i < p->set.pins.n; i++)
        map_set(&at, tile_host(str_c(p->set.pins.p[i].url)), (void*)UINTPTR_MAX);
    for (size_t i = 0; i < p->set.unlisted.cap; i++)
        if (p->set.unlisted.ents[i].used)
            map_set(&at, p->set.unlisted.ents[i].key, (void*)UINTPTR_MAX);
    for (size_t i = 0; i < p->hist.n; i++) {
        const HistEnt* h = p->hist.p[i];
        Str url = str_c(h->url), host = tile_host(url);
        uintptr_t k = host.n ? (uintptr_t)map_get(&at, host) : UINTPTR_MAX;
        if (k == UINTPTR_MAX)
            continue;
        f64 score = h->visits / (1 + MAX(0, now - h->last) / (30 * 864e5));
        if (!k) {
            vec_push(out, (Rank){url, score, score});
            map_set(&at, host, (void*)(uintptr_t)out->n);
            continue;
        }
        Rank* r = &out->p[k - 1];
        r->score += score;
        if (score > r->top) {
            r->top = score;
            r->url = url;
        }
    }
    map_free(&at);
    if (out->n)
        qsort(out->p, out->n, sizeof *out->p, by_score);
}

/**
 * Return the address of the front page of a site; the caller frees it.
 * @param u (Str) a URL with a host
 * @return (char*)
 */
static char* site_root(Str u) {
    ptrdiff_t k = str_find(u, S("://"));
    size_t e    = k < 0 ? u.n : (size_t)k + 3;
    while (e < u.n && !strchr("/?#", u.p[e]))
        e++;
    Buf b = {0};
    buf_puts(&b, str_sub(u, 0, e));
    buf_putc(&b, '/');
    char* out = str_dupz(buf_str(&b));
    buf_free(&b);
    return out;
}

/**
 * List the sites of the start page: pinned ones at their places, the others around them.
 * @param p (const Profile*)
 * @param out (StartSites*)
 * @return (void)
 */
void start_sites(const Profile* p, StartSites* out) {
    Ranks v = {0};
    rank_hosts(p, &v);
    size_t next = 0, npins = p->set.pins.n;
    bool used[START_MAX] = {0};
    while (out->n < START_MAX) {
        int pin = -1;
        for (size_t i = 0; i < npins; i++)
            if (!used[i] && (pin < 0 || p->set.pins.p[i].slot < p->set.pins.p[pin].slot))
                pin = (int)i;
        if (pin >= 0 && (next >= v.n || p->set.pins.p[pin].slot <= (int)out->n)) {
            used[pin] = true;
            vec_push(out, (StartSite){str_dupz(str_c(p->set.pins.p[pin].url)), true});
        } else if (next < v.n)
            vec_push(out, (StartSite){site_root(v.p[next++].url), false});
        else
            break;
    }
    vec_free(&v);
}

/**
 * Free a list of sites.
 * @param l (StartSites*)
 * @return (void)
 */
void start_sites_free(StartSites* l) {
    for (size_t i = 0; i < l->n; i++)
        free(l->p[i].url);
    vec_free(l);
}

/**
 * Take over the pinned sites of a list with their places, free it and save.
 * @param p (Profile*)
 * @param l (StartSites*)
 * @return (void)
 */
static void keep_pins(Profile* p, StartSites* l) {
    for (size_t i = 0; i < p->set.pins.n; i++)
        free(p->set.pins.p[i].url);
    p->set.pins.n = 0;
    for (size_t i = 0; i < l->n; i++)
        if (l->p[i].pinned)
            vec_push(&p->set.pins, (StartPin){str_dupz(str_c(l->p[i].url)), (int)i});
    start_sites_free(l);
    profile_save_settings(p);
}

/**
 * Return the place of a site in a list, or -1.
 * @param l (const StartSites*)
 * @param url (Str)
 * @return (int)
 */
static int place_in(const StartSites* l, Str url) {
    Str host = tile_host(url);
    for (size_t i = 0; i < l->n; i++) {
        Str u = str_c(l->p[i].url);
        if (host.n ? str_eq(tile_host(u), host) : str_eq(u, url))
            return (int)i;
    }
    return -1;
}

/**
 * Return the place of a site on the start page as it would be built now, or -1.
 * @param p (const Profile*)
 * @param url (Str)
 * @return (int)
 */
int start_place(const Profile* p, Str url) {
    StartSites l = {0};
    start_sites(p, &l);
    int at = place_in(&l, url);
    start_sites_free(&l);
    return at;
}

/**
 * Keep a site at its place, or let it go where its use puts it.
 * @param p (Profile*)
 * @param url (Str)
 * @param on (bool)
 * @return (void)
 */
void start_pin(Profile* p, Str url, bool on) {
    StartSites l = {0};
    start_sites(p, &l);
    int at = place_in(&l, url);
    if (at >= 0)
        l.p[at].pinned = on;
    keep_pins(p, &l);
}

/**
 * Move a site to another place and keep it there; the sites between make room.
 * @param p (Profile*)
 * @param url (Str)
 * @param to (int)
 * @return (void)
 */
void start_move(Profile* p, Str url, int to) {
    StartSites l = {0};
    start_sites(p, &l);
    int from = place_in(&l, url);
    if (from >= 0 && to >= 0 && to < (int)l.n && from != to) {
        StartSite s = l.p[from];
        s.pinned    = true;
        vec_remove(&l, (size_t)from);
        vec_insert(&l, (size_t)to, s);
    }
    keep_pins(p, &l);
}

typedef struct Removed {
    char* host;
    char* url;
    int slot;
} Removed;

static VEC(Removed) removed;

/**
 * Forget what was removed: it stays so.
 * @return (void)
 */
static void removed_forget(void) {
    for (size_t i = 0; i < removed.n; i++) {
        free(removed.p[i].host);
        free(removed.p[i].url);
    }
    vec_free(&removed);
}

/**
 * Offer to bring back what was removed since the last message about something else.
 * @param name (Str) of the last one
 * @return (void)
 */
static void removed_say(Str name) {
    Win* w = app_front();
    if (!w)
        return;
    Buf b = {0};
    if (removed.n > 1)
        buf_printf(&b, tr("Removed %d sites"), (int)removed.n);
    else {
        buf_puts(&b, tr_text(S("Removed ")));
        buf_puts(&b, str_sub(name, 0, 60));
    }
    buf_putc(&b, 0);
    win_toast(w, b.p, UNDO_START);
    buf_free(&b);
}

/**
 * Take a site off the start page for good, and offer to bring it back.
 * @param p (Profile*)
 * @param url (Str)
 * @return (void)
 */
void start_remove(Profile* p, Str url) {
    StartSites l = {0};
    start_sites(p, &l);
    int i    = place_in(&l, url);
    Str host = tile_host(url);
    if (i < 0 && !host.n) {
        start_sites_free(&l);
        return;
    }
    const Win* w = app_front();
    if (!w || w->toast.undo != UNDO_START || now_ms() >= w->toast.until)
        removed_forget();
    vec_push(&removed, ((Removed){.host = str_dupz(host),
                                  .url  = i >= 0 && l.p[i].pinned ? str_dupz(url) : NULL,
                                  .slot = i < 0 ? START_MAX : i}));
    if (host.n)
        map_set(&p->set.unlisted, host, (void*)1);
    removed_say(host.n ? host : url);
    if (i >= 0) {
        free(l.p[i].url);
        vec_remove(&l, (size_t)i);
    }
    keep_pins(p, &l);
}

/**
 * Bring back the sites that the last message is about, each to its place.
 * @return (void)
 */
void start_undo(void) {
    if (!removed.n)
        return;
    Profile* p = &app.prof;
    for (size_t k = removed.n; k-- > 0;) {
        const Removed* r = &removed.p[k];
        map_del(&p->set.unlisted, str_c(r->host));
        for (size_t i = 0; i < p->set.pins.n; i++)
            p->set.pins.p[i].slot += p->set.pins.p[i].slot >= r->slot;
        if (r->url && p->set.pins.n < START_MAX)
            vec_push(&p->set.pins, (StartPin){str_dupz(str_c(r->url)), r->slot});
    }
    removed_forget();
    profile_save_settings(p);
    start_changed(NULL);
}

static struct {
    const Page* page;
    int focus;
    f64 minute;
} next = {NULL, -1, 0};

/**
 * Run what a link of the start page or the settings page asks for.
 * @param p (Profile*)
 * @param q (const Query*)
 * @param pg (const Page*) the page that is being built, or NULL
 * @return (void)
 */
void start_action(Profile* p, const Query* q, const Page* pg) {
    Str v;
    if ((v = query_get(q, "clock")).n)
        p->set.clock = atoi(v.p) != 0;
    if ((v = query_get(q, "relist")).n) {
        map_free(&p->set.unlisted);
        p->set.unlisted = (Map){0};
    }
    if ((v = query_get(q, "pin")).n || (v = query_get(q, "unpin")).n) {
        start_pin(p, v, query_get(q, "pin").n > 0);
        next.page  = pg;
        next.focus = start_place(p, v);
    }
    if ((v = query_get(q, "remove")).n) {
        next.page  = pg;
        next.focus = start_place(p, v);
        start_remove(p, v);
    }
    start_changed(pg);
}

/**
 * Append the icon of a site on a ground of its own, or its first letter.
 * @param prof (Profile*)
 * @param a (Element*)
 * @param url (Str)
 * @param h (Str) host, or what stands for it
 * @return (void)
 */
static void badge(Profile* prof, Element* a, Str url, Str h) {
    const Surface* ic = profile_icon(prof, url);
    Buf src           = {0};
    icon_url(prof, url, &src);
    if (src.n) {
        int tone = ui_icon_tone(ic);
        image(add(a, T_span,
                  tone < 0 ? "badge fav ink"
                  : tone   ? "badge fav pale"
                           : "badge fav"),
              NULL, buf_str(&src));
    } else {
        char letter[5] = "?", cls[16];
        if (h.n) {
            const char* p = h.p;
            u32 cp        = utf8_next(&p, h.p + h.n);
            if (cp < 128 && cp >= 'a' && cp <= 'z')
                cp -= 32;
            letter[utf8_put(letter, cp)] = 0;
        }
        snprintf(cls, sizeof cls, "badge hue%d", (int)(stable_hash(h) % HUES));
        el_set(say(a, T_span, cls, str_c(letter)), ATOM("aria-hidden"), S("true"));
    }
    buf_free(&src);
}

/**
 * Append a round button to a tile.
 * @param tile (Element*)
 * @param cls (const char*)
 * @param ic (Icon)
 * @param key (const char*) of the action
 * @param url (Str) of the site
 * @param label (const char*)
 * @param host (Str)
 * @return (void)
 */
static void tool(Element* tile, const char* cls, Icon ic, const char* key, Str url,
                 const char* label, Str host) {
    Element* a = act_link(tile, cls, "newtab", key, url, S(""));
    Buf b      = {0};
    buf_printf(&b, "%s ", label);
    buf_puts(&b, host);
    el_set(a, ATOM("aria-label"), buf_str(&b));
    el_set(a, A_title, tr_text(str_c(label)));
    el_set(a, A_draggable, S("false"));
    glyph(a, ic, 12);
    buf_free(&b);
}

/**
 * Append the tile of a site to the start page.
 * @param prof (Profile*)
 * @param grid (Element*)
 * @param s (const StartSite*)
 * @param i (int) its place
 * @param focus (bool)
 * @return (void)
 */
static void tile(Profile* prof, Element* grid, const StartSite* s, int i, bool focus) {
    Str url = str_c(s->url), h = tile_host(url);
    char id[16];
    if (!h.n)
        h = url;
    snprintf(id, sizeof id, "tile%d", i);
    Element *box = add(grid, T_div, "tile"), *a = link_to(box, "site", url, S(""));
    el_set(box, A_id, str_c(id));
    el_set(a, A_draggable, S("false"));
    if (focus)
        el_set(a, A_autofocus, S(""));
    badge(prof, a, url, h);
    Element* name = add(a, T_span, "name");
    if (s->pinned)
        glyph(name, IC_PIN, 9);
    text(name, h);
    if (s->pinned)
        tool(box, "tool pin held", IC_PIN, "unpin", url, "Unpin", h);
    else
        tool(box, "tool pin", IC_PIN, "pin", url, "Pin", h);
    tool(box, "tool drop", IC_CLOSE, "remove", url, "Remove", h);
}

/**
 * Append the bookmarks as a quiet row, where no bar shows them.
 * @param p (Profile*)
 * @param m (Element*)
 * @return (void)
 */
static void bookmarks(Profile* p, Element* m) {
    if (!p->marks.n || (p->set.bookmarks_bar && !p->set.sidebar))
        return;
    Element* row = add(m, T_div, "marks");
    int shown    = 0;
    for (size_t i = 0; i < p->marks.n && shown < 10; i++) {
        Str url = str_c(p->marks.p[i].url);
        if (!url.n)
            continue;
        shown++;
        Element* a = link_to(row, "mark", url, S(""));
        Str host   = tile_host(url);
        badge(p, a, url, host.n ? host : url);
        say(a, T_span, "t", str_c(p->marks.p[i].title));
    }
    if (p->marks.n > (size_t)shown)
        say(link_to(row, "mark dim", S("about:bookmarks"), S("")), T_span, "t", S("All bookmarks"));
}

/**
 * Write the time as the clock shows it: as the system does, without AM and PM.
 * @param t (char*) 32 bytes
 * @return (Str)
 */
static Str clock_face(char* t) {
    plat_time(t, 32);
    size_t from = strcspn(t, "0123456789"), to = strlen(t);
    if (from == to)
        return str_c(t);
    while (t[to - 1] < '0' || t[to - 1] > '9')
        to--;
    return str_n(t + from, to - from);
}

/**
 * Build the start page.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
void page_new_tab(Profile* p, Doc* o) {
    o->more    = rules;
    o->nmore   = ARRAY_LEN(rules);
    Element* m = page_head(o, S("New Tab"));
    el_set(m, A_class, S("start"));
    Element* top = add(m, T_div, "top");
    char now[32];
    if (p->set.clock && !p->incognito)
        el_set(say(top, T_div, "time", clock_face(now)), A_id, S("clock"));
    if ((p->set.sidebar && !quick_has(o->page)) || fullpage_has(o->page)) {
        Element* f = add(m, T_div, "find");
        el_set(f, A_id, S("find"));
        el_set(f, ATOM("aria-hidden"), S("true"));
        glyph(f, IC_SEARCH, 18);
        text(f, S("Search or enter address"));
        say(f, T_kbd, NULL, str_c(command_keys(CMD_LOCATION)));
    }
    if (p->incognito) {
        private_points(m);
        return;
    }
    StartSites l = {0};
    start_sites(p, &l);
    int focus = o->page == next.page ? MIN(next.focus, (int)l.n - 1) : -1;
    if (o->page == next.page)
        next.focus = -1;
    if (l.n) {
        Element* grid = add(m, T_div, "grid");
        for (int i = 0; i < (int)l.n; i++)
            tile(p, grid, &l.p[i], i, i == focus);
    } else {
        Element* e = add(m, T_div, "blank");
        say(e, T_div, NULL, S("Sites you visit often will appear here."));
        link_to(e, NULL, S("about:import"), S("Import from another browser"));
    }
    start_sites_free(&l);
    bookmarks(p, m);
}

/**
 * Return the page of the start page that has the input in a window, or NULL.
 * @param w (const Win*)
 * @return (Page*)
 */
static Page* start_page(const Win* w) {
    Tab* t = win_tab((Win*)w);
    return t && t->page && !app.in_page && !t->pending && pages_is_new_tab(str_c(t->url)) &&
                   page_document(t->page)
               ? t->page
               : NULL;
}

/**
 * Return the tile at a place of a start page, or NULL.
 * @param p (Page*)
 * @param i (int)
 * @return (Element*)
 */
static Element* tile_at(Page* p, int i) {
    char id[16];
    snprintf(id, sizeof id, "tile%d", i);
    return doc_by_id(page_document(p), atom(str_c(id)));
}

/**
 * Return the place of the tile around a node, or -1.
 * @param n (const Node*)
 * @return (int)
 */
static int tile_of(const Node* n) {
    for (; n; n = n->parent)
        if (is_el(n) && el_has_class((const Element*)n, ATOM("tile")))
            return atoi(el_get((const Element*)n, A_id).p + 4);
    return -1;
}

/**
 * Callback of node_client_rects: keep the first one.
 * @param ud (void*) Rect
 * @param r (Rect)
 * @return (void)
 */
static void first_rect(void* ud, Rect r) {
    Rect* out = ud;
    if (out->w <= 0)
        *out = r;
}

/**
 * Collect where the tiles are, in CSS pixels from the top of the document.
 * @param p (Page*)
 * @param at (Rect*) START_MAX of them
 * @return (int) their number
 */
static int tile_rects(Page* p, Rect* at) {
    int n = 0;
    page_update_rendering(p);
    for (Element* e; n < START_MAX && (e = tile_at(p, n)); n++) {
        at[n] = (Rect){0};
        node_client_rects(page_layout(p), &e->n, first_rect, &at[n]);
    }
    return n;
}

/**
 * Return the address of the site of a tile.
 * @param tile (Element*)
 * @return (Str) borrowed from the page
 */
static Str tile_url(Element* tile) { return el_get(el_first_child(&tile->n), A_href); }

static struct {
    int tab;
    char* url;
    int from, to, n;
    f32 x, y;
    bool moved, off;
    Rect at[START_MAX];
} held;

/**
 * Note which tile the button goes down on, or open the address field when it is on its likeness.
 * @param w (Win*)
 * @param x (f32) window points
 * @param y (f32)
 * @return (bool) true when that was all
 */
bool start_press(Win* w, f32 x, f32 y) {
    if (start_drop(w)) {
        w->page_down = false;
        w->buttons   = 0;
        return true;
    }
    held.tab = 0;
    Page* p  = start_page(w);
    if (!p || !page_layout(p))
        return false;
    f32 sx, sy, z = page_zoom(p);
    page_update_rendering(p);
    page_scroll_pos(p, &sx, &sy);
    Hit h = hit_test(page_layout(p), (mirror_in(w->g.page, x) - w->g.page.x) / z + sx,
                     (y - w->g.page.y) / z + sy);
    for (const Node* n = h.node; n; n = n->parent) {
        if (!is_el(n))
            continue;
        const Element* e = (const Element*)n;
        if (el_has_class(e, ATOM("tool")))
            return false;
        if (el_has_class(e, ATOM("find"))) {
            win_command(w, CMD_LOCATION);
            return true;
        }
    }
    int from = tile_of(h.node);
    if (from < 0)
        return false;
    held.tab  = win_tab(w)->id;
    held.from = held.to = from;
    held.x              = x;
    held.y              = y;
    held.moved = held.off = false;
    held.n                = tile_rects(p, held.at);
    free(held.url);
    held.url = str_dupz(tile_url(tile_at(p, from)));
    return false;
}

/**
 * Move tile i away from its place by a transform.
 * @param p (Page*)
 * @param i (int)
 * @param dx (f32)
 * @param dy (f32)
 * @param lifted (bool) it follows the pointer
 * @return (void)
 */
static void shift_tile(Page* p, int i, f32 dx, f32 dy, bool lifted) {
    Element* e = tile_at(p, i);
    if (!e)
        return;
    if (lifted)
        style_inline_table(page_style(p), e,
                           (const CDecl[]){D(transform, FN(translate, PX(dx), COMMA, PX(dy))),
                                           D(transition, KW(none)),
                                           D(z_index, NUM(1)),
                                           D(opacity, NUM(.92)),
                                           {0}});
    else
        style_inline_table(
            page_style(p), e,
            (const CDecl[]){D(transform, FN(translate, PX(dx), COMMA, PX(dy))), {0}});
}

/**
 * Let the held tile follow the pointer and the others make room for it.
 * @param w (Win*)
 * @param x (f32) window points
 * @param y (f32)
 * @return (bool) false when none is held or the pointer has hardly moved
 */
bool start_drag(Win* w, f32 x, f32 y) {
    Page* p = held.tab ? start_page(w) : NULL;
    if (!p || win_tab(w)->id != held.tab || held.from >= held.n)
        return false;
    if (held.off || (!held.moved && fabsf(x - held.x) < 4 && fabsf(y - held.y) < 4))
        return true;
    held.moved = true;
    f32 z = page_zoom(p), dx = (x - held.x) / z, dy = (y - held.y) / z, best = INFINITY;
    Rect me = held.at[held.from];
    for (int i = 0; i < held.n; i++) {
        f32 d = hypotf(me.x + dx - held.at[i].x, me.y + dy - held.at[i].y);
        if (d < best) {
            best    = d;
            held.to = i;
        }
    }
    for (int i = 0; i < held.n; i++) {
        int j = i > held.from && i <= held.to ? i - 1 : i < held.from && i >= held.to ? i + 1 : i;
        if (i != held.from)
            shift_tile(p, i, held.at[j].x - held.at[i].x, held.at[j].y - held.at[i].y, false);
    }
    shift_tile(p, held.from, dx, dy, true);
    plat_wake();
    return true;
}

/**
 * Let the tile that is dragged go back to where it was, on Escape.
 * @param p (Page*)
 * @return (void)
 */
static void put_back(Page* p) {
    held.off = true;
    held.to  = held.from;
    for (int i = 0; i < held.n; i++)
        shift_tile(p, i, 0, 0, false);
    plat_wake();
}

/**
 * Leave the tile that was dragged where it is.
 * @param w (Win*)
 * @return (bool) false when none was
 */
bool start_drop(Win* w) {
    Tab* t   = win_tab(w);
    bool was = held.tab && held.moved && t && t->id == held.tab;
    held.tab = 0;
    if (!was)
        return false;
    if (held.from != held.to)
        start_move(&app.prof, str_c(held.url), held.to);
    next.page  = t->page;
    next.focus = held.to;
    start_changed(NULL);
    return true;
}

/**
 * Return the tile that is next in a direction.
 * @param at (const Rect*)
 * @param n (int)
 * @param from (int)
 * @param dir (char) 'l', 'r', 'u' or 'd'
 * @return (int) -1 when there is none
 */
static int neighbour(const Rect* at, int n, int from, char dir) {
    if (dir == 'l' || dir == 'r') {
        int to = from + (dir == 'r' ? 1 : -1);
        return to < n ? to : -1;
    }
    int to   = -1;
    f32 best = INFINITY;
    for (int i = 0; i < n; i++) {
        f32 dy = (at[i].y - at[from].y) * (dir == 'd' ? 1 : -1), dx = fabsf(at[i].x - at[from].x);
        if (dy > 4 && dy * 10 + dx < best) {
            best = dy * 10 + dx;
            to   = i;
        }
    }
    return to;
}

/**
 * Go from tile to tile with the arrow keys, or move one while Option is held.
 * @param w (Win*)
 * @param cmd (Str) name of an editing command
 * @return (bool) false when the page should have it
 */
bool start_edit(Win* w, Str cmd) {
    static const struct {
        const char* cmd;
        char dir;
        bool move;
    } keys[] = {{"moveLeft", 'l', false},    {"moveRight", 'r', false},
                {"moveUp", 'u', false},      {"moveDown", 'd', false},
                {"moveWordLeft", 'l', true}, {"moveWordRight", 'r', true}};

    Page* p = start_page(w);
    if (p && held.tab == win_tab(w)->id && held.moved && str_eq(cmd, S("cancelOperation"))) {
        put_back(p);
        return true;
    }
    size_t k = 0;
    while (k < ARRAY_LEN(keys) && !str_eq(cmd, str_c(keys[k].cmd)))
        k++;
    if (!p || !page_layout(p) || k == ARRAY_LEN(keys))
        return false;
    Rect at[START_MAX];
    Element* f = page_focused(p);
    int n = tile_rects(p, at), from = f ? tile_of(&f->n) : -1;
    if (!n || (from < 0 && keys[k].move))
        return false;
    Str url = from < 0 ? S("") : tile_url(tile_at(p, from));
    if (keys[k].move)
        from = CLAMP(start_place(&app.prof, url), 0, n - 1);
    int to = from < 0 ? 0 : neighbour(at, n, from, keys[k].dir);
    if (keys[k].move && to >= 0) {
        start_move(&app.prof, url, to);
        next.page  = p;
        next.focus = to;
        start_changed(NULL);
    } else if (to >= 0) {
        Element* e = el_first_child(&tile_at(p, to)->n);
        page_set_focus(p, e, true);
        page_scroll_into_view(p, e, S("nearest"), S("nearest"), false);
    } else if (keys[k].dir == 'u')
        win_command(w, CMD_LOCATION);
    plat_wake();
    return true;
}

/**
 * Have the start pages of all tabs built again.
 * @param but (const Page*) one that is up to date, or NULL
 * @return (void)
 */
void start_changed(const Page* but) {
    EACH_TAB(t) { t->stale |= t->page && t->page != but && pages_is_new_tab(str_c(t->url)); }
    plat_wake();
}

/**
 * Tell whether a page of ours shows the settings.
 * @param url (Str)
 * @return (bool)
 */
static bool is_settings(Str url) { return str_starts(url, S("about:settings")); }

/**
 * Have the settings in all tabs built again if one has changed since the last look.
 * @param but (const Page*) one that is up to date, or NULL
 * @return (void)
 */
void settings_stale(const Page* but) {
    if (app.prof.set_shown == app.prof.set_gen)
        return;
    app.prof.set_shown = app.prof.set_gen;
    EACH_TAB(t) { t->stale |= t->page && t->page != but && is_settings(str_c(t->url)); }
}

/**
 * Build a start page or the settings again if out of date, and set the clock.
 * @param t (Tab*)
 * @param now (Str) the time as text, empty when it has not changed
 * @return (void)
 */
static void refresh(Tab* t, Str now) {
    if (!t->page || t->loading || t->pending || t->id == held.tab ||
        !(pages_is_new_tab(str_c(t->url)) || is_settings(str_c(t->url))))
        return;
    app.in_page++;
    Document* d    = page_document(t->page);
    Element* clock = d && now.n ? doc_by_id(d, ATOM("clock")) : NULL;
    if (clock)
        node_set_text_content(&clock->n, now);
    if (t->stale && win_layer(t) != L__N) {
        t->stale   = false;
        Element* f = page_focused(t->page);
        if ((next.focus < 0 || next.page != t->page) && f && tile_of(&f->n) >= 0) {
            next.page  = t->page;
            next.focus = tile_of(&f->n);
        }
        page_reload(t->page, false);
    }
    app.in_page--;
}

/**
 * Keep the start pages up to date.
 * @param now (f64) now_ms()
 * @return (f64) when to call again
 */
f64 start_pump(f64 now) {
    char text_[32];
    Str t = S("");
    if (app.prof.set.clock && now >= next.minute) {
        next.minute = now + 60000 - fmod(wall_ms(), 60000) + 5;
        t           = clock_face(text_);
    }
    settings_stale(NULL);
    for (size_t i = 0; i < app.wins.n; i++)
        for (size_t k = 0; k < app.wins.p[i]->tabs.n; k++)
            refresh(app.wins.p[i]->tabs.p[k], t);
    for (size_t i = 0; i < app.wins.n; i++) {
        Tab* tab = win_tab(app.wins.p[i]);
        if (tab && tab->want_addr && !tab->loading) {
            tab->want_addr = false;
            win_focus(app.wins.p[i], FOCUS_ADDR);
        }
    }
    return app.prof.set.clock ? next.minute : INFINITY;
}
