#include "agents.h"
#include "keep_ui.h"
#include "pages_priv.h"
#include "same.h"
#include "shelf.h"
#include "import.h"
#include "autofill.h"
#include "os.h"
#include "release.h"
#include "remove.h"
#include "searches.h"
#include "spell.h"
#include "trouble.h"
#include "window_priv.h"
#include <openssl/crypto.h>
#include <stdio.h>
#include <time.h>

static const CRule style[] = {
    R(SEL(IS_(root)), D(color_scheme, KW(light), KW(dark))),
    R(SEL(ANY), D(box_sizing, KW(border_box))),
    R(SEL(TAG(body)), D(margin, PX(0)), D(background_color, LD(0xffffff, 0x1c1c1e)),
      D(color, LD(0x1d1d1f, 0xf1f1f3)),
      D(font, PX(14), SLASH, NUM(1.5), KW(system_ui), COMMA, KW(sans_serif))),
    R(SEL(TAG(main)), D(max_width, PX(768)), D(margin, PX(0), KW(auto)),
      D(padding, PX(56), PX(24), PX(72))),
    R(SEL(CLASS("trouble")), D(max_width, PX(568)), D(padding_top, DIM(14, vh))),
    R(SEL(TAG(h1)), D(font_size, PX(26)), D(line_height, NUM(1.25)), D(font_weight, NUM(650)),
      D(margin, PX(0), PX(0), PX(8))),
    R(SEL(TAG(h2)), D(font_size, PX(13)), D(font_weight, NUM(600)), D(color, GREY),
      D(margin, PX(32), PX(0), PX(8))),
    R(SEL(TAG(p)), D(margin, PX(0), PX(0), PX(14))),
    R(SEL(TAG(a)), D(color, KW(inherit)), D(text_decoration, KW(none))),
    R(SEL(CLASS("dim")), D(color, GREY)),
    R(SEL(CLASS("lone")), D(text_align, KW(center)), D(margin_top, DIM(22, vh))),
    R(SEL(CLASS("after")), D(margin_top, PX(24))),
    R(SEL(CLASS("glyph")), D(display, KW(block)), D(flex, KW(none)), D(fill, KW(none)),
      D(stroke, KW(currentcolor)), D(stroke_width, NUM(1.45)), D(stroke_linecap, KW(round)),
      D(stroke_linejoin, KW(round))),
    R(SEL(TAG(form)), D(margin, PX(16), PX(0), PX(0))),
    R(SEL(TAG(input)), D(font, KW(inherit)), D(width, PCT(100)), D(height, PX(34)),
      D(padding, PX(0), PX(11)), D(border, PX(1), KW(solid), LD(0xcfcfd6, 0x4a4a50)),
      D(border_radius, PX(8)), D(background_color, LD(0xffffff, 0x252528)), D(color, KW(inherit))),
    R(SEL(CLASS("act")), D(color, GREY), D(font_size, PX(13))),
    R(SEL(CLASS("act"), IS_(hover)), D(color, LD(0x1d1d1f, 0xf1f1f3))),
    R(SEL(CLASS("set"), OR, CLASS("filter")), D(display, KW(flex)), D(flex_wrap, KW(wrap)),
      D(align_items, KW(center)), D(justify_content, KW(space_between)), D(gap, PX(8), PX(24)),
      D(padding, PX(14), PX(0)), D(border_bottom, HAIR)),
    R(SEL(TAG(h1), ADJ, CLASS("set")), D(margin_top, PX(20)), D(border_top, HAIR)),
    R(SEL(CLASS("what")), D(font_weight, NUM(500)), D(overflow_wrap, KW(anywhere))),
    R(SEL(ID("signins")), D(flex, NUM(1), NUM(1), PX(240))),
    R(SEL(TAG(h2), ADJ, CLASS("filter")), D(border_top, HAIR)),
    R(SEL(CLASS("filter"), CLASS("under")), D(padding, PX(8), PX(0)),
      D(padding_inline_start, PX(26))),
    R(SEL(CLASS("seg")), D(display, KW(inline_flex)), D(flex_wrap, KW(wrap)), D(gap, PX(2)),
      D(padding, PX(2)), D(border_radius, PX(8)), D(background_color, LD(0xececf0, 0x2a2a2d)),
      D(font_size, PX(13)), D(font_weight, NUM(500))),
    R(SEL(CLASS("seg"), CHILD, ANY), D(display, KW(block)), D(padding, PX(3), PX(12)),
      D(border_radius, PX(6)), D(font_weight, KW(inherit)), D(color, KW(inherit))),
    R(SEL(CLASS("seg"), DESC, TAG(a), IS_(hover)), D(background_color, LD(0xdfdfe4, 0x36363a)),
      D(color, KW(inherit))),
    R(SEL(CLASS("seg"), DESC, TAG(b)), D(background_color, LD(0xffffff, 0x5a5a60)),
      D(box_shadow, PX(0), PX(1), PX(2), RGBA(0, 0, 0, .16))),
    R(SEL(CLASS("sub")), D(display, KW(block)), D(color, GREY), D(font_size, PX(13)),
      D(font_weight, NUM(400))),
    R(SEL(CLASS("more")), D(text_decoration, KW(underline)), D(text_underline_offset, PX(2))),
    R(SEL(CLASS("more"), IS_(hover)), D(color, LD(0x1d1d1f, 0xf1f1f3))),
    R(SEL(CLASS("set"), ADJ, CLASS("sub")), D(margin_top, PX(12))),
    R(SEL(TAG(form), ADJ, CLASS("sub")), D(margin_top, PX(6))),
    R(SEL(CLASS("set"), CHILD, CLASS("btn")), D(font_size, PX(13)), D(padding, PX(3), PX(14))),
    R(SEL(CLASS("buttons")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(8)),
      D(margin, PX(24), PX(0))),
    R(SEL(CLASS("start"), DESC, CLASS("buttons")), D(justify_content, KW(center))),
    R(SEL(CLASS("btn")), D(display, KW(block)), D(background_color, RGB(0x0a6cff)),
      D(color, RGB(0xffffff)), D(border_radius, PX(7)), D(padding, PX(5), PX(16)),
      D(font_weight, NUM(500))),
    R(SEL(CLASS("btn"), IS_(hover)), D(background_color, RGB(0x005ee6))),
    R(SEL(CLASS("btn"), CLASS("alt")), D(background_color, LD(0xe9e9ed, 0x3a3a3e)),
      D(color, KW(inherit))),
    R(SEL(CLASS("btn"), CLASS("alt"), IS_(hover)), D(background_color, LD(0xdedee3, 0x46464b))),
    R(SEL(CLASS("wait")), D(color, GREY), D(background_color, LD(0xf2f2f5, 0x2a2a2d)),
      D(border_radius, PX(7)), D(padding, PX(5), PX(0)), D(width, PX(132)),
      D(font_weight, NUM(500)), D(text_align, KW(center))),
    R(SEL(CLASS("update")), D(display, KW(flex)), D(flex_wrap, KW(wrap)),
      D(align_items, KW(center)), D(gap, PX(8)), D(margin, PX(16), PX(0), PX(12)),
      D(font_size, PX(13))),
    R(SEL(CLASS("update"), CHILD, CLASS("bad")), D(color, LD(0xb3261e, 0xff8a80)),
      D(margin_inline_start, PX(8))),
    R(SEL(TAG(code), OR, TAG(pre)),
      D(font, PX(12), SLASH, NUM(1.55), KW(ui_monospace), COMMA, KW(monospace))),
    R(SEL(TAG(table)), D(border_collapse, KW(collapse)), D(margin_top, PX(20))),
    R(SEL(TAG(td)), D(padding, PX(5), PX(0)), D(padding_inline_end, PX(24)),
      D(vertical_align, KW(top))),
    R(SEL(CLASS("k")), D(color, GREY), D(white_space, KW(nowrap))),
    R(SEL(CLASS("source")), D(margin, PX(0)), D(padding, PX(12), PX(16)),
      D(white_space, KW(pre_wrap)), D(overflow_wrap, KW(anywhere)), D(tab_size, NUM(4))),
    R(SEL(CLASS("tag")), D(color, LD(0x8a1f6b, 0xf08ac8))),
    R(SEL(CLASS("val")), D(color, LD(0x1a53b8, 0x7fb3ff))),
    R(SEL(CLASS("note")), D(color, LD(0x737378, 0x8d8d93))),
};

/**
 * Build <html> and <head> with title and style sheet, and return the empty <body>.
 * @param o (Doc*)
 * @param title (Str)
 * @return (Element*)
 */
static Element* begin(Doc* o, Str title) {
    Element* root = el_new(o->d, NS_HTML, T_html);
    el_set(root, A_lang, str_c(words_language()->tag));
    if (words_language()->rtl)
        el_set(root, A_dir, S("rtl"));
    node_append(&o->d->n, doctype_new(o->d, S("html"), S(""), S("")));
    node_append(&o->d->n, &root->n);
    say(add(root, T_head, NULL), T_title, NULL, title);
    Sheet* s = sheet_from_table(style, ARRAY_LEN(style), ORIGIN_AUTHOR);
    if (o->nmore)
        sheet_add_table(s, o->more, o->nmore);
    if (o->nframes)
        sheet_add_keyframes(s, ATOM("come"), o->frames, o->nframes);
    page_set_adopted_sheets(o->page, &o->d->n, &s, 1);
    sheet_unref(s);
    return add(root, T_body, NULL);
}

/**
 * Begin a page and return its <main>.
 * @param o (Doc*)
 * @param title (Str)
 * @return (Element*)
 */
static Element* head(Doc* o, Str title) { return o->main = add(begin(o, title), T_main, NULL); }

/**
 * Begin a page and return its <main>, for pages in other files.
 * @param o (Doc*)
 * @param title (Str)
 * @return (Element*)
 */
Element* page_head(Doc* o, Str title) { return head(o, title); }

typedef struct Nonce {
    const Page* page;
    char s[33];
} Nonce;

static Nonce nonces[64];
static Nonce* nonce = nonces;

/**
 * Find the nonce of a page, or take a place for it: a free one, else that of the oldest.
 * @param pg (const Page*)
 * @return (void)
 */
static void nonce_find(const Page* pg) {
    static size_t next;
    for (size_t i = 0; i < ARRAY_LEN(nonces); i++)
        if (nonces[i].page == pg && nonces[i].s[0]) {
            nonce = &nonces[i];
            return;
        }
    nonce  = &nonces[next++ % ARRAY_LEN(nonces)];
    *nonce = (Nonce){.page = pg};
}

/**
 * Make a new random nonce, which ends the validity of the links shown before on this page.
 * @return (void)
 */
static void new_nonce(void) {
    u8 r[16];
    os_random(r, sizeof r);
    for (int i = 0; i < 16; i++)
        snprintf(nonce->s + 2 * i, 3, "%02x", r[i]);
}

/**
 * Return the nonce of the page that is being built, for a form.
 * @return (Str)
 */
Str page_nonce(void) { return str_c(nonce->s); }

/**
 * Tell whether s is the nonce of the page, comparing in constant time.
 * @param s (Str)
 * @return (bool)
 */
static bool nonce_ok(Str s) {
    return nonce->s[0] && s.n == 32 && CRYPTO_memcmp(s.p, nonce->s, 32) == 0;
}

/**
 * Query callback: keep the nonce and a few other parameters.
 * @param ud (void*)
 * @param k (Str)
 * @param v (Str)
 * @return (void)
 */
static void query_cb(void* ud, Str k, Str v) {
    Query* q = ud;
    if (str_eq(k, S("t"))) {
        free(q->t);
        q->t = str_dupz(v);
    } else if (q->n < (int)ARRAY_LEN(q->k)) {
        q->k[q->n]   = str_dupz(k);
        q->v[q->n++] = str_dupz(v);
    }
}

/**
 * Free the parameters of a query.
 * @param q (Query*)
 * @return (void)
 */
static void query_free(Query* q) {
    free(q->t);
    for (int i = 0; i < q->n; i++) {
        free(q->k[i]);
        free(q->v[i]);
    }
}

/**
 * Return a parameter, or a null string when it is absent.
 * @param q (const Query*)
 * @param k (const char*)
 * @return (Str)
 */
Str query_get(const Query* q, const char* k) {
    for (int i = 0; i < q->n; i++)
        if (!strcmp(q->k[i], k))
            return str_c(q->v[i]);
    return (Str){0};
}

/**
 * Return the host of a URL without www.
 * @param url (Str)
 * @return (Str)
 */
Str short_host(Str url) {
    Str h = url_host_of(url);
    return str_starts(h, S("www.")) ? str_sub(h, 4, h.n) : h;
}

/**
 * Append s in base64 with padding.
 * @param s (Str)
 * @param o (Buf*)
 * @return (void)
 */
void base64_put(Str s, Buf* o) {
    static const char al[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < s.n; i += 3) {
        size_t k = MIN(s.n - i, (size_t)3);
        u32 v    = (u32)(u8)s.p[i] << 16 | (k > 1 ? (u32)(u8)s.p[i + 1] << 8 : 0) |
                   (k > 2 ? (u8)s.p[i + 2] : 0);
        buf_putc(o, al[v >> 18]);
        buf_putc(o, al[v >> 12 & 63]);
        buf_putc(o, k > 1 ? al[v >> 6 & 63] : '=');
        buf_putc(o, k > 2 ? al[v & 63] : '=');
    }
}

/**
 * Append a picture as a data: URL; nothing when there is none.
 * @param s (const Surface*) or NULL
 * @param out (Buf*)
 * @return (void)
 */
void surface_url(const Surface* s, Buf* out) {
    Buf png = {0};
    if (s && png_encode(s, &png)) {
        buf_puts(out, S("data:image/png;base64,"));
        base64_put(buf_str(&png), out);
    }
    buf_free(&png);
}

#define ICON_URLS 64

/**
 * Append the icon of a site as a data: URL; nothing when there is none.
 * @param prof (Profile*)
 * @param url (Str)
 * @param out (Buf*)
 * @return (void)
 */
void icon_url(Profile* prof, Str url, Buf* out) {
    Str host        = url_site_of(url);
    const char* had = map_get(&prof->icon_urls, host);
    if (had) {
        buf_puts(out, str_c(had));
        return;
    }
    Buf made = {0};
    surface_url(profile_icon(prof, url), &made);
    if (made.n) {
        buf_puts(out, buf_str(&made));
        if (prof->icon_urls.n >= ICON_URLS)
            profile_icon_urls_clear(prof);
        map_set(&prof->icon_urls, host, str_dupz(buf_str(&made)));
    }
    buf_free(&made);
}

/**
 * Append an <img> without alternative text.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param src (Str)
 * @return (void)
 */
void image(Element* parent, const char* cls, Str src) {
    Element* e = add(parent, T_img, cls);
    el_set(e, A_alt, S(""));
    el_set(e, A_src, src);
}

/**
 * Append an icon of the chrome as a drawing in the color of the text.
 * @param parent (Element*)
 * @param ic (Icon)
 * @param size (int)
 * @return (void)
 */
void glyph(Element* parent, Icon ic, int size) {
    Document* d  = parent->n.doc;
    Element *svg = el_new(d, NS_SVG, T_svg), *path = el_new(d, NS_SVG, T_path);
    char px[16];
    snprintf(px, sizeof px, "%d", size);
    el_set(svg, A_class, S("glyph"));
    el_set(svg, A_viewBox, S("0 0 16 16"));
    el_set(svg, A_width, str_c(px));
    el_set(svg, A_height, str_c(px));
    el_set(svg, ATOM("aria-hidden"), S("true"));
    el_set(path, A_d, ui_icon_path(ic));
    node_append(&svg->n, &path->n);
    if (ui_icon_fill(ic).n) {
        path = el_new(d, NS_SVG, T_path);
        el_set(path, A_d, ui_icon_fill(ic));
        el_set(path, ATOM("fill"), S("currentColor"));
        el_set(path, ATOM("stroke"), S("none"));
        node_append(&svg->n, &path->n);
    }
    node_append(&parent->n, &svg->n);
}

/**
 * Make a form run the action of a page of ours when it is sent.
 * @param form (Element*)
 * @return (void)
 */
void act_form(Element* form) {
    Element* e = add(form, T_input, NULL);
    el_set(e, A_type, S("hidden"));
    el_set(e, A_name, S("t"));
    el_set(e, A_value, page_nonce());
}

/**
 * Append an empty link that runs an action on a page of ours and return it.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param page (const char*)
 * @param key (const char*)
 * @param value (Str)
 * @param keep (Str) more parameters, already encoded, or empty
 * @return (Element*)
 */
Element* act_link(Element* parent, const char* cls, const char* page, const char* key, Str value,
                  Str keep) {
    Buf u = {0};
    buf_printf(&u, "about:%s?t=%s&%s=", page, nonce->s, key);
    url_percent_encode(value, "component", &u);
    if (keep.n) {
        buf_putc(&u, '&');
        buf_puts(&u, keep);
    }
    Element* a = link_to(parent, cls, buf_str(&u), S(""));
    buf_free(&u);
    return a;
}

/**
 * Append a link that runs an action on an about: page.
 * @param parent (Element*)
 * @param page (const char*)
 * @param key (const char*)
 * @param value (Str)
 * @param label (const char*)
 * @return (void)
 */
static void action(Element* parent, const char* page, const char* key, Str value,
                   const char* label) {
    text(act_link(parent, "act", page, key, value, S("")), str_c(label));
}

/**
 * Append a link that runs an action on item n of an about: page.
 * @param parent (Element*)
 * @param page (const char*)
 * @param key (const char*)
 * @param n (size_t)
 * @param label (const char*)
 * @return (void)
 */
static void action_n(Element* parent, const char* page, const char* key, size_t n,
                     const char* label) {
    char b[24];
    snprintf(b, sizeof b, "%zu", n);
    action(parent, page, key, str_c(b), label);
}

/**
 * Append the element for the choices of a setting, which VoiceOver names with each of them.
 * @param row (Element*)
 * @param title (const char*)
 * @return (Element*)
 */
Element* setting_choices(Element* row, const char* title) {
    Element* seg = add(row, T_div, "seg");
    el_set(seg, A_role, S("group"));
    el_set(seg, ATOM("aria-label"), tr_text(str_c(title)));
    return seg;
}

/**
 * Append a setting and return the element for its choices.
 * @param o (Doc*)
 * @param title (const char*)
 * @return (Element*)
 */
Element* setting(Doc* o, const char* title) {
    Element* r = add(o->main, T_div, "set");
    say(r, T_span, "what", str_c(title));
    return setting_choices(r, title);
}

/**
 * Tell VoiceOver that the element appended last is one of several choices.
 * @param seg (Element*)
 * @param on (bool) the present one
 * @return (void)
 */
void one_of(Element* seg, bool on) {
    Element* e = as_el(seg->n.last);
    el_set(seg, A_role, S("radiogroup"));
    el_set(e, A_role, S("radio"));
    el_set(e, ATOM("aria-checked"), on ? S("true") : S("false"));
}

/**
 * Append a choice of a setting: bold when it is on, else a link that sets it.
 * @param seg (Element*)
 * @param key (const char*)
 * @param v (int)
 * @param on (bool)
 * @param label (const char*)
 * @return (void)
 */
void choice(Element* seg, const char* key, int v, bool on, const char* label) {
    if (on)
        say(seg, T_b, NULL, str_c(label));
    else
        action_n(seg, "settings", key, (size_t)v, label);
    one_of(seg, on);
    if (on)
        el_set(as_el(seg->n.last), ATOM("data-key"), str_c(key));
}

/**
 * Leave the keyboard at a setting that was just made: the page is new, and Tab would start over.
 * @param main (Element*)
 * @param q (const Query*) what was chosen
 * @return (void)
 */
static void stay_there(Element* main, const Query* q) {
    for (Node* n = &main->n; n; n = node_next(n, &main->n)) {
        Str key = is_el(n) ? el_get(as_el(n), ATOM("data-key")) : S("");
        if (!key.n)
            continue;
        for (int i = 0; i < q->n; i++)
            if (str_eq(key, str_c(q->k[i]))) {
                el_set(as_el(n), A_tabindex, S("0"));
                el_set(as_el(n), A_autofocus, S(""));
                return;
            }
    }
}

/**
 * Have a link of the settings page come back to a part of it.
 * @param link (Element*)
 * @param id (const char*) of the part
 * @return (void)
 */
void stay_at(Element* link, const char* id) {
    Buf href = {0};
    buf_puts(&href, el_get(link, A_href));
    buf_printf(&href, "#%s", id);
    el_set(link, A_href, buf_str(&href));
    buf_free(&href);
}

/**
 * Append a choice of a setting that comes back to a part of the settings page.
 * @param seg (Element*)
 * @param part (const char*) its id
 * @param key (const char*)
 * @param v (int)
 * @param on (bool)
 * @param label (const char*)
 * @return (void)
 */
void choice_at(Element* seg, const char* part, const char* key, int v, bool on, const char* label) {
    choice(seg, key, v, on, label);
    if (!on)
        stay_at(as_el(seg->n.last), part);
}

/**
 * Append a number with commas between thousands.
 * @param b (Buf*)
 * @param n (size_t)
 * @return (void)
 */
void put_count(Buf* b, size_t n) { words_count(b, n); }

/**
 * Append the day on which a list was updated.
 * @param b (Buf*)
 * @param when (f64) wall_ms
 * @return (void)
 */
void put_updated(Buf* b, f64 when) {
    time_t then = (time_t)(when / 1000), now = time(NULL);
    struct tm day, today;
    char text[64];
    os_local_time(then, &day);
    os_local_time(now, &today);
    words_time(text, sizeof text, "%e %B %Y", &day);
    bool same = day.tm_yday == today.tm_yday && day.tm_year == today.tm_year;
    buf_printf(b, tr("updated %s"), same ? tr("today") : text + (text[0] == ' '));
}

/**
 * Compare two strings for qsort.
 * @param a (const void*) Str*
 * @param b (const void*) Str*
 * @return (int)
 */
static int by_name(const void* a, const void* b) { return str_cmp(*(const Str*)a, *(const Str*)b); }

typedef VEC(Str) Names;

/**
 * List the keys of a map in the order of the alphabet.
 * @param m (const Map*)
 * @param out (Names*) borrowed from the map
 * @return (void)
 */
static void keys_sorted(const Map* m, Names* out) {
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used)
            vec_push(out, m->ents[i].key);
    if (out->n)
        qsort(out->p, out->n, sizeof *out->p, by_name);
}

/**
 * Append a link of the settings that takes something back, with a name that tells it from others.
 * @param r (Element*)
 * @param part (const char*) id of the part of the page that it is in
 * @param key (const char*)
 * @param value (Str)
 * @param label (const char*)
 * @return (void)
 */
static void take_back(Element* r, const char* part, const char* key, Str value, const char* label) {
    action(r, "settings", key, value, label);
    Buf name = {0};
    buf_printf(&name, "%s " STR_FMT, tr(label), STR_ARG(value));
    el_set((Element*)r->n.last, ATOM("aria-label"), buf_str(&name));
    stay_at((Element*)r->n.last, part);
    buf_free(&name);
}

/**
 * List what a map of the settings names, if there is anything, each with a way to remove it.
 * @param o (Doc*)
 * @param m (const Map*)
 * @param title (const char*)
 * @param id (const char*) of the part of the page
 * @param key (const char*) the action that removes one
 * @return (void)
 */
void keys_rows(Doc* o, const Map* m, const char* title, const char* id, const char* key) {
    Names v = {0};
    keys_sorted(m, &v);
    if (v.n)
        el_set(say(o->main, T_h2, NULL, str_c(title)), A_id, str_c(id));
    for (size_t i = 0; i < v.n; i++) {
        Element* r = add(o->main, T_div, "filter");
        say(r, T_span, "what", v.p[i]);
        take_back(r, id, key, v.p[i], "Remove");
    }
    vec_free(&v);
}

/**
 * List the sites whose look the user changed and what is hidden there, if there are any.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
static void styled_sites(Profile* p, Doc* o) {
    Names v = {0};
    keys_sorted(&p->set.boosts, &v);
    if (v.n)
        el_set(say(o->main, T_h2, NULL, S("Sites you styled")), A_id, S("styled"));
    for (size_t i = 0; i < v.n; i++) {
        const Boost* b = map_get(&p->set.boosts, v.p[i]);
        Element* r     = add(o->main, T_div, "filter");
        Buf note       = {0};
        boost_note(b, &note);
        say(say(r, T_span, "what", v.p[i]), T_span, "sub", buf_str(&note));
        take_back(r, "styled", "unstyle", v.p[i], "Remove");
        for (size_t k = 0; k < b->hidden.n; k++) {
            r = add(o->main, T_div, "filter under");
            say(r, T_code, "dim", str_c(b->hidden.p[k]));
            note.n = 0;
            buf_printf(&note, STR_FMT " %s", STR_ARG(v.p[i]), b->hidden.p[k]);
            take_back(r, "styled", "unhide", buf_str(&note), "Show Again");
        }
        buf_free(&note);
    }
    vec_free(&v);
}

/**
 * Take back the look of a site, or show one of its hidden elements again.
 * @param q (const Query*)
 * @return (void)
 */
static void sites_action(const Query* q) {
    Str v = query_get(q, "unstyle");
    if (v.n)
        boost_forget(v);
    v              = query_get(q, "unhide");
    ptrdiff_t sp   = str_find_ch(v, ' ');
    const Str site = str_sub(v, 0, (size_t)MAX(sp, 0));
    Boost* b       = boost_of(site);
    for (size_t i = b ? b->hidden.n : 0; i-- > 0;)
        if (str_eq(str_c(b->hidden.p[i]), str_sub(v, (size_t)sp + 1, v.n)))
            boost_show(b, i);
    if (b)
        boost_changed(site);
}

/**
 * Append the choice of the language of the interface, in the names that the languages have for
 * themselves.
 * @param p (const Profile*)
 * @param o (Doc*)
 * @return (void)
 */
static void language_setting(const Profile* p, Doc* o) {
    Element* s = setting(o, "Language of the interface");
    choice(s, "language", 0, !*p->set.language, "Match System");
    for (int i = 0; i < LANGUAGES; i++)
        choice(s, "language", i + 1, !strcmp(p->set.language, words_languages[i].tag),
               words_languages[i].name);
    if (!words_language()->checked)
        say(as_el(s->n.parent->first), T_span, "sub",
            S("Translated by a machine: no native speaker has checked these words yet."));
}

/**
 * Build about:settings.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
static void page_settings(Profile* p, Doc* o) {
    static const char *const th[] = {"Match System", "Light", "Dark"}, *const size[] = {"Small",
                                                                                        "Normal",
                                                                                        "Large"};
    rules_style(o);
    say(head(o, S("Settings")), T_h1, NULL, S("Settings"));
    Element* s = setting(o, "Search with");
    for (int i = 0; i < nsearch_engines; i++)
        choice(s, "search", i, p->set.engine == i, search_engines[i].name);
    if (p->set.engine >= nsearch_engines)
        choice(s, "search", p->set.engine, true, engine_name(p->set.engine));
    link_to(setting(o, "Sites searched by a short word"), "btn alt", S("about:searches"),
            S("Site Searches"));
    s = setting(o, "Appearance");
    for (int i = 0; i < 3; i++)
        choice(s, "theme", i, p->set.theme == i, th[i]);
    s = setting(o, "Text of the interface");
    for (int i = TEXT_SMALL; i <= TEXT_LARGE; i++)
        choice(s, "text", i, p->set.text == i, size[i]);
    language_setting(p, o);
    s = setting(o, "Tabs");
    choice(s, "side", 1, p->set.sidebar, "In a Sidebar");
    choice(s, "side", 0, !p->set.sidebar, "Along the Top");
    s = setting(o, "Control-Tab goes to");
    choice(s, "recent", 1, p->set.tab_recent, "Tab Used Last");
    choice(s, "recent", 0, !p->set.tab_recent, "Next in the List");
    if (p->set.sidebar) {
        s = setting(o, "Rows of the sidebar");
        choice(s, "compact", 0, !p->set.compact, "Comfortable");
        choice(s, "compact", 1, p->set.compact, "Compact");
    } else {
        s = setting(o, "Bookmarks bar");
        choice(s, "bar", 1, p->set.bookmarks_bar, "Show");
        choice(s, "bar", 0, !p->set.bookmarks_bar, "Hide");
    }
    s = setting(o, "Ads and trackers");
    choice(s, "block", 1, p->set.block, "Block");
    choice(s, "block", 0, !p->set.block, "Allow");
    s = setting(o, "Cross-site tracking");
    choice(s, "follow", 0, p->set.no_follow, "Prevent");
    choice(s, "follow", 1, !p->set.no_follow, "Allow");
    encrypted_setting(p, o);
    s = setting(o, "WebGPU for pages");
    choice(s, "webgpu", 1, p->set.webgpu, "On");
    choice(s, "webgpu", 0, !p->set.webgpu, "Off");
    say(el_first_child(s->n.parent), T_span, "sub",
        S("Lets sites use your graphics chip. Sites already open may need a restart of the "
          "browser."));
    s = setting(o, "Clock on new tabs");
    choice(s, "clock", 1, p->set.clock, "Show");
    choice(s, "clock", 0, !p->set.clock, "Hide");
    if (p->set.unlisted.n) {
        s = setting(o, "Sites removed from new tabs");
        choice(s, "relist", 1, false, "Show Again");
    }
    s = setting(o, "Shortcuts");
    choice(s, "keys", KEYS_OWN, p->set.keys == KEYS_OWN, "Standard");
    choice(s, "keys", KEYS_SIDEBAR, p->set.keys == KEYS_SIDEBAR, "Sidebar Keys");
    link_to(say((Element*)s->n.parent->first, T_span, "sub", S("")), "more", S("about:shortcuts"),
            S("Change single ones"));
    s = setting(o, "When the browser opens");
    choice(s, "restore", 1, p->set.restore, "Restore Windows and Tabs");
    choice(s, "restore", 0, !p->set.restore, "Start with a New Tab");
    s = setting(o, "Same tabs in all windows");
    choice(s, "same", 1, p->set.same_tabs, "On");
    choice(s, "same", 0, !p->set.same_tabs, "Off");
    say(el_first_child(s->n.parent), T_span, "sub",
        S("Also pinned ones and folders. A page moves to the window you choose it in."));
    kept_settings(p, o);
    closed_settings(p, o);
    s = setting(o, "Put unused tabs to sleep");
    choice(s, "sleep", 0, !p->set.sleep, "Off");
    choice(s, "sleep", 1, p->set.sleep == 1, "After 30 Minutes");
    choice(s, "sleep", 2, p->set.sleep == 2, "After 2 Hours");
    power_setting(p, o);
    downloads_settings(p, o);
    s = setting(o, "Links from other programs");
    say(s, T_b, NULL, p->set.links == LINK_QUICK ? S("Quick Window") : S("Last Window"));
    link_to(s, NULL, S("about:links"), S("Rules and More"));
    if (plat_hands_off) {
        s = add(o->main, T_div, "set");
        say(say(s, T_span, "what", S("Offer the page in front to my other devices")), T_span, "sub",
            S("Using Apple Handoff, to nearby devices signed in to your Apple Account. "
              "Never from private windows or spaces with a lock."));
        s = setting_choices(s, "Offer the page in front to my other devices");
        choice(s, "handoff", 1, p->set.handoff, "On");
        choice(s, "handoff", 0, !p->set.handoff, "Off");
    }
    s = add(o->main, T_div, "set");
    say(s, T_span, "what", S("Location, camera, notifications"));
    link_to(s, "btn alt", S("about:permissions"), S("Permissions of Sites"));
    s = setting(o, "Folders that follow a feed");
    link_to(s, NULL, S("about:live"), S("Live Folders"));
    agents_settings(p, o);
    about_settings(p, o);
    s = setting(o, "Check spelling while typing");
    choice(s, "spelling", 1, p->set.spelling, "On");
    choice(s, "spelling", 0, !p->set.spelling, "Off");
    autofill_settings(p, o);
    passwords_settings(p, o);
    keys_rows(o, &p->set.awake, "Never put to sleep", "awake", "sleepy");
    styled_sites(p, o);
    translate_settings(p, o);
    dns_settings(p, o);
    proxy_settings(p, o);
    danger_settings(p, o);
    if (p->set.block) {
        lists_settings(o);
        rules_settings(o);
    }
    remove_setting(o);
}

/**
 * Append a row with a name and a value to a table.
 * @param table (Element*)
 * @param k (const char*)
 * @param v (Str)
 * @return (void)
 */
void fact(Element* table, const char* k, Str v) {
    Element* r = add(table, T_tr, NULL);
    say(r, T_td, "k", str_c(k));
    say(r, T_td, NULL, v);
}

/**
 * Build about:version.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
static void page_version(Profile* p, Doc* o) {
    Buf t = {0};
    about_style(o);
    Element* m = head(o, S("About"));
    buf_printf(&t, "%s %s", APP_NAME, release_info.version[0] ? release_info.version : APP_VERSION);
    say(m, T_h1, NULL, buf_str(&t));
    t.n = 0;
    say(m, T_p, "dim", S("A web browser written from scratch in C."));
    Element* b = add(add(m, T_table, NULL), T_tbody, NULL);
    os_describe(&t);
    fact(b, "System", buf_str(&t));
    fact(b, "Built", S(__DATE__ " " __TIME__));
    fact(b, "Compiler", S(__VERSION__));
    fact(b, "TLS", str_c(OpenSSL_version(OPENSSL_VERSION)));
    fact(b, "Profile", p->dir ? str_c(p->dir) : S("not saved"));
    about_links(m);
    buf_free(&t);
}

typedef struct Along {
    bool history, signins;
} Along;

/**
 * Append a button that runs an action of the import page and keeps the choice of what comes along.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param key (const char*)
 * @param v (int)
 * @param with (Along)
 * @param label (Str)
 * @return (Element*)
 */
static Element* import_link(Element* parent, const char* cls, const char* key, int v, Along with,
                            Str label) {
    Buf u = {0};
    buf_printf(&u, "about:import?t=%s&%s=%d&history=%d&signins=%d", nonce->s, key, v, with.history,
               with.signins);
    Element* a = link_to(parent, cls, buf_str(&u), label);
    buf_free(&u);
    return a;
}

/**
 * Append a row with a name, a line about it, and a button.
 * @param o (Doc*)
 * @param name (const char*)
 * @param about (const char*)
 * @return (Element*) the row, for the button
 */
static Element* import_row(Doc* o, const char* name, const char* about) {
    Element* r = add(o->main, T_div, "set");
    say(say(r, T_span, "what", str_c(name)), T_span, "sub", str_c(about));
    return r;
}

/**
 * Append the two choices for something that can come along.
 * @param s (Element*) of setting
 * @param with (Along)
 * @param signins (bool) the choice is about sign-ins, else about the history
 * @return (void)
 */
static void along_choice(Element* s, Along with, bool signins) {
    static const char* const labels[] = {"Leave Out", "Bring Along"};
    const bool now                    = signins ? with.signins : with.history;
    for (int i = 0; i < 2; i++) {
        Along then                                 = with;
        *(signins ? &then.signins : &then.history) = i;
        if (now == i)
            say(s, T_b, NULL, str_c(labels[i]));
        else
            import_link(s, NULL, "show", 1, then, str_c(labels[i]));
        one_of(s, now == i);
    }
}

/**
 * Append the button that goes on to the sign-ins of a browser.
 * @param b (Element*)
 * @param cls (const char*)
 * @param source (int) -1: it is chosen there
 * @return (void)
 */
static void signins_link(Element* b, const char* cls, int source) {
    char n[12];
    snprintf(n, sizeof n, "%d", source);
    text(act_link(b, cls, "signins", "from", str_c(n), S("")), S("Go On to Sign-ins"));
}

/**
 * Build the choice of what to import, with the browsers that are on this device.
 * @param with (Along) the pages visited and the sign-ins, too
 * @param o (Doc*)
 * @return (void)
 */
static void import_choice(Along with, Doc* o) {
    static const char* const what[2][2] = {
        {"Bookmarks", "Bookmarks and history"},
        {"Spaces and pinned tabs", "Spaces, pinned tabs and history"}};
    say(o->main, T_h1, NULL, S("Import From Another Browser"));
    say(o->main, T_p, "dim",
        S("The other browser stays as it is, and nothing leaves this device. What you have here "
          "already is not added twice."));
    along_choice(setting(o, "Browsing history"), with, false);
    Element* s = setting(o, "Sign-ins");
    along_choice(s, with, true);
    Element* title = el_first_child(s->n.parent);
    el_set(title, A_id, S("signins"));
    say(title, T_span, "sub",
        S("The cookies that keep you signed in to sites. They are as sensitive as passwords, and "
          "stay on this computer. You choose the profile, the sites and the space in the next "
          "step."));
    if (with.signins)
        signins_link(add(o->main, T_p, "buttons"), "btn alt", -1);
    for (int i = 0; import_source(i); i++)
        if (import_installed(i)) {
            Element* a = import_link(
                import_row(o, import_source(i), what[import_has_spaces(i)][with.history]),
                "btn alt", "from", i, with, S("Import"));
            Buf name = {0};
            buf_printf(&name, tr("Import from %s"), import_source(i));
            el_set(a, ATOM("aria-label"), buf_str(&name));
            buf_free(&name);
        }
    Element* file = import_link(
        import_row(o, "Another browser", "A bookmarks file (HTML) that it has exported"), "btn alt",
        "file", 1, with, S("Choose File\xE2\x80\xA6"));
    el_set(file, ATOM("aria-label"), tr_text(S("Choose a file with bookmarks")));
    passwords_offer(o);
}

/**
 * Append a row that says how many things were added and how many were there already.
 * @param table (Element*)
 * @param k (const char*)
 * @param n (ImportCount) nothing is appended when both are 0
 * @return (void)
 */
static void import_count(Element* table, const char* k, ImportCount n) {
    if (!n.added && !n.known)
        return;
    Buf t = {0};
    if (n.added) {
        put_count(&t, n.added);
        buf_puts(&t, n.known ? tr_text(S(" added, ")) : tr_text(S(" added")));
    }
    if (n.known) {
        put_count(&t, n.known);
        buf_puts(&t, n.known == 1 ? tr_text(S(" duplicate skipped"))
                                  : tr_text(S(" duplicates skipped")));
    }
    fact(table, k, buf_str(&t));
    buf_free(&t);
}

/**
 * Offer the sidebar shortcuts after an import that brought spaces, once.
 * @param o (Doc*)
 * @return (void)
 */
static void offer_keys(Doc* o) {
    Settings* s = &app.prof.set;
    if (s->keys_asked)
        return;
    s->keys_asked = true;
    profile_save_settings(&app.prof);
    Element* r = import_row(o, "Keep the shortcuts you know?",
                            "\xE2\x8C\x98"
                            "D pins a tab, \xE2\x8C\x98S shows and hides the "
                            "sidebar, and so on. Settings can change it later.");
    text(act_link(r, "btn alt", "shortcuts", "keys", S("1"), S("")), S("Use Sidebar Keys"));
}

/**
 * Build the page about an import that brought something.
 * @param r (const ImportReport*)
 * @param with (Along) the choice to go on with
 * @param source (int) the browser, or -1
 * @param o (Doc*)
 * @return (void)
 */
static void import_done(const ImportReport* r, Along with, int source, Doc* o) {
    Buf t = {0};
    buf_printf(&t, tr("Imported From %s"), r->from);
    say(o->main, T_h1, NULL, buf_str(&t));
    Element* b = add(add(o->main, T_table, NULL), T_tbody, NULL);
    import_count(b, "Bookmarks", r->marks);
    import_count(b, "Spaces", r->spaces);
    import_count(b, "Favorites", r->favs);
    import_count(b, "Pinned tabs", r->tabs);
    import_count(b, "History", r->pages);
    if (r->older) {
        t.n = 0;
        buf_puts(&t, tr_text(S("Older pages were left out: there is room for ")));
        put_count(&t, IMPORT_PAGES);
        fact(b, "", buf_str(&t));
    }
    if (r->no_room)
        fact(b, "Spaces left out",
             S("There is room for nine. The tabs of the others are in the last one."));
    if (r->other) {
        t.n = 0;
        put_count(&t, r->other);
        buf_puts(&t, r->other == 1 ? tr_text(S(" that is not a web address"))
                                   : tr_text(S(" that are not web addresses")));
        fact(b, "Left out", buf_str(&t));
    }
    if (r->unpinned) {
        t.n = 0;
        put_count(&t, r->unpinned);
        buf_puts(&t, r->unpinned == 1 ? tr_text(S(" tab that is not pinned"))
                                      : tr_text(S(" tabs that are not pinned")));
        fact(b, "Left in Arc", buf_str(&t));
    }
    if (r->damaged)
        fact(b, "Incomplete", S("A file is damaged or protected, so part of it is missing here."));
    buf_free(&t);
    if (r->spaces.added && space_count() > 1) {
        const char* keys = command_keys(CMD_SPACE_NEXT);
        bool side        = app.prof.set.sidebar;
        t                = (Buf){0};
        if (side)
            buf_puts(&t, tr_text(S("The dots at the bottom of the sidebar are the spaces. Click "
                                   "one")));
        if (*keys)
            buf_printf(&t,
                       side ? tr(", swipe on the sidebar, or press %s to change to the next.")
                            : tr("Press %s to change to the next space."),
                       keys);
        else if (side)
            buf_puts(&t, tr_text(S(", or swipe on the sidebar.")));
        say(o->main, T_p, "dim after", buf_str(&t));
        buf_free(&t);
    }
    if (str_eq(str_c(r->from), S("Arc")))
        offer_keys(o);
    b = add(o->main, T_p, "buttons");
    if (with.signins && source >= 0)
        signins_link(b, "btn", source);
    if (r->marks.added)
        link_to(b, with.signins ? "btn alt" : "btn", S("about:bookmarks"), S("Show Bookmarks"));
    if (r->pages.added)
        link_to(b, "btn alt", S("about:history"), S("Show History"));
    import_link(b, "btn alt", "show", 1, with, S("Import More"));
}

/**
 * Build the page about an import that brought nothing: refused by the system, damaged, or empty.
 * @param r (const ImportReport*)
 * @param with (Along) the choice to go back to
 * @param source (int) the browser, or -1
 * @param o (Doc*)
 * @return (void)
 */
static void import_failed(const ImportReport* r, Along with, int source, Doc* o) {
    Buf t      = {0};
    bool stop  = r->state == IMPORT_DENIED;
    Element* m = o->main;
    if (stop)
        buf_printf(&t, tr("%s Protects the Files of %s"), os_brand.hint, r->from);
    else
        buf_printf(
            &t, r->damaged ? tr("Nothing Could Be Read From %s") : tr("Nothing to Import From %s"),
            r->from);
    say(m, T_h1, NULL, buf_str(&t));
    buf_free(&t);
    if (stop) {
        say(m, T_p, NULL,
            os_brand.meta_keys
                ? S("To let this browser read them, open System Settings > Privacy & Security > "
                    "Full Disk Access, turn it on for " APP_NAME ", and open " APP_NAME
                    " again. You can turn it off afterwards.")
                : S("This browser does not have the right to read them."));
        say(m, T_p, NULL,
            S("Or export the bookmarks to a file in the other browser and choose that file here. "
              "In Safari, that is File > Export Browsing Data to File."));
    } else
        say(m, T_p, NULL,
            r->damaged
                ? S("Its files are damaged or in a format this browser does not know. Exporting "
                    "the bookmarks to a file in the other browser may still work.")
                : S("No bookmarks or tabs were found."));
    Element* b = add(m, T_p, "buttons");
    if (with.signins && source >= 0 && !stop)
        signins_link(b, "btn", source);
    if (stop && os_brand.meta_keys)
        import_link(b, "btn", "access", 1, with, S("Open System Settings"));
    import_link(b, "btn alt", "file", 1, with, S("Choose File\xE2\x80\xA6"));
    import_link(b, "btn alt", "show", 1, with, S("Back"));
}

/**
 * Build about:import, first importing what its URL asks for.
 * @param p (Profile*)
 * @param q (const Query*)
 * @param act (bool)
 * @param o (Doc*)
 * @return (void)
 */
static void page_import(Profile* p, const Query* q, bool act, Doc* o) {
    Str from = query_get(q, "from"), more = query_get(q, "history"), sign = query_get(q, "signins");
    const Along with = {.history = act && more.n && atoi(more.p),
                        .signins = act && sign.n && atoi(sign.p)};
    const int source = from.n ? atoi(from.p) : -1;
    ImportReport r   = {.state = IMPORT_CANCELED};
    if (act && from.n)
        r = import_run(p, source, with.history);
    else if (act && query_get(q, "file").n)
        r = import_choose(p);
    else if (act && query_get(q, "access").n)
        plat_privacy_settings();
    head(o, S("Import"));
    if (act && passwords_import(q, o))
        return;
    if (r.state == IMPORT_CANCELED || !r.from)
        import_choice(with, o);
    else if (r.state == IMPORT_DONE)
        import_done(&r, with, source, o);
    else
        import_failed(&r, with, source, o);
    if (query_get(q, "welcome").n)
        link_to(add(o->main, T_p, "buttons"), "btn", S("about:welcome?step=3"), S("Continue"));
}

/**
 * Tell whether a URL is the start page.
 * @param url (Str)
 * @return (bool)
 */
bool pages_is_new_tab(Str url) { return str_eq(url, S("about:newtab")); }

/**
 * Take over and save the settings that the URL of the settings page changes.
 * @param p (Profile*)
 * @param q (const Query*)
 * @return (void)
 */
void settings_action(Profile* p, const Query* q) {
    Str v;
    if ((v = query_get(q, "search")).n)
        p->set.engine = CLAMP(atoi(v.p), 0, engine_count() - 1);
    if ((v = query_get(q, "theme")).n) {
        p->set.theme = (u8)CLAMP(atoi(v.p), 0, 2);
        plat_apply_theme(p->set.theme);
    }
    if ((v = query_get(q, "bar")).n) {
        p->set.bookmarks_bar = atoi(v.p) != 0;
        plat_marks_changed();
    }
    if ((v = query_get(q, "text")).n) {
        p->set.text = (u8)CLAMP(atoi(v.p), TEXT_SMALL, TEXT_LARGE);
        plat_marks_changed();
    }
    if ((v = query_get(q, "restore")).n) {
        p->set.restore = atoi(v.p) != 0;
        jars_set_resume(false);
    }
    if ((v = query_get(q, "same")).n) {
        p->set.same_tabs = atoi(v.p) != 0;
        same_touch();
    }
    if ((v = query_get(q, "block")).n) {
        p->set.block = atoi(v.p) != 0;
        block_rules_changed();
    }
    if ((v = query_get(q, "follow")).n) {
        p->set.no_follow = atoi(v.p) != 1;
        follow_apply();
        block_rules_changed();
    }
    if ((v = query_get(q, "webgpu")).n) {
        p->set.webgpu = atoi(v.p) != 0;
        webgpu_apply();
    }
    if ((v = query_get(q, "recent")).n)
        p->set.tab_recent = atoi(v.p) != 0;
    if ((v = query_get(q, "keys")).n)
        keys_use(atoi(v.p) == KEYS_SIDEBAR ? KEYS_SIDEBAR : KEYS_OWN);
    lists_action(q);
    rules_action(q);
    power_action(p, q);
    downloads_action(p, q);
    if ((v = query_get(q, "sleep")).n) {
        p->set.sleep  = (u8)CLAMP(atoi(v.p), 0, 2);
        app.sleep_due = 0;
    }
    if ((v = query_get(q, "language")).n) {
        const int i = CLAMP(atoi(v.p), 0, LANGUAGES);
        language_choose(i ? words_languages[i - 1].tag : "");
    }
    if ((v = query_get(q, "handoff")).n)
        p->set.handoff = atoi(v.p) != 0;
    if ((v = query_get(q, "spelling")).n)
        spell_switch(atoi(v.p) != 0);
    closed_action(p, q);
    if ((v = query_get(q, "sleepy")).n)
        map_del(&p->set.awake, v);
    if ((v = query_get(q, "side")).n && (atoi(v.p) != 0) != p->set.sidebar && app_front())
        win_command(app_front(), CMD_SIDEBAR_MODE);
    if ((v = query_get(q, "compact")).n && (atoi(v.p) != 0) != p->set.compact && app_front())
        win_command(app_front(), CMD_COMPACT);
    start_action(p, q, NULL);
    autofill_set(p, q);
    about_action(p, q);
    passwords_set(p, q);
    sites_action(q);
    danger_action(p, q);
    kept_action(p, q);
    dns_action(p, q);
    translate_action(p, q);
    proxy_action(p, q);
    profile_save_settings(p);
}

/**
 * Build a page about spaces, or about who acts or is signed in there.
 * @param p (Profile*)
 * @param name (Str)
 * @param q (Query*)
 * @param act (bool) the URL has our nonce
 * @param at (Doc*)
 * @return (bool) false when it is another page
 */
static bool build_space(Profile* p, Str name, Query* q, bool act, Doc* at) {
    if (str_eq(name, S("space")))
        page_space(q, act, at);
    else if (str_eq(name, S("locked")))
        page_locked(act, at);
    else if (str_eq(name, S("kept")))
        page_kept(q, at);
    else if (str_eq(name, S("agents")))
        page_agents(p, q, act, at);
    else if (str_eq(name, S("signins")))
        page_signins(q, act, at);
    else
        return false;
    return true;
}

/**
 * Build the settings, after the choice in the URL.
 * @param p (Profile*)
 * @param q (Query*)
 * @param act (bool)
 * @param at (Doc*)
 * @return (void)
 */
static void build_settings(Profile* p, Query* q, bool act, Doc* at) {
    if (act)
        settings_action(p, q);
    page_settings(p, at);
    if (act)
        stay_there(at->main, q);
}

/**
 * Run the action of a page, if there is one, and build the page; false when its name is unknown.
 * @param p (Profile*)
 * @param name (Str)
 * @param q (Query*)
 * @param act (bool) the URL has our nonce, so it is from a page of ours
 * @param at (Doc*)
 * @return (bool)
 */
static bool build_named(Profile* p, Str name, Query* q, bool act, Doc* at) {
    if (p->incognito && private_page_elsewhere(name))
        pages_message(at->page, at->d, S("Not in a private window"),
                      S("Choose it in a menu or the command bar: it opens in an ordinary window."));
    else if (str_eq(name, S("newtab"))) {
        if (act)
            start_action(p, q, at->page);
        page_new_tab(p, at);
    } else if (str_eq(name, S("welcome"))) {
        if (act)
            settings_action(p, q);
        page_welcome(p, q, act, at);
    } else if (str_eq(name, S("history")))
        page_history(p, query_get(q, "q"), at);
    else if (str_eq(name, S("bookmarks")))
        page_bookmarks(p, query_get(q, "q"), at);
    else if (str_eq(name, S("downloads")))
        page_downloads(p, query_get(q, "q"), at);
    else if (str_eq(name, S("permissions")))
        page_permissions(p, q, act, at);
    else if (str_eq(name, S("autofill")))
        page_autofill(query_get(q, "q"), at);
    else if (str_eq(name, S("passwords")))
        page_passwords(query_get(q, "q"), at);
    else if (str_eq(name, S("passkeys")))
        page_passkeys(query_get(q, "q"), at);
    else if (str_eq(name, S("searches")))
        page_searches(query_get(q, "q"), at);
    else if (str_eq(name, S("shortcuts"))) {
        if (act)
            settings_action(p, q);
        page_shortcuts(query_get(q, "q"), at);
    } else if (str_eq(name, S("settings")))
        build_settings(p, q, act, at);
    else if (str_eq(name, S("import")))
        page_import(p, q, act, at);
    else if (str_eq(name, S("links")))
        page_links(p, q, act, at);
    else if (str_eq(name, S("extensions")))
        page_extensions(p, q, act, at);
    else if (str_eq(name, S("version")) || str_eq(name, S("about")))
        page_version(p, at);
    else
        return build_space(p, name, q, act, at) || shelf_build(name, q, act, at) ||
               about_build(p, name, q, act, at);
    return true;
}

/**
 * Build an about: page into d, first running the action in its URL; false if unknown.
 * @param p (Profile*)
 * @param pg (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @return (bool)
 */
bool pages_build(Profile* p, Page* pg, Document* d, Str url) {
    if (!str_starts(url, S("about:")))
        return false;
    Str r       = str_sub(url, 6, url.n);
    ptrdiff_t h = str_find_ch(r, '#');
    if (h >= 0)
        r = str_sub(r, 0, (size_t)h);
    ptrdiff_t qm = str_find_ch(r, '?');
    Str name     = qm < 0 ? r : str_sub(r, 0, (size_t)qm);
    Query q      = {0};
    if (qm >= 0)
        url_form_parse(str_sub(r, (size_t)qm + 1, r.n), query_cb, &q);
    Doc doc = {.page = pg, .d = d};
    nonce_find(pg);
    bool act = q.t && nonce_ok(str_c(q.t));
    if (!nonce->s[0] || act)
        new_nonce();
    bool ok = build_named(p, name, &q, act, &doc);
    if (act)
        settings_stale(pg);
    query_free(&q);
    return ok;
}

/**
 * Tell whether s contains one of the words, a NULL-terminated list, ignoring ASCII case.
 * @param s (Str)
 * @param words (const char* const*)
 * @return (bool)
 */
static bool mentions(Str s, const char* const* words) {
    for (; *words; words++) {
        Str w = str_c(*words);
        for (size_t i = 0; i + w.n <= s.n; i++)
            if (str_ieq(str_sub(s, i, i + w.n), w))
                return true;
    }
    return false;
}

typedef struct Trouble {
    const char* words[7];
    const char *title, *why;
    bool plain;
} Trouble;

static const Trouble troubles[] = {
    {{"crash: "},
     "This page has crashed",
     "It ran in a process of its own, and that has ended. Nothing else is affected: the browser "
     "and the pages of other sites go on.",
     false},
    {{"stuck: "},
     "This page was stopped",
     "Its layout did not come to an end and kept the browser from doing anything else. "
     "Trying again may help when the page was still loading.",
     false},
    {{"proxy: it wants a name"},
     "The proxy asks for a password",
     "Your connections go through a proxy that lets nobody pass without a name and a password. "
     "Nothing was sent past it.",
     false},
    {{"proxy: it wants a kind"},
     "The proxy asks for an unknown kind of login",
     "Your connections go through a proxy that wants a kind of login which the browser does not "
     "know. Nothing was sent past it.",
     false},
    {{"proxy: the settings"},
     "The proxy was changed",
     "This page was on its way when the settings for the proxy changed, so it was stopped.",
     false},
    {{NET_PROXY_UNKNOWN},
     "The proxy of your system is not known",
     "Your system wants connections to go through a proxy, and the browser could not find out "
     "which one. Nothing was sent past it. Write its address in the settings, or connect without "
     "it: sites then see the address of your connection, until you change that in the settings.",
     false},
    {{"proxy: it does not let"},
     "The proxy does not allow this site",
     "Your connections go through a proxy, and it refuses to connect to this one. Nothing was "
     "sent past it.",
     false},
    {{"proxy: "},
     "The proxy does not answer",
     "Your connections go through a proxy, and it cannot be reached or does not work. Nothing was "
     "sent past it. Check the settings for the proxy, or your connection.",
     false},
    {{"the proxy could not reach"},
     "The proxy found no server",
     "Your connections go through a proxy, and it could not connect to this site. Check the "
     "spelling, or try again in a moment.",
     false},
    {{"status: 404", "status: 410"},
     "This page does not exist",
     "The site has nothing at this address. Check the spelling; the page may also have been moved "
     "or deleted.",
     false},
    {{"status: 401", "status: 403"},
     "The site does not show you this page",
     "You may have to sign in there first, or the page may not be meant for everybody.",
     false},
    {{"status: 5"},
     "The site has a problem",
     "It answered that something went wrong on its side. Trying again in a moment often helps.",
     false},
    {{"status: "}, "The site sent no page", "It refused the request and did not say why.", false},
    {{"certificate", "cert ", "self-signed", "self signed", "verify"},
     "This connection is not private",
     "The site could not prove who it is, so nothing was sent to it. Someone may be "
     "intercepting the connection, or the site is set up incorrectly.",
     false},
    {{"encrypted name server"},
     "The name server does not answer",
     "In Settings, a server for encrypted DNS is chosen that finds the addresses of sites, and it "
     "does not answer. Check your connection, or choose another server or \"Off\" there.",
     false},
    {{"resolve", "dns", "nodename", "not known", "no such host"},
     "Server not found",
     "There is no server at this address. Check the spelling and your internet connection.",
     false},
    {{"blocked: port"},
     "This port is blocked",
     "The address names a network port that is meant for something other than web pages, "
     "so the browser does not connect to it.",
     false},
    {{"refused"},
     "Connection refused",
     "The server is reachable but does not accept connections at this address.",
     true},
    {{"timed out", "timeout"},
     "The server took too long to answer",
     "It may be overloaded or offline. Trying again in a moment often helps.",
     true},
    {{"too many redirects"},
     "Too many redirects",
     "The site keeps sending the browser in a circle.",
     false},
    {{"redirect"},
     "This page leads to a wrong address",
     "The site sent the browser on to an address that cannot be opened.",
     false},
    {{"tls", "ssl", "handshake"},
     "No secure connection",
     "The browser and the server could not agree on how to encrypt the connection.",
     true},
    {{"unreachable", "network is down", "offline"},
     "You appear to be offline",
     "The network cannot be reached. Check your connection.",
     false},
};

/**
 * Explain in plain words why a load failed.
 * @param url (Str)
 * @param err (Str)
 * @return (const Trouble*)
 */
static const Trouble* explain(Str url, Str err) {
    static const Trouble file = {
        .title = "File not found",
        .why   = "The file may have been moved, or you may not have permission to read it."};
    static const Trouble other = {.title = "This page could not be opened",
                                  .why   = "Something went wrong while loading the page.",
                                  .plain = true};
    for (size_t i = 0; i < ARRAY_LEN(troubles); i++)
        if (mentions(err, troubles[i].words))
            return &troubles[i];
    return str_starts(url, S("file:")) ? &file : &other;
}

/**
 * Build the page for a load that failed with err, explained in plain words.
 * @param pg (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (void)
 */
void pages_error(Page* pg, Document* d, Str url, Str err) {
    Str host         = url_host_of(url);
    const Trouble* t = explain(url, err);
    Doc o            = {.page = pg, .d = d};
    trouble_style(&o);
    Element* m = head(&o, str_c(t->title));
    el_set(m, A_class, S("trouble"));
    say(m, T_h1, NULL, str_c(t->title));
    if (host.n)
        say(m, T_p, "dim", host);
    say(m, T_p, NULL, str_c(t->why));
    Element* b = add(m, T_p, "buttons");
    if (!str_starts(err, S("blocked: file")))
        link_to(b, "btn", url, t == troubles ? S("Reload") : S("Try Again"));
    kept_offer(b, url);
    if (t->plain && str_starts(url, S("https://"))) {
        Buf plain = {0};
        buf_puts(&plain, S("http://"));
        buf_puts(&plain, str_sub(url, 8, url.n));
        link_to(b, "btn alt", buf_str(&plain), S("Try Without Encryption"));
        buf_free(&plain);
    }
    trouble_offers(tab_of_page(pg), m, b, url, err);
    say(add(m, T_p, "dim"), T_code, NULL, str_sub(err, 0, 500));
}

/**
 * Build a page with a single line of text.
 * @param pg (Page*)
 * @param d (Document*)
 * @param title (Str)
 * @param s (Str)
 * @return (void)
 */
void pages_message(Page* pg, Document* d, Str title, Str s) {
    Doc o = {.page = pg, .d = d};
    say(head(&o, title), T_p, "dim lone", s);
}

/**
 * Build the view-source page of url; coloring never changes the text.
 * @param pg (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param src (Str)
 * @return (void)
 */
void pages_source(Page* pg, Document* d, Str url, Str src) {
    Buf title = {0};
    buf_puts(&title, tr_text(S("Source of ")));
    buf_puts(&title, url);
    Doc o        = {.page = pg, .d = d};
    Element* pre = add(begin(&o, buf_str(&title)), T_pre, "source");
    buf_free(&title);
    size_t i = 0, spans = 0;
    const size_t max_spans = 60000;
    while (i < src.n) {
        size_t a = i;
        Str rest = str_sub(src, i, src.n);
        bool tag = src.p[i] == '<' && spans < max_spans && rest.n > 1 &&
                   (ch_alpha(rest.p[1]) || rest.p[1] == '/' || rest.p[1] == '!');
        if (!tag) {
            do
                i++;
            while (i < src.n && (src.p[i] != '<' || spans >= max_spans));
            text(pre, str_sub(src, a, i));
            continue;
        }
        spans++;
        if (str_starts(rest, S("<!--"))) {
            ptrdiff_t e = str_find(rest, S("-->"));
            size_t n    = e < 0 ? rest.n : (size_t)e + 3;
            say(pre, T_span, "note", str_sub(rest, 0, n));
            i += n;
            continue;
        }
        size_t n   = 1, from;
        char quote = 0;
        while (n < rest.n && !ch_ws(rest.p[n]) && rest.p[n] != '>')
            n++;
        say(pre, T_span, "tag", str_sub(rest, 0, n));
        from = n;
        for (; n < rest.n; n++) {
            char c = rest.p[n];
            if (quote) {
                if (c == quote) {
                    say(pre, T_span, "val", str_sub(rest, from, n + 1));
                    from  = n + 1;
                    quote = 0;
                }
            } else if ((c == '"' || c == '\'') && spans < max_spans) {
                text(pre, str_sub(rest, from, n));
                from  = n;
                quote = c;
                spans++;
            } else if (c == '>')
                break;
        }
        if (quote)
            say(pre, T_span, "val", str_sub(rest, from, n));
        else
            text(pre, str_sub(rest, from, n));
        if (n < rest.n) {
            say(pre, T_span, "tag", S(">"));
            n++;
        }
        i += n;
    }
}
