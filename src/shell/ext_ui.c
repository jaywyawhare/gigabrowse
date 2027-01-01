#include "ext.h"
#include "os.h"
#include "cssc.h"
#include "kit.h"
#include "window_priv.h"
#include <stdio.h>

#define BTN 28.f
#define POPUP_GAP 6.f

enum { POPUP_MAX_W = 800, POPUP_MAX_H = 600, POPUP_MIN = 25, LOOK_MS = 100, EXT_ITEM_0 = 100000 };

/**
 * Return the extension with the i-th button.
 * @param i (int)
 * @return (Ext*) or NULL
 */
static Ext* ext_nth(int i) {
    for (size_t k = 0; k < exts.n && !app.prof.incognito; k++)
        if (exts.p[k]->on && exts.p[k]->m->action && !i--)
            return exts.p[k];
    return NULL;
}

/**
 * Return how many buttons there are.
 * @return (int)
 */
static int ext_nbuttons(void) {
    int n = 0;
    while (ext_nth(n))
        n++;
    return n;
}

/**
 * Return the tab that the bar is about: the one below the page of a button.
 * @param w (Win*)
 * @return (Tab*) or NULL
 */
Tab* bar_tab(Win* w) { return w->peek && w->peek->popup[0] ? win_base(w) : win_tab(w); }

/**
 * Place the buttons in a row.
 * @param g (Geom*)
 * @param x (f32) where the first one begins
 * @param y (f32)
 * @param room (int) for so many
 * @return (int) how many places were used
 */
static int place(Geom* g, f32 x, f32 y, int room) {
    const int n    = ext_nbuttons();
    const int fits = MIN(room, EXT_BUTTONS), shown = n > fits ? fits - 1 : n;
    for (int i = 0; i < shown; i++)
        g->exts[i] = (Rect){x + (f32)i * (BTN + 2), y, BTN, BTN};
    if (n > fits)
        g->exts[EXT_BUTTONS] = (Rect){x + (f32)shown * (BTN + 2), y, BTN, BTN};
    return MIN(n, fits);
}

/**
 * Lay out the buttons at the end of the toolbar.
 * @param w (Win*)
 * @param g (Geom*)
 * @param right (f32) where the room ends
 * @param y (f32) top of the toolbar's buttons
 * @return (f32) where it ends for the others
 */
f32 ext_bar_layout(Win* w, Geom* g, f32 right, f32 y) {
    const int room = CLAMP((int)((w->w - 420) / 60), 1, EXT_BUTTONS), n = MIN(ext_nbuttons(), room);
    if (!n || !ext_knows(bar_tab(w)))
        return right;
    const f32 width = (f32)n * (BTN + 2);
    place(g, right - width, y + 1, room);
    return right - width - 6;
}

/**
 * Lay out the buttons in a row of the sidebar.
 * @param w (Win*)
 * @param g (Geom*)
 * @param r (Rect) the place for it
 * @return (f32) the height it takes
 */
f32 ext_side_layout(Win* w, Geom* g, Rect r) {
    if (!ext_knows(bar_tab(w)))
        return 0;
    return place(g, r.x, r.y, (int)((r.w + 2) / (BTN + 2))) ? BTN + 6 : 0;
}

/**
 * Return the button at a point.
 * @param g (const Geom*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when there is none
 */
HitId ext_hit(const Geom* g, f32 x, f32 y) {
    for (int i = 0; i <= EXT_BUTTONS; i++)
        if (in(g->exts[i], x, y))
            return (HitId){H_EXT, i};
    return (HitId){H_NONE, 0};
}

/**
 * Draw what a button says beside its picture.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param e (Ext*)
 * @param tab (int)
 * @param r (Rect) of the button
 * @return (void)
 */
static void paint_badge(Canvas* c, const Theme* t, Ext* e, int tab, Rect r) {
    static const TextStyle small = {8.5f, 700, false};
    char count[16];
    const ExtFace* f = ext_face(e, tab, false);
    const ExtFace* g = ext_face(e, 0, false);
    Str s            = f && f->badge ? str_c(f->badge) : g && g->badge ? str_c(g->badge) : S("");
    if (e->counts && f && f->hits) {
        snprintf(count, sizeof count, "%d", f->hits);
        s = str_c(count);
    }
    if (!s.n)
        return;
    Color back   = f && f->has_back ? f->back : g && g->has_back ? g->back : t->accent;
    back.a       = 1;
    Color ink    = f && f->has_text   ? f->text
                   : g && g->has_text ? g->text
                                      : col_hex(color_lum(back) > .4f ? 0x111111 : 0xffffff);
    const f32 tw = MIN(ui_text_w(s, small), 22), bw = MAX(tw + 6, 12);
    const Rect b = {MIN(r.x + r.w - bw + 2, r.x + r.w / 2 + 1), r.y + r.h - 12, bw, 12};
    ui_rrect(c, grow(b, 1), 5, t->bg);
    ui_rrect(c, b, 4.5f, back);
    ui_text(c, b, s, small, ink, TX_CENTER | TX_CLIP);
}

/**
 * Draw the buttons.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void ext_paint(Win* w, Canvas* c, const Theme* t) {
    Tab* tab = bar_tab(w);
    for (int i = 0; i < EXT_BUTTONS && tab; i++) {
        const Rect r = w->g.exts[i];
        Ext* e       = rect_empty(r) ? NULL : ext_nth(i);
        if (!e)
            continue;
        const bool open = w->peek && !strcmp(w->peek->popup, e->id);
        if (open)
            ui_rrect(c, r, 7, t->press);
        else
            paint_hot(w, c, t, r, 7, H_EXT, i);
        const bool quiet = !ext_enabled(e, tab->id) || !ext_allowed(e, str_c(tab->url));
        Buf mono         = {0};
        buf_puts(&mono, S("https://"));
        buf_puts(&mono, e->m->name);
        canvas_save(c);
        if (quiet)
            canvas_set_alpha(c, .4f);
        site_icon(c, t, ext_icon(e, tab->id), buf_str(&mono), r.x + r.w / 2, r.y + r.h / 2, 17);
        canvas_restore(c);
        buf_free(&mono);
        if (!quiet)
            paint_badge(c, t, e, tab->id, r);
    }
    button(w, c, t, H_EXT, w->g.exts[EXT_BUTTONS], IC_MORE, true, 15);
}

/**
 * Append the name of a button.
 * @param w (Win*)
 * @param i (int)
 * @param b (Buf*)
 * @return (void)
 */
void ext_button_name(Win* w, int i, Buf* b) {
    Ext* e   = i < EXT_BUTTONS ? ext_nth(i) : NULL;
    Tab* tab = bar_tab(w);
    if (!e || !tab) {
        buf_puts(b, tr_text(S("More extensions")));
        return;
    }
    Str title = ext_title(e, tab->id);
    buf_puts(b, str_cut(title, 200));
    if (str_find(title, e->m->name) < 0) {
        buf_puts(b, title.n ? S(" \xC2\xB7 ") : S(""));
        buf_puts(b, e->m->name);
    }
    if (!ext_allowed(e, str_c(tab->url)))
        buf_puts(b, tr_text(S(" (off on this site)")));
}

/**
 * Close the page of a button.
 * @param w (Win*)
 * @return (bool) false when there is none
 */
bool ext_popup_close(Win* w) {
    if (!w || !w->peek || !w->peek->popup[0])
        return false;
    peek_close(w);
    return true;
}

/**
 * Do what a click on the button of an extension does: open its page or tell the extension.
 * @param w (Win*)
 * @param e (Ext*)
 * @return (void)
 */
void ext_button_run(Win* w, Ext* e) {
    const bool again = w->peek && !strcmp(w->peek->popup, e->id);
    ext_popup_close(w);
    Tab* t = win_tab(w);
    if (again || !t || app.in_page || !ext_enabled(e, t->id))
        return;
    if (!ext_allowed(e, str_c(t->url))) {
        win_toast(w, "This extension is off on this site. Right-click its button to change that.",
                  0);
        return;
    }
    ext_visit(e, t);
    Str page = ext_popup(e, t->id);
    Buf url  = {0};
    if (!page.n) {
        Buf b = {0};
        buf_putc(&b, '[');
        tab_json(e, t, &b);
        buf_putc(&b, ']');
        ext_fire(e, S("action.onClicked"), buf_str(&b));
        buf_free(&b);
    } else if (ext_url(e, page, &url) && str_starts(buf_str(&url), S("chrome-extension:"))) {
        Tab* p = tab_make(w, buf_str(&url), e->m->name);
        memcpy(p->popup, e->id, sizeof p->popup);
        for (int i = 0; ext_nth(i); i++)
            if (ext_nth(i) == e)
                p->popup_at = rect_empty(w->g.exts[i]) ? EXT_BUTTONS : i;
        find_close(w);
        peek_show(w, p);
    }
    buf_free(&url);
}

/**
 * Place the page of a button beside it.
 * @param w (Win*) with such a page
 * @param g (Geom*)
 * @return (void)
 */
void ext_popup_layout(Win* w, Geom* g) {
    const Ext* e  = ext_find(str_c(w->peek->popup));
    const Rect a  = g->area;
    const Rect at = g->exts[w->peek->popup_at];
    const f32 pw = e && e->pop_w > 0 ? e->pop_w : 320, ph = e && e->pop_h > 0 ? e->pop_h : 200;
    const f32 cw = MIN(pw, a.w - 2 * POPUP_GAP), ch = MIN(ph, a.h - 2 * POPUP_GAP);
    Rect r = {a.x + POPUP_GAP, CLAMP(at.y, a.y + POPUP_GAP, MAX(a.y, a.y + a.h - ch - POPUP_GAP)),
              MAX(cw, 1), MAX(ch, 1)};
    if (!win_side(w))
        r = (Rect){CLAMP(at.x + at.w - cw, a.x + POPUP_GAP, MAX(a.x, a.x + a.w - cw - POPUP_GAP)),
                   a.y + 2, MAX(cw, 1), MAX(ch, 1)};
    g->peek = g->page = r;
}

/**
 * Draw what is around the page of a button.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void ext_popup_paint(Win* w, Canvas* c, const Theme* t) {
    const Rect r = grow(w->g.peek, 1 / w->dpr);
    ui_shadow(c, r, 8, 5, 12, col_a(t->shadow, .8f));
    ui_rrect(c, r, 7.5f, color_over(t->card, t->card_edge));
}

static const CRule shrunk[] = {
    R(SEL(TAG(html)), DI(width, KW(min_content)), DI(height, KW(auto)), DI(min_height, PX(0))),
    R(SEL(TAG(body)), DI(min_height, PX(0))),
};

/**
 * Give the page of a button the size of what is in it.
 * @param w (Win*)
 * @param e (Ext*)
 * @return (void)
 */
static void popup_measure(Win* w, Ext* e) {
    static Sheet* shrink;
    Tab* t         = w->peek;
    Page* p        = t->page;
    Element* html  = doc_element(page_document(p));
    const Rect a   = w->g.area;
    const int wide = (int)MIN(POPUP_MAX_W, a.w - 2 * POPUP_GAP),
              tall = (int)MIN(POPUP_MAX_H, a.h - 2 * POPUP_GAP);
    if (!html || wide < POPUP_MIN || tall < POPUP_MIN)
        return;
    if (!shrink)
        shrink = sheet_from_table(shrunk, ARRAY_LEN(shrunk), ORIGIN_USER);
    PG(page_inject_sheet(p, shrink, true); page_resize(p, wide, POPUP_MIN, w->dpr);
       page_update_rendering(p));
    if (w->peek != t)
        return;
    const Box* b = box_of(&html->n);
    f32 pw = b ? ceilf(box_page_rect((Box*)(uintptr_t)b, false).w) : 0, more = 0, ph = 0;
    pw = CLAMP(pw, POPUP_MIN, (f32)wide);
    PG(page_eject_sheet(p, shrink); page_resize(p, (int)pw, POPUP_MIN, w->dpr);
       page_update_rendering(p));
    if (w->peek != t)
        return;
    if (layout_root(page_layout(p)))
        box_overflow_range(layout_root(page_layout(p)), &more, &ph);
    ph = CLAMP(ceilf(ph) + POPUP_MIN, POPUP_MIN, (f32)tall);
    PG(page_resize(p, (int)pw, (int)ph, w->dpr));
    if (pw == e->pop_w && ph == e->pop_h && t->pw == (int)pw && t->ph == (int)ph)
        return;
    e->pop_w = pw;
    e->pop_h = ph;
    t->pw    = 0;
    tab_fit(t);
    win_dirty(w, DIRTY_UI | DIRTY_PAGES);
}

/**
 * Follow the size of what is in the pages of buttons.
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 ext_popup_pump(f64 now) {
    f64 next = INFINITY;
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* w = app.wins.p[i];
        Tab* t = w->peek;
        Ext* e = t && t->popup[0] ? ext_find(str_c(t->popup)) : NULL;
        if (t && t->popup[0] && !e && !app.in_page) {
            peek_close(w);
            continue;
        }
        if (!e || !t->page || app.in_page)
            continue;
        const Document* d = page_document(t->page);
        if (now >= t->popup_due && d && !str_eq(page_ready_state(t->page), S("loading")) &&
            (d->version != t->popup_seen || page_incomplete(t->page))) {
            popup_measure(w, e);
            t->popup_seen = page_document(t->page)->version;
            t->popup_due  = now_ms() + LOOK_MS;
        }
        next = MIN(next, MAX(t->popup_due, now + LOOK_MS));
    }
    return next;
}

enum { PICK_RUN = 1, PICK_OPTIONS, PICK_SITE, PICK_MANAGE, PICK_ITEMS };

/**
 * Let an extension work on the site of a tab, or no longer.
 * @param e (Ext*)
 * @param host (Str)
 * @param on (bool)
 * @return (void)
 */
void ext_site_set(Ext* e, Str host, bool on) {
    for (size_t i = e->sites.n; i-- > 0;) {
        Str x           = str_c(e->sites.p[i]);
        const bool over = str_eq(x, host) ||
                          (host.n > x.n && str_ends(host, x) && host.p[host.n - x.n - 1] == '.');
        if (over && on != e->only) {
            free(e->sites.p[i]);
            vec_remove(&e->sites, i);
        }
    }
    if (on == e->only && host.n && host.n < 254)
        vec_push(&e->sites, str_dupz(host));
    ext_save(e);
    ext_changed();
}

/**
 * Show the menu of a button.
 * @param w (Win*)
 * @param i (int)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
void ext_button_menu(Win* w, int i, f32 x, f32 y) {
    ext_popup_close(w);
    Ext* e = i < EXT_BUTTONS ? ext_nth(i) : NULL;
    Tab* t = win_tab(w);
    if (!e || !t)
        return;
    char* kept      = str_dupz(is_web_url(str_c(t->url)) ? url_host_of(str_c(t->url)) : S(""));
    const Str host  = str_c(kept);
    const bool here = ext_allowed(e, str_c(t->url));
    Buf name = {0}, site = {0};
    MenuItem it[40];
    int n = 0;
    buf_puts(&name, str_cut(e->m->name, 60));
    buf_putc(&name, 0);
    buf_printf(&site, tr("Works on " STR_FMT),
               STR_ARG(host.n ? host_tail(host, 60) : tr_text(S("This Page"))));
    buf_putc(&site, 0);
    char id[33];
    memcpy(id, e->id, sizeof id);
    it[n++]        = (MenuItem){name.p, PICK_RUN, false, false};
    it[n++]        = (MenuItem){0};
    const int more = ext_menu_items(w, e, it + n, 30);
    n += more;
    if (more)
        it[n++] = (MenuItem){0};
    it[n++]       = (MenuItem){site.p, PICK_SITE, !host.n, here && host.n};
    it[n++]       = (MenuItem){"Options\xE2\x80\xA6", PICK_OPTIONS, !e->m->options.n, false};
    it[n++]       = (MenuItem){"Manage Extensions\xE2\x80\xA6", PICK_MANAGE, false, false};
    const int got = plat_menu(w, x, y, it, n);
    buf_free(&name);
    buf_free(&site);
    e = ext_find(str_c(id));
    if (!e || w->closing || !got) {
        free(kept);
        return;
    }
    if (got >= EXT_ITEM_0)
        ext_menu_run(w, got);
    else if (got == PICK_RUN)
        ext_button_run(w, e);
    else if (got == PICK_OPTIONS)
        ext_open_options(e);
    else if (got == PICK_SITE)
        ext_site_set(e, host, !here);
    else if (got == PICK_MANAGE)
        win_command(w, CMD_EXTENSIONS);
    free(kept);
}

/**
 * Press a button: that of an extension, or the one that lists those without room.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void ext_button_press(Win* w, int i) {
    Ext* e = i < EXT_BUTTONS ? ext_nth(i) : NULL;
    if (e) {
        ext_button_run(w, e);
        return;
    }
    VEC(MenuItem) v  = {0};
    VEC(char*) names = {0};
    for (int k = 0; (e = ext_nth(k)); k++)
        if (k >= EXT_BUTTONS || rect_empty(w->g.exts[k])) {
            vec_push(&names, str_dupz(str_cut(e->m->name, 60)));
            vec_push(&v, (MenuItem){names.p[names.n - 1], k + 1, false, false});
        }
    vec_push(&v, (MenuItem){0});
    vec_push(&v, (MenuItem){"Manage Extensions\xE2\x80\xA6", -1, false, false});
    const Rect r  = w->g.exts[EXT_BUTTONS];
    const int got = plat_menu(w, r.x, r.y + r.h + 2, v.p, (int)v.n);
    vec_free(&v);
    for (size_t k = 0; k < names.n; k++)
        free(names.p[k]);
    vec_free(&names);
    if (w->closing)
        return;
    if (got > 0 && ext_nth(got - 1))
        ext_button_run(w, ext_nth(got - 1));
    else if (got == -1)
        win_command(w, CMD_EXTENSIONS);
}

typedef struct Chord {
    bool ctrl, alt, shift, meta;
    char code[24];
    Str name;
} Chord;

/**
 * Read the word of a shortcut that names its key.
 * @param word (Str)
 * @param c (Chord*) gets name and code
 * @return (void)
 */
static void chord_named(Str word, Chord* c) {
    static const char* const same[] = {"Comma",    "Period", "Home",   "End",    "PageUp",
                                       "PageDown", "Space",  "Insert", "Delete", NULL};
    c->name                         = word;
    if (word.n == 1)
        snprintf(c->code, sizeof c->code, "%s%c", ch_digit(word.p[0]) ? "Digit" : "Key", word.p[0]);
    for (int i = 0; same[i]; i++)
        if (str_eq(word, str_c(same[i])))
            snprintf(c->code, sizeof c->code, "%s", same[i]);
    if (str_eq(word, S("Up")) || str_eq(word, S("Down")) || str_eq(word, S("Left")) ||
        str_eq(word, S("Right")))
        snprintf(c->code, sizeof c->code, "Arrow" STR_FMT, STR_ARG(word));
}

/**
 * Read a shortcut by the rules of this system: Ctrl is Command on macOS only.
 * @param s (Str)
 * @param c (Chord*)
 * @return (bool) false when it is none
 */
static bool chord_read(Str s, Chord* c) {
    *c = (Chord){0};
    while (s.n) {
        const ptrdiff_t plus = str_find_ch(s, '+');
        Str word             = str_trim(plus < 0 ? s : str_sub(s, 0, (size_t)plus));
        s                    = plus < 0 ? (Str){0} : str_sub(s, (size_t)plus + 1, s.n);
        if (str_eq(word, S("Ctrl")))
            *(os_brand.meta_keys ? &c->meta : &c->ctrl) = true;
        else if (str_eq(word, S("Command")) || str_eq(word, S("MacCtrl"))) {
            if (!os_brand.meta_keys)
                return false;
            *(word.p[0] == 'C' ? &c->meta : &c->ctrl) = true;
        } else if (str_eq(word, S("Alt")) || str_eq(word, S("Option")))
            c->alt = true;
        else if (str_eq(word, S("Shift")))
            c->shift = true;
        else
            chord_named(word, c);
    }
    if (!os_brand.meta_keys && c->ctrl && c->alt)
        return false;
    return c->code[0] && (c->ctrl || c->alt || c->meta);
}

/**
 * Return the shortcut of a command as menus write it, until the next call.
 * @param k (const ExtCommand*)
 * @return (Str) empty when it has none
 */
Str ext_command_keys(const ExtCommand* k) {
    static char text[48];
    Chord c;
    if (!chord_read(k->key, &c))
        return S("");
    const bool mac = os_brand.meta_keys;
    snprintf(text, sizeof text, "%s%s%s%s" STR_FMT, c.ctrl ? mac ? "⌃" : "Ctrl+" : "",
             c.alt ? mac ? "⌥" : "Alt+" : "", c.shift ? mac ? "⇧" : "Shift+" : "",
             c.meta ? "⌘" : "", STR_ARG(str_cut(c.name, 10)));
    return str_c(text);
}

/**
 * Tell an extension that one of its commands was chosen, or press its button.
 * @param w (Win*)
 * @param e (Ext*)
 * @param x (const ExtCommand*) of it
 * @return (void)
 */
static void command_fire(Win* w, Ext* e, const ExtCommand* x) {
    Tab* t = win_tab(w);
    Buf b  = {0};
    if (str_starts(x->name, S("_execute_"))) {
        ext_button_run(w, e);
        return;
    }
    ext_visit(e, t);
    buf_putc(&b, '[');
    json_quote(&b, x->name);
    buf_putc(&b, ',');
    tab_json(e, t, &b);
    buf_putc(&b, ']');
    ext_fire(e, S("commands.onCommand"), buf_str(&b));
    buf_free(&b);
}

/**
 * Give a key to the extension that has it as a shortcut.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @return (bool) false when there is none
 */
bool ext_key(Win* w, const KeyInfo* k) {
    if (k->repeat || app.in_page || app.prof.incognito || !(k->ctrl || k->alt || k->meta))
        return false;
    for (size_t i = 0; i < exts.n; i++)
        for (size_t j = 0; exts.p[i]->on && j < exts.p[i]->m->commands.n; j++) {
            Ext* e              = exts.p[i];
            const ExtCommand* x = &e->m->commands.p[j];
            Tab* t              = win_tab(w);
            Chord c;
            if (!ext_knows(t) || !chord_read(x->key, &c) || c.ctrl != k->ctrl || c.alt != k->alt ||
                c.shift != k->shift || c.meta != k->meta || !str_eq(str_c(c.code), k->code) ||
                !ext_allowed(e, str_c(t->url)))
                continue;
            command_fire(w, e, x);
            return true;
        }
    return false;
}

/**
 * Find a command of the extensions that work with the page in front.
 * @param w (Win*)
 * @param i (int) counted over all of them
 * @param of (Ext**)
 * @return (const ExtCommand*) NULL after the last
 */
static const ExtCommand* command_nth(Win* w, int i, Ext** of) {
    const Tab* t = win_tab(w);
    if (app.prof.incognito || !t || !ext_knows(t))
        return NULL;
    for (size_t k = 0; k < exts.n; k++) {
        *of = exts.p[k];
        if (!(*of)->on || !ext_allowed(*of, str_c(t->url)))
            continue;
        if ((size_t)i < (*of)->m->commands.n)
            return &(*of)->m->commands.p[i];
        i -= (int)(*of)->m->commands.n;
    }
    return NULL;
}

/**
 * Describe a command of an extension for the command bar.
 * @param w (Win*)
 * @param i (int)
 * @param title (Str*) what it does, or the name of the extension for its button
 * @param by (Str*) the name of the extension
 * @param keys (Str*) or NULL
 * @return (bool) false after the last
 */
bool ext_command_at(Win* w, int i, Str* title, Str* by, Str* keys) {
    Ext* e;
    const ExtCommand* x = command_nth(w, i, &e);
    if (!x)
        return false;
    const bool button = str_starts(x->name, S("_execute_"));
    *by               = e->m->name;
    *title            = x->about.n ? x->about : button ? e->m->name : x->name;
    if (keys)
        *keys = ext_command_keys(x);
    return true;
}

/**
 * Run a command of an extension as its shortcut does.
 * @param w (Win*)
 * @param i (int) as for ext_command_at
 * @return (void)
 */
void ext_command_run(Win* w, int i) {
    Ext* e;
    const ExtCommand* x = app.in_page ? NULL : command_nth(w, i, &e);
    if (x)
        command_fire(w, e, x);
}

/**
 * Write the address of the page that asks about a package, for the address of its file.
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool) false when it is no package
 */
bool ext_package_url(Str url, Buf* out) {
    Buf path = {0};
    if (!str_starts(url, S("file:///")) || !str_ends(url, S(".crx")))
        return false;
    url_percent_decode(str_sub(url, 7, url.n), &path);
    buf_puts(out, S("about:extensions?file="));
    url_percent_encode(buf_str(&path), "component", out);
    buf_free(&path);
    return true;
}

/**
 * Open a downloaded file if it is a package, in an ordinary window.
 * @param w (Win*)
 * @param path (const char*)
 * @return (bool) false when it is none
 */
bool ext_open_package(Win* w, const char* path) {
    Buf file = {0}, url = {0};
    buf_puts(&file, S("file://"));
    url_percent_encode(str_c(path), "path", &file);
    const bool is = ext_package_url(buf_str(&file), &url);
    if (is) {
        KEEP_APP;
        if (app.prof.incognito) {
            app_enter(app_home());
            w = app.wins.n ? app_front() : win_new(NULL, false);
            plat_window_raise(w);
        }
        win_open(w, buf_str(&url), true, w->tabs.n ? w->active + 1 : -1);
    }
    buf_free(&file);
    buf_free(&url);
    return is;
}

/**
 * Show the buttons anew: an extension was added, removed, switched or looks different.
 * @return (void)
 */
void ext_changed(void) {
    for (size_t i = 0; i < app.wins.n; i++)
        win_dirty(app.wins.p[i], DIRTY_UI);
}
