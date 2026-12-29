#include "dev.h"
#include "os.h"
#include "kit.h"
#include "motion.h"
#include "palette.h"
#include "agents.h"
#include "pick.h"
#include "live.h"
#include "picture.h"
#include "keep_ui.h"
#include "marks.h"
#include "searches.h"
#include "passkey_ask.h"
#include "shelf.h"
#include "mirror.h"
#include <stdio.h>
#define BAR_H 40.f
#define MARKS_H 30.f
#define TAB_H 30.f
#define TAB_Y 5.f
#define TAB_MAX 230.f
#define TAB_MIN 36.f
#define TAB_PIN 38.f
#define TIP_GAP "    "
#define PRESSED .1f
#define SH 28.f
const TextStyle T_TAB = {12.5f, 400, false}, T_TAB_ON = {12.5f, 500, false},
                T_SMALL = {11.5f, 400, false}, T_BODY = {13, 400, false}, T_BOLD = {13, 600, false};

/**
 * Tell whether the bookmarks bar is on: there is room for one only when tabs are along the top.
 * @param w (const Win*)
 * @return (bool)
 */
static bool marks_on(const Win* w) {
    return app.prof.set.bookmarks_bar && !app.prof.set.sidebar && !w->quick && app.prof.marks.n > 0;
}

/**
 * Return the colors of a window, with the tint of its space or those of private windows; a swipe
 * goes over into the next space.
 * @param w (Win*)
 * @return (Theme)
 */
Theme chrome_theme(Win* w) {
    Theme t = (app.prof.incognito ? private_palette : ui_palette)(w->dark, w->key, app.accent);
    int to;
    f32 way    = swipe_share(w, &to);
    Theme next = t;
    space_tone(&t, w->space, w->h);
    if (to >= 0) {
        space_tone(&next, to, w->h);
        t.bg  = color_over(t.bg, col_a(next.bg, way));
        t.low = color_over(t.low, col_a(next.low, way));
    }
    theme_fit(&t, t.bg, true);
    if (theme_blends(&t))
        theme_fit(&t, t.low, true);
    return t;
}

/**
 * Return the style of the text in the focused field.
 * @param w (Win*)
 * @return (TextStyle)
 */
TextStyle chrome_field_style(Win* w) {
    return w->focus == FOCUS_INSPECT                          ? (TextStyle){12, 400, true}
           : w->focus == FOCUS_FOLDER                         ? T_TAB_ON
           : w->focus == FOCUS_ADDR && !rect_empty(w->g.card) ? (TextStyle){17, 400, false}
                                                              : ADDR_STYLE;
}

/**
 * Tell whether the active page can be bookmarked and the address is not being edited.
 * @param w (Win*)
 * @return (bool)
 */
bool star_shown(Win* w) {
    bool ck;
    Tab* t = bar_tab(w);
    return t && win_command_enabled(w, CMD_BOOKMARK, &ck) &&
           !(w->focus == FOCUS_ADDR && t->addr_dirty && w->bar == BAR_EDIT);
}

/**
 * Tell whether the active page is one that ads and trackers can be blocked on.
 * @param w (Win*)
 * @return (bool)
 */
bool shield_shown(Win* w) {
    Tab* t = bar_tab(w);
    return t && app.prof.set.block && str_starts(tab_url(t), S("http")) &&
           !(w->focus == FOCUS_ADDR && t->addr_dirty && w->bar == BAR_EDIT);
}

/**
 * Tell whether the active page has an article for the reader, or is shown in it.
 * @param w (Win*)
 * @return (bool)
 */
bool reader_shown(Win* w) {
    Tab* t = bar_tab(w);
    return t && (t->reader || t->article) &&
           !(w->focus == FOCUS_ADDR && t->addr_dirty && w->bar == BAR_EDIT);
}

/**
 * Return the room that pinned tabs take in the tab strip.
 * @param w (const Win*)
 * @return (f32)
 */
static f32 pins_w(const Win* w) {
    f32 sum = 0;
    for (size_t i = 0; i < w->tabs.n; i++)
        if (w->tabs.p[i]->pinned && tab_shown(w, w->tabs.p[i]) && !tab_folded(w->tabs.p[i]))
            sum += TAB_PIN + TAB_GAP + panes_icons_w(w->tabs.p[i]);
    return sum;
}

/**
 * Lay out the tab strip: pinned tabs, then the others, scrolled so that the active one shows.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
static void layout_tabs(Win* w, Geom* g) {
    int n     = tabs_count(w, false);
    g->tabs_x = w->fullscreen || app.own_frame ? 10 : 86;

    f32 room = MAX(TAB_MIN, w->w - g->tabs_x - 34 - 40 - caption_width(w)), x = 0;
    f32 left = MAX(TAB_MIN, room - pins_w(w));
    g->tab_w = n ? CLAMP((left + TAB_GAP) / (f32)n - TAB_GAP, TAB_MIN, TAB_MAX) : TAB_MAX;
    for (size_t i = 0; i < w->tabs.n; i++) {
        Tab* t = w->tabs.p[i];
        t->tw  = !tab_shown(w, t) || tab_folded(t) ? 0
                 : t->pinned                       ? TAB_PIN + panes_icons_w(t)
                                                   : g->tab_w;
        t->tx  = x;
        t->ty  = TAB_Y;
        x += t->tw > 0 ? t->tw + TAB_GAP : 0;
    }
    Tab* a = w->tabs.n ? w->tabs.p[access_row(w).i] : NULL;
    if (a) {
        if (a->tx - FADE < w->tab_scroll)
            w->tab_scroll = a->tx - FADE;
        if (a->tx + a->tw + FADE - w->tab_scroll > room)
            w->tab_scroll = a->tx + a->tw + FADE - room;
    }
    w->tab_scroll = CLAMP(w->tab_scroll, 0, MAX(0, x - TAB_GAP - room));
    for (size_t i = 0; i < w->tabs.n; i++)
        w->tabs.p[i]->tx += g->tabs_x - w->tab_scroll;
    g->tabs_end = MIN(g->tabs_x + x, g->tabs_x + room + TAB_GAP);
    g->new_tab  = (Rect){g->tabs_end + 1, TAB_Y + 1, 28, 28};
}

/**
 * Lay out the bar with the buttons and the address field.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
static void layout_bar(Win* w, Geom* g) {
    f32 y = g->bar_y + 4, x = 10, right = w->w - 10;
    bool ck, forward = !w->quick || win_command_enabled(w, CMD_FORWARD, &ck);
    if (w->quick)
        quick_layout(w, g, &x, &right);
    g->back      = (Rect){x, y, 32, 30};
    g->forward   = forward ? (Rect){x + 34, y, 32, 30} : (Rect){0};
    g->reload    = (Rect){x + (forward ? 68 : 34), y, 32, 30};
    g->downloads = (Rect){0};
    x            = g->reload.x + 40;
    if (app.own_frame) {
        g->menu = (Rect){right - 32, y, 32, 30};
        right -= 40;
    }
    if (app.prof.dls.n && (!w->quick || quick_loads(w))) {
        g->downloads = (Rect){right - 32, y, 32, 30};
        right -= 40;
    }
    right       = private_chip(g, right, y);
    right       = ext_bar_layout(w, g, right, y);
    g->addr     = (Rect){x, y, MAX(80, right - x), 30};
    g->security = (Rect){g->addr.x + 4, y + 3, 26, 24};
    f32 end     = g->addr.x + g->addr.w - 4;
    f32 sw      = shield_shown(w) ? shield_width(w) : 0;
    g->shield   = sw > 0 ? (Rect){end - sw, y + 3, sw, 24} : (Rect){0};
    end -= sw;
    g->star = star_shown(w) ? (Rect){end - 26, y + 3, 26, 24} : (Rect){0};
    end -= rect_empty(g->star) ? 0 : 26;
    g->reader = reader_shown(w) ? (Rect){end - 26, y + 3, 26, 24} : (Rect){0};
    end -= rect_empty(g->reader) ? 0 : 26;
    end -= permit_icon_layout(w, g, end, y + 3);
    f32 tx       = g->addr.x + 32;
    g->addr_text = (Rect){tx, y, MAX(10, end - tx - 2), 30};
    bar_search_place(w, g);
}

/**
 * Lay out as many bookmarks as fit in their bar, and the button for the rest.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
static void layout_marks(Win* w, Geom* g) {
    g->marks.n     = 0;
    g->marks_shown = 0;
    g->marks_more  = (Rect){0};
    if (!marks_on(w))
        return;
    f32 x = 10;
    int i = 0, n = (int)app.prof.marks.n;
    while (i < n) {
        Str title = str_sub(str_c(app.prof.marks.p[i].title), 0, 80);
        f32 bw    = MIN(170, 28 + ui_text_w(title, T_SMALL) + 9);
        int next  = marks_end(&app.prof, i);
        if (keep_hides(str_c(app.prof.marks.p[i].url))) {
            vec_push(&g->marks, (Rect){0});
            i = next;
            continue;
        }
        if (x + bw > w->w - (next < n ? 44 : 10))
            break;
        vec_push(&g->marks, (Rect){x, g->marks_y, bw, 25});
        x += bw + 2;
        i = next;
    }
    g->marks_shown = (int)g->marks.n;
    if (i < n)
        g->marks_more = (Rect){w->w - 38, g->marks_y, 28, 25};
}

/**
 * Place the suggestions, the find bar and the list of downloads.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
static void layout_panels(Win* w, Geom* g) {
    g->find = g->find_text = g->find_prev = g->find_next = g->find_close = (Rect){0};
    g->dlp = g->dl_all = (Rect){0};
    if (rect_empty(g->card) && w->omni.open && w->focus == FOCUS_ADDR)
        g->sug = (Rect){g->addr.x, g->addr.y + g->addr.h + 5, g->addr.w,
                        (f32)w->omni.n * g->sug_row + 10};
    if (w->find_open) {
        f32 fw        = MIN(360, g->page.w - 20);
        Rect f        = {g->page.x + g->page.w - fw - 16, g->page.y + 8, fw, 40};
        g->find       = f;
        g->find_close = (Rect){f.x + f.w - 34, f.y + 6, 28, 28};
        g->find_next  = (Rect){f.x + f.w - 64, f.y + 6, 28, 28};
        g->find_prev  = (Rect){f.x + f.w - 94, f.y + 6, 28, 28};
        g->find_text  = (Rect){f.x + 34, f.y + 5, f.w - 34 - 100, 30};
    }
    if (w->dl_open && app.prof.dls.n) {
        f32 pw = MIN(340, w->w - 20), ph;
        dl_rows(w, &ph);
        const f32 y = w->bare.on ? g->chrome_h + 10 : g->bar_y + 38;
        g->dlp =
            win_side(w) ? (Rect){8, w->h - 40 - ph, pw, ph} : (Rect){w->w - 10 - pw, y, pw, ph};
        g->dl_all = (Rect){g->dlp.x + g->dlp.w - 78, g->dlp.y + 9, 68, 24};
    }
}

/**
 * Return the tab whose status shows: the one the pointer is on, or the one with the input.
 * @param w (Win*)
 * @return (Tab*) NULL without tabs
 */
static Tab* noted(Win* w) {
    Tab* over = w->hover.kind == H_PAGE2 && !w->peek ? split_tab(win_base(w), w->hover.i) : NULL;
    return over ? over : win_tab(w);
}

/**
 * Lay out the small texts at the edge of the page and below the mouse: status and tip.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
static void layout_notes(Win* w, Geom* g) {
    Tab* t    = noted(w);
    f32 W     = w->w;
    Str st    = t && t->status ? str_c(t->status) : S("");
    g->status = g->tip = (Rect){0};
    if (st.n && !app.touch) {
        f32 sw     = MIN(ui_text_w(str_sub(st, 0, 600), T_SMALL) + 20, W * .7f);
        Rect p     = mirror_rect(w, chrome_layer_rect(w, win_layer(t)));
        sw         = MIN(sw, p.w - 16);
        bool dodge = w->my > p.y + p.h - 34 && w->mx > p.x && w->mx < p.x + sw + 12;
        g->status  = (Rect){dodge ? p.x + p.w - sw - 8 : p.x + 8, p.y + p.h - 32, sw, 24};
    }
    Buf b           = {0};
    g->tip          = pagetip_rect(w);
    const char* tip = (w->tip_on && !w->sw.preview) || w->panes.out ? chrome_tip(w, &b) : NULL;
    if (tip) {
        f32 bw    = MIN(ui_text_w(str_c(tip), T_SMALL) + 18, 360);
        g->tip    = (Rect){CLAMP(w->mx - bw / 2, 6, MAX(6, W - bw - 6)), MIN(w->my + 20, w->h - 30),
                           bw, 24};
        u8 kind   = w->hover.kind;
        Rect row  = chrome_rect(w, w->hover);
        bool tile = kind == H_TAB && w->tabs.p[w->hover.i]->fav;
        if (win_side(w) &&
            (kind == H_FOLDER || kind == H_FOLDER_ADD || kind == H_TAB || kind == H_TAB_CLOSE) &&
            !rect_empty(row) && !tile) {
            g->tip.x = MIN(g->side.x + g->side.w + 4, MAX(6, W - bw - 6));
            g->tip.y = row.y + (row.h - 24) / 2;
        }
    }
    buf_free(&b);
}

/**
 * Compute the geometry of everything in the window.
 * @param w (Win*)
 * @return (void)
 */
void chrome_layout(Win* w) {
    Geom* g      = &w->g;
    bool side    = win_side(w);
    size_t cap   = g->marks.cap;
    Rect* marks  = g->marks.p;
    *g           = (Geom){.strip_h = STRIP_H, .bar_y = STRIP_H, .marks_y = STRIP_H + BAR_H};
    g->marks.p   = marks;
    g->marks.cap = cap;
    if (side) {
        side_layout(w, g);
        f32 x   = side_docked(w) ? g->side.w : PAGE_GAP;
        f32 top = MAX(private_top(w), caption_width(w) > 0 ? CAPTION_H : 0);
        g->area = (Rect){x, top, MAX(0, w->w - x - PAGE_GAP), MAX(0, w->h - top - PAGE_GAP)};
        if (win_phone(w))
            phone_layout(w, g);
    } else {
        g->bar_y -= w->quick ? STRIP_H : 0;
        g->chrome_h = w->quick ? BAR_H : g->marks_y + (marks_on(w) ? MARKS_H : 0);
        g->area     = (Rect){0, g->chrome_h, w->w, MAX(0, w->h - g->chrome_h)};
        if (!w->quick)
            layout_tabs(w, g);
        layout_bar(w, g);
        layout_marks(w, g);
    }
    fullpage_layout(w, g);
    inspect_layout(w, g);
    inspect_fit(w, g);
    caption_layout(w, g);
    overlay_layout(w, g);
    layout_panels(w, g);
    site_layout(w, g);
    boost_layout(w, g);
    login_layout(w);
    passkey_layout(w);
    picture_layout(w);
    permit_layout(w, g);
    agents_layout(w, g);
    kept_layout(w, g);
    layout_notes(w, g);
    switch_layout(w);
}

/**
 * Append the name of a control of a card, of the player or of an extension; nothing for others.
 * @param w (Win*)
 * @param h (HitId)
 * @param b (Buf*)
 * @return (void)
 */
static void name_card(Win* w, HitId h, Buf* b) {
    if (h.kind == H_INSPECT)
        inspect_name(w, h.i, b);
    else if (h.kind == H_BOOST_ACT)
        boost_name(w, h.i, b);
    else if (h.kind == H_EXT)
        ext_button_name(w, h.i, b);
    else if (h.kind == H_LOGIN)
        login_name(w, h.i, b);
    else if (h.kind == H_PLAYER)
        player_name(w, h.i, b);
    else if (h.kind == H_PASSKEY)
        passkey_name(w, h.i, b);
    else if (h.kind == H_PICTURE)
        picture_name(h.i, b);
    else if (h.kind == H_SITE)
        site_name(w, h.i, b);
    else if (h.kind == H_PERMIT)
        permit_name(w, h.i, b);
    else if (h.kind == H_KEPT)
        kept_name(w, h.i, b);
    else if (h.kind == H_PERMIT_ICON)
        permit_icon_name(w, b);
    else if (h.kind == H_AGENT)
        agents_name(h.i, b);
    else if (h.kind == H_PHONE)
        phone_name(w, h.i, b);
}

/**
 * Append what assistive technology calls the parts of the sidebar, a preview and a message.
 * @param w (Win*)
 * @param h (HitId)
 * @param b (Buf*)
 * @return (void)
 */
static void name_more(Win* w, HitId h, Buf* b) {
    const struct {
        u8 kind;
        const char* name;
    } names[] = {{H_SPACE_ADD, "New folder or space"},
                 {H_TIDY, "Close duplicate, empty and long unused tabs"},
                 {H_PEEK_OPEN, "Open as tab"},
                 {H_PEEK_SPLIT, "Open beside this page"},
                 {H_PEEK_CLOSE, "Close preview"},
                 {H_TOAST_ACT, toast_act(w)},
                 {H_KEEP_MENU, "Open in another space"},
                 {H_FULL_LEAVE, "Leave Full Page View"}};

    Tab* t = bar_tab(w);
    if (h.kind == H_SPACE)
        buf_puts(b, space_name(h.i));
    else if (h.kind == H_KEEP)
        quick_label(w, b);
    else if (h.kind == H_SWITCH)
        switch_name(w, h.i, b);
    else if (h.kind == H_FOLDER)
        folder_label(w, h.i, b);
    else if (h.kind == H_FOLDER_ADD && (size_t)h.i < w->folders.list.n)
        buf_printf(b, tr("New folder inside %s"), w->folders.list.p[h.i]->name);
    else if (h.kind == H_SIDE_TOGGLE)
        buf_puts(b, side_docked(w) ? tr_text(S("Hide sidebar")) : tr_text(S("Keep sidebar open")));
    else if (h.kind == H_PAGE2 && split_tab(win_base(w), h.i))
        buf_puts(b, tab_label(split_tab(win_base(w), h.i)));
    else if (h.kind == H_PANE)
        panes_name(w, h.i, b);
    else if (h.kind == H_PILL) {
        buf_puts(b, tr_text(S("Address and search")));
        if (!pages_is_new_tab(tab_url(t))) {
            buf_puts(b, S(", "));
            buf_puts(b, str_sub(tab_url(t), 0, 160));
        }
    } else if (h.kind == H_READER)
        buf_puts(b, t->reader ? tr_text(S("Hide reader")) : tr_text(S("Show reader")));
    else if (h.kind == H_SHIELD) {
        if (!block_on(tab_url(t)))
            buf_puts(b, tr_text(S("Ads and trackers are allowed here")));
        else if (t->blocked)
            buf_printf(
                b, trn((u64)t->blocked, "%d ad or tracker blocked", "%d ads and trackers blocked"),
                t->blocked);
        else
            buf_puts(b, tr_text(S("Nothing to block here so far")));
    }
    name_card(w, h, b);
    if (h.kind == H_MENU)
        buf_puts(b, tr_text(S("Menu")));
    if (h.kind == H_CAPTION)
        caption_name(w, h.i, b);
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        if (names[i].kind == h.kind)
            buf_puts(b, tr_text(str_c(names[i].name)));
}

/**
 * Append the title of a tab, and whether it is asleep.
 * @param w (Win*)
 * @param i (int)
 * @param b (Buf*)
 * @return (void)
 */
static void name_of_tab(Win* w, int i, Buf* b) {
    if ((size_t)i >= w->tabs.n)
        return;
    buf_puts(b, str_cut(tab_label(w->tabs.p[i]), 160));
    if (!tab_awake(w->tabs.p[i]) && !tab_off(w->tabs.p[i]))
        buf_puts(b, tr_text(S(", asleep")));
    fav_note(w->tabs.p[i], b);
    until_say(w->tabs.p[i]->till, b);
    live_tab_label(w->tabs.p[i], b);
}

/**
 * Append the name of a control, which tooltips and VoiceOver share; nothing without one.
 * @param w (Win*)
 * @param h (HitId)
 * @param b (Buf*)
 * @return (void)
 */
void chrome_name(Win* w, HitId h, Buf* b) {
    int i = h.i;
    switch (h.kind) {
    case H_TAB:
        name_of_tab(w, i, b);
        break;
    case H_TAB_CLOSE:
        buf_puts(b, (size_t)i < w->tabs.n && live_unopened(w->tabs.p[i])
                        ? tr_text(S("Dismiss entry"))
                        : tr_text(S("Close tab")));
        break;
    case H_NEW_TAB:
        buf_puts(b, tr_text(S("New tab")));
        break;
    case H_BACK:
        buf_puts(b, tr_text(S("Back")));
        break;
    case H_FORWARD:
        buf_puts(b, tr_text(S("Forward")));
        break;
    case H_RELOAD:
        buf_puts(b, bar_tab(w)->loading ? tr_text(S("Stop loading")) : tr_text(S("Reload")));
        break;
    case H_STAR:
        buf_puts(b, profile_mark_find(&app.prof, str_c(bar_tab(w)->url)) >= 0
                        ? tr_text(S("Edit This Bookmark"))
                        : tr_text(S("Keep This Page")));
        if (keep_of_site(str_c(bar_tab(w)->url)) > 0) {
            const int n = keep_of_site(str_c(bar_tab(w)->url));
            buf_printf(
                b,
                trn((u64)n, " (%d page of this site is kept)", " (%d pages of this site are kept)"),
                n);
        }
        break;
    case H_SECURITY:
        buf_puts(b, site_headline(bar_tab(w)));
        break;
    case H_DOWNLOADS:
        buf_puts(b, tr_text(S("Downloads")));
        break;
    case H_MARK:
        i = marks_top(&app.prof, i);
        if (i >= 0)
            buf_puts(b, str_sub(str_c(app.prof.marks.p[i].url), 0, 160));
        break;
    case H_MARK_MORE:
        buf_puts(b, tr_text(S("More bookmarks")));
        break;
    case H_FIND_PREV:
        buf_puts(b, tr_text(S("Previous match")));
        break;
    case H_FIND_NEXT:
        buf_puts(b, tr_text(S("Next match")));
        break;
    case H_FIND_CLOSE:
        buf_puts(b, tr_text(S("Close find bar")));
        break;
    default:
        name_more(w, h, b);
        break;
    }
}

/**
 * Return the rect of a part of the sidebar, the find bar, a preview or a message.
 * @param g (const Geom*)
 * @param h (HitId)
 * @return (Rect) empty when it is not shown
 */
static Rect rect_more(const Geom* g, HitId h) {
    static const struct {
        u8 kind;
        size_t off;
    } rects[] = {{H_SHIELD, offsetof(Geom, shield)},
                 {H_SIDE_TOGGLE, offsetof(Geom, toggle)},
                 {H_PILL, offsetof(Geom, pill)},
                 {H_SPACE_ADD, offsetof(Geom, space_add)},
                 {H_TIDY, offsetof(Geom, tidy)},
                 {H_PEEK_OPEN, offsetof(Geom, peek_open)},
                 {H_PEEK_SPLIT, offsetof(Geom, peek_split)},
                 {H_PEEK_CLOSE, offsetof(Geom, peek_close)},
                 {H_TOAST_ACT, offsetof(Geom, toast_act)},
                 {H_TOAST, offsetof(Geom, toast)},
                 {H_DL_ALL, offsetof(Geom, dl_all)},
                 {H_FIND_FIELD, offsetof(Geom, find_text)},
                 {H_FIND_PREV, offsetof(Geom, find_prev)},
                 {H_FIND_NEXT, offsetof(Geom, find_next)},
                 {H_FIND_CLOSE, offsetof(Geom, find_close)},
                 {H_READER, offsetof(Geom, reader)},
                 {H_PERMIT_ICON, offsetof(Geom, permit_icon)},
                 {H_MENU, offsetof(Geom, menu)},
                 {H_KEEP, offsetof(Geom, keep)},
                 {H_KEEP_MENU, offsetof(Geom, keep_menu)},
                 {H_FULL_LEAVE, offsetof(Geom, strip_leave)}};

    if (h.kind == H_PAGE2)
        return h.i < g->panes.npanes    ? g->pane_page[h.i]
               : g->panes.npanes || h.i ? (Rect){0}
                                        : g->rest[0];
    if (h.kind == H_PANE)
        return panes_rect(g, h.i);
    if (h.kind == H_PHONE)
        return g->on[h.i];
    if (h.kind == H_SPLIT_BAR)
        return panes_divider(g, h.i);
    if (h.kind == H_CAPTION)
        return g->caption[h.i];
    if (h.kind == H_SPACE && h.i < g->ndots)
        return g->dots[h.i];
    if (h.kind == H_SITE)
        return h.i ? g->site_item[h.i] : g->site;
    if (h.kind == H_PERMIT)
        return h.i ? g->permit_item[h.i] : g->permit;
    if (h.kind == H_AGENT)
        return g->agent[h.i];
    if (h.kind == H_PLAYER && h.i < PL__N)
        return app.prof.set.sidebar ? g->player[h.i] : (Rect){0};
    if (h.kind == H_BOOST_ACT && h.i < BC__N)
        return g->boost_ctl[h.i];
    if (h.kind == H_EXT)
        return g->exts[h.i];
    for (size_t i = 0; i < ARRAY_LEN(rects); i++)
        if (rects[i].kind == h.kind)
            return *(const Rect*)((const char*)g + rects[i].off);
    return (Rect){0};
}

/**
 * Return the rect of a tab, down the side or along the top, or that of a folder or its field.
 * @param w (Win*)
 * @param h (HitId)
 * @return (Rect) empty when it is not shown
 */
static Rect row_or_tab(Win* w, HitId h) {
    size_t i = (size_t)h.i;
    if (win_side(w))
        return side_rect(w, h);
    return h.kind == H_TAB && i < w->tabs.n && w->tabs.p[i]->tw > 0
               ? (Rect){w->tabs.p[i]->vx, TAB_Y, w->tabs.p[i]->vw, TAB_H}
               : (Rect){0};
}

/**
 * Return the rectangle of a control of a card that a file of its own lays out, or of another one.
 * @param w (Win*)
 * @param h (HitId)
 * @return (Rect) empty when it is not shown
 */
static Rect card_rect(Win* w, HitId h) {
    if (h.kind == H_SWITCH)
        return switch_rect(w, h.i);
    if (h.kind == H_INSPECT)
        return inspect_rect(w, h.i);
    if (h.kind == H_PASSKEY)
        return passkey_rect(w, h.i);
    if (h.kind == H_KEPT)
        return kept_rect(w, h.i);
    return h.kind == H_LOGIN     ? login_rect(w, h.i)
           : h.kind == H_PICTURE ? picture_rect(w, h.i)
                                 : rect_more(&w->g, h);
}

/**
 * Return the rectangle of a control in window points, empty when it is not shown.
 * @param w (Win*)
 * @param h (HitId)
 * @return (Rect)
 */
Rect chrome_rect(Win* w, HitId h) {
    Geom* g  = &w->g;
    size_t i = (size_t)h.i;
    switch (h.kind) {
    case H_TAB:
    case H_FOLDER:
    case H_FOLDER_NAME:
        return row_or_tab(w, h);
    case H_FOLDER_ADD:
        return folder_add_rect(w, h.i);
    case H_NEW_TAB:
        return g->new_tab;
    case H_BACK:
        return g->back;
    case H_FORWARD:
        return g->forward;
    case H_RELOAD:
        return g->reload;
    case H_ADDR:
        return g->addr;
    case H_SECURITY:
        return g->security;
    case H_STAR:
        return g->star;
    case H_DOWNLOADS:
        return g->downloads;
    case H_MARK:
        return i < g->marks.n ? g->marks.p[i] : (Rect){0};
    case H_MARK_MORE:
        return g->marks_more;
    case H_PAGE:
        return g->page;
    case H_SUG:
        if (palette_on(w))
            return palette_rect(w, h.i);
        return rect_empty(g->sug) || h.i >= w->omni.n
                   ? (Rect){0}
                   : (Rect){g->sug.x + 5, g->sug.y + 5 + (f32)h.i * g->sug_row, g->sug.w - 10,
                            g->sug_row};
    case H_SIDE_EDGE:
        return access_rect(w, h);
    default:
        return dl_part(h.kind) ? dl_rect(w, h) : card_rect(w, h);
    }
}

/**
 * Return the shortcut of a button as menus write it.
 * @param kind (u8)
 * @return (const char*) empty when it has none
 */
static const char* hit_keys(u8 kind) {
    static const struct {
        u8 kind;
        int cmd;
    } cmds[] = {
        {H_NEW_TAB, CMD_NEW_TAB},     {H_BACK, CMD_BACK},           {H_FORWARD, CMD_FORWARD},
        {H_RELOAD, CMD_RELOAD},       {H_STAR, CMD_BOOKMARK},       {H_SIDE_TOGGLE, CMD_SIDEBAR},
        {H_TIDY, CMD_TIDY},           {H_PEEK_OPEN, CMD_PEEK_OPEN}, {H_PILL, CMD_LOCATION},
        {H_DOWNLOADS, CMD_DOWNLOADS}, {H_READER, CMD_READER},       {H_KEEP, CMD_QUICK_KEEP},
        {H_FULL_LEAVE, CMD_FULL_PAGE}};

    for (size_t i = 0; i < ARRAY_LEN(cmds); i++)
        if (cmds[i].kind == kind)
            return command_keys(cmds[i].cmd);
    return "";
}

/**
 * Append the shortcut of what the pointer is on, if it has one now, as menus write it.
 * @param w (Win*)
 * @param b (Buf*)
 * @return (void)
 */
static void tip_keys(Win* w, Buf* b) {
    HitId h       = w->hover;
    bool find     = h.kind == H_FIND_NEXT || h.kind == H_FIND_PREV;
    const char* k = find ? command_keys(h.kind == H_FIND_NEXT ? CMD_FIND_NEXT : CMD_FIND_PREV)
                    : h.kind == H_FIND_CLOSE || h.kind == H_PEEK_CLOSE ? "esc"
                    : h.kind == H_RELOAD && bar_tab(w)->loading        ? command_keys(CMD_STOP)
                    : h.kind == H_TAB_CLOSE && h.i == w->active        ? command_keys(CMD_CLOSE_TAB)
                                                                       : hit_keys(h.kind);
    if (*k)
        buf_printf(b, TIP_GAP "%s", k);
    int n = favs_count(w, true) + tabs_count(w, true) + tabs_count(w, false);
    if (h.kind == H_TAB && n > 1)
        for (int i = 0; i < MIN(n, 9); i++)
            if (tabs_nth(w, i == 8 ? n - 1 : i) == h.i) {
                if (*command_keys(CMD_TAB_1 + i))
                    buf_printf(b, TIP_GAP "%s", command_keys(CMD_TAB_1 + i));
                break;
            }
}

/**
 * Tell whether tab i shows its whole title while the pointer is on it.
 * @param w (Win*)
 * @param i (int)
 * @param title (Str)
 * @return (bool)
 */
static bool tab_title_fits(Win* w, int i, Str title) {
    const f32 around = 34 + 26;
    return !w->tabs.p[i]->fav && ui_text_w(title, T_TAB_ON) <= w->tabs.p[i]->tw - around;
}

/**
 * Return the tooltip of what the pointer is on, or NULL; b holds the text.
 * @param w (Win*)
 * @param b (Buf*)
 * @return (const char*)
 */
const char* chrome_tip(Win* w, Buf* b) {
    if (w->panes.out)
        return "Make this page a tab of its own";
    if (tab_under(w, w->hover) || w->hover.kind == H_PAGE2 || w->hover.kind == H_LOGIN ||
        w->hover.kind == H_PASSKEY || w->hover.kind == H_PERMIT || w->hover.kind == H_AGENT ||
        w->hover.kind == H_KEPT || (w->hover.kind == H_SITE && w->hover.i != SITE_COPY) ||
        (win_side(w) && w->hover.kind == H_NEW_TAB))
        return NULL;
    chrome_name(w, w->hover, b);
    if (!b->n)
        return NULL;
    size_t n = b->n;
    tip_keys(w, b);
    if (w->hover.kind == H_TAB && b->n == n && tab_title_fits(w, w->hover.i, buf_str(b)))
        return NULL;
    buf_putc(b, 0);
    return b->p;
}

/**
 * Return where tab i is drawn now.
 * @param w (Win*)
 * @param i (int)
 * @return (Rect)
 */
static Rect tab_rect(Win* w, int i) {
    Tab* t = w->tabs.p[i];
    return (Rect){t->vx, TAB_Y, t->vw, TAB_H};
}

/**
 * Return the close button of tab i, empty on a narrow tab that is not active and hovered.
 * @param w (Win*)
 * @param i (int)
 * @return (Rect)
 */
static Rect tab_close_rect(Win* w, int i) {
    Rect r = tab_rect(w, i);
    if (w->tabs.p[i]->pinned)
        return (Rect){0};
    if (r.w < 66 && !(i == w->active && r.w >= 34 &&
                      (w->hover.kind == H_TAB || w->hover.kind == H_TAB_CLOSE) && w->hover.i == i))
        return (Rect){0};
    if (r.w < 66)
        return (Rect){r.x + (r.w - 20) / 2, r.y + 5, 20, 20};
    return (Rect){r.x + r.w - 25, r.y + 5, 20, 20};
}

/**
 * Return what is at a point of the tab strip; the gaps belong to the tabs, as easy targets.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId)
 */
static HitId hit_strip(Win* w, f32 x, f32 y) {
    Geom* g = &w->g;
    if (in(g->new_tab, x, y))
        return (HitId){H_NEW_TAB, 0};
    if (x >= g->tabs_x - 2 && x < g->tabs_end)
        for (int i = 0; i < (int)w->tabs.n; i++) {
            Rect r = tab_rect(w, i);
            r.y    = 3;
            r.h    = g->strip_h - 3;
            r.x -= TAB_GAP / 2;
            r.w += TAB_GAP;
            if (w->tabs.p[i]->tw > 0 && in(r, x, y))
                return (HitId){in(tab_close_rect(w, i), x, y) ? H_TAB_CLOSE : H_TAB, i};
        }
    return (HitId){H_TITLEBAR, 0};
}

/**
 * Return what is at a point of the find bar.
 * @param g (const Geom*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId)
 */
static HitId hit_find(const Geom* g, f32 x, f32 y) {
    if (in(g->find_prev, x, y))
        return (HitId){H_FIND_PREV, 0};
    if (in(g->find_next, x, y))
        return (HitId){H_FIND_NEXT, 0};
    if (in(g->find_close, x, y))
        return (HitId){H_FIND_CLOSE, 0};
    return (HitId){x < g->find_prev.x - 60 ? H_FIND_FIELD : H_FIND, 0};
}

/**
 * Return what is at a point of the page area.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId)
 */
static HitId hit_pages(Win* w, f32 x, f32 y) {
    return w->peek ? peek_hit(w, x, y) : panes_hit(w, x, y);
}

/**
 * Return what is at a point of the parts that float over the page, the sidebar included.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when there is nothing
 */
static HitId hit_floating(Win* w, f32 x, f32 y) {
    Geom* g = &w->g;
    if (switch_hit(w, x, y) >= 0)
        return (HitId){H_SWITCH, switch_hit(w, x, y)};
    if (in(g->toast_act, x, y))
        return (HitId){H_TOAST_ACT, 0};
    if (in(g->toast, x, y))
        return (HitId){H_TOAST, 0};
    HitId site = site_hit(w, x, y);
    if (!site.kind)
        site = permit_hit(w, x, y);
    if (!site.kind)
        site = agents_hit(w, x, y);
    if (!site.kind)
        site = kept_hit(w, x, y);
    if (site.kind)
        return site;
    if (in(g->sug, x, y) && palette_on(w))
        return palette_hit(w, y) < 0 ? (HitId){H_CARD, 0} : (HitId){H_SUG, palette_hit(w, y)};
    if (in(g->sug, x, y))
        return (HitId){H_SUG,
                       CLAMP((int)floorf((y - g->sug.y - 5) / g->sug_row), 0, w->omni.n - 1)};
    if (in(g->dlp, x, y))
        return dl_hit(w, x, y);
    if (passkey_hit(w, x, y).kind)
        return passkey_hit(w, x, y);
    if (in(g->card, x, y))
        return (HitId){in(g->addr_text, x, y) ? H_ADDR : H_CARD, 0};
    if (picture_hit(w, x, y).kind)
        return picture_hit(w, x, y);
    if (login_hit(w, x, y).kind)
        return login_hit(w, x, y);
    if (in(g->boost, x, y))
        return boost_hit(g, x, y);
    if (in(g->find, x, y))
        return hit_find(g, x, y);
    if (win_side(w) && in(grow(g->side, .5f), x, y))
        return side_hit(w, x, y);
    if (inspect_hit(w, x, y) >= 0)
        return (HitId){H_INSPECT, inspect_hit(w, x, y)};
    return (HitId){0, 0};
}

/**
 * Return what is at a window point, floating cards before what they cover.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId)
 */
HitId chrome_hit(Win* w, f32 x, f32 y) {
    static const struct {
        u8 kind;
        size_t off;
    } bar[] = {{H_BACK, offsetof(Geom, back)},
               {H_FORWARD, offsetof(Geom, forward)},
               {H_RELOAD, offsetof(Geom, reload)},
               {H_DOWNLOADS, offsetof(Geom, downloads)},
               {H_SECURITY, offsetof(Geom, security)},
               {H_STAR, offsetof(Geom, star)},
               {H_SHIELD, offsetof(Geom, shield)},
               {H_READER, offsetof(Geom, reader)},
               {H_PERMIT_ICON, offsetof(Geom, permit_icon)},
               {H_ADDR, offsetof(Geom, addr)},
               {H_MARK_MORE, offsetof(Geom, marks_more)},
               {H_KEEP, offsetof(Geom, keep)},
               {H_MENU, offsetof(Geom, menu)},
               {H_KEEP_MENU, offsetof(Geom, keep_menu)}};

    Geom* g = &w->g;
    HitId h = hit_floating(w, x, y);
    if (!h.kind)
        h = phone_hit(w, x, y);
    if (!h.kind)
        h = caption_hit(w, x, y);
    if (h.kind)
        return h;
    if (in(g->strip, x, y))
        return (HitId){in(g->strip_leave, x, y) ? H_FULL_LEAVE : H_TITLEBAR, 0};
    if (in(g->area, x, y) && (!w->bare.on || y >= g->chrome_h))
        return hit_pages(w, x, y);
    if (win_side(w))
        return (HitId){H_TITLEBAR, 0};
    if (y < g->strip_h && !w->quick)
        return hit_strip(w, x, y);
    for (size_t i = 0; i < ARRAY_LEN(bar); i++)
        if (in(*(const Rect*)((const char*)g + bar[i].off), x, y))
            return (HitId){bar[i].kind, 0};
    h = ext_hit(g, x, y);
    if (h.kind)
        return h;
    for (size_t i = 0; i < g->marks.n; i++)
        if (in(g->marks.p[i], x, y))
            return (HitId){H_MARK, (int)i};
    return (HitId){y < g->bar_y + 6 || w->quick ? H_TITLEBAR : H_CHROME, 0};
}

/**
 * Return the part of the window that the layer of the sidebar or the bar covers.
 * @param w (Win*)
 * @return (Rect) empty when it is out of the window and nothing loads
 */
static Rect frame_layer(Win* w) {
    Geom* g = &w->g;
    if (!rect_empty(g->strip))
        return g->strip;
    if (g->chrome_h > 0)
        return (Rect){0, 0, w->w, g->chrome_h};
    if (side_docked(w))
        return g->side;
    if (app.prof.incognito && !w->bare.on)
        return (Rect){0, 0, w->w, w->side_a > 0 ? w->h : g->area.y};
    if (win_side(w) && w->side_a > 0)
        return (Rect){g->side.x, 0, g->side.w + 28, w->h};
    Tab* t = win_phone(w) ? NULL : bar_tab(w);
    return t && t->bar_a > 0 ? (Rect){g->area.x, g->area.y - PAGE_GAP, g->area.w, PAGE_GAP}
                             : (Rect){0};
}

/**
 * Return a part of the window with room for its shadow.
 * @param r (Rect)
 * @param by (f32)
 * @return (Rect) empty when r is
 */
static Rect with_shadow(Rect r, f32 by) { return rect_empty(r) ? (Rect){0} : grow(r, by); }

/**
 * Return the part of the window that the open card covers, with its shadow.
 * @param w (Win*)
 * @return (Rect) empty when none is open
 */
static Rect popup_layer(Win* w) {
    Geom* g = &w->g;
    if (w->sw.shown)
        return grow(w->sw.card, SH);
    if (!rect_empty(g->card))
        return grow(rect_empty(g->dlp) ? g->card : rect_union(g->card, g->dlp), SH);
    Rect r = !rect_empty(g->sug)              ? g->sug
             : !rect_empty(g->dlp)            ? g->dlp
             : !rect_empty(g->site)           ? g->site
             : !rect_empty(g->permit)         ? g->permit
             : !rect_empty(g->agent[AG_CARD]) ? g->agent[AG_CARD]
                                              : kept_rect(w, KC_CARD);
    return rect_empty(r) ? (Rect){0} : grow(r, SH);
}

/**
 * Return the part of the window that a layer covers, shadows included.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (Rect) empty when hidden
 */
static Rect layer_at(Win* w, LayerId l) {
    Geom* g = &w->g;
    if (l <= L_BAR_LAST)
        return panes_bar(g, l - L_BAR1);
    if (l <= L_PAGE2)
        return g->rest[L_PAGE2 - l];
    switch (l) {
    case L_PAGE:
        return g->page;
    case L_PEEK:
        return w->peek ? g->area : panes_divider(g, panes_lit(w));
    case L_PHONE:
        return g->phone;
    case L_LIT:
        return dev_overlay_rect(w);
    case L_INSPECT:
        return inspect_rect(w, 0);
    case L_CHROME:
        return frame_layer(w);
    case L_CAPTION: {
        Rect r = g->caption[0];
        return (Rect){r.x, r.y, r.w * CAPTION_N, r.h};
    }
    case L_STATUS:
        return with_shadow(g->status, 8);
    case L_FIND:
        return with_shadow(g->find, SH);
    case L_BOOST:
        return boost_drawn(w);
    case L_PICTURE:
        return picture_drawn(w);
    case L_AGENT:
        return agents_drawn(w);
    case L_LOGIN:
        return login_drawn(w);
    case L_PASSKEY:
        return passkey_drawn(w);
    case L_POPUP:
        return popup_layer(w);
    case L_STUCK:
        return stuck_drawn(w);
    case L_TIP:
        return !rect_empty(g->drop) ? grow(g->drop, 1)
                                    : with_shadow(g->tip, w->sw.preview ? SH : 8);
    case L_TOAST:
        return with_shadow(g->toast, 24);
    default:
        return (Rect){0};
    }
}

/**
 * Return where in the window a layer is.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (Rect) empty when hidden
 */
Rect chrome_layer_rect(Win* w, LayerId l) { return mirror_rect(w, layer_at(w, l)); }

/**
 * Tell whether a layer shows a page, which leaves nothing transparent.
 * @param l (LayerId)
 * @return (bool)
 */
bool chrome_opaque(LayerId l) { return DIRTY(l) & DIRTY_PAGES; }

/**
 * Return the radius of the corners of a page layer.
 * @param w (Win*)
 * @param l (LayerId)
 * @return (f32) 0 for square ones
 */
f32 chrome_radius(Win* w, LayerId l) {
    if (!chrome_opaque(l))
        return 0;
    if (w->bare.on ? l == L_PAGE && w->peek : w->g.panes.npanes || (l == L_PAGE && w->peek))
        return 7;
    return win_side(w) && !w->bare.on && !win_phone(w) ? 9 : 0;
}

/**
 * Put every tab where the last layout wants it.
 * @param w (Win*)
 * @return (void)
 */
void chrome_settle(Win* w) {
    for (size_t i = 0; i < w->tabs.n; i++) {
        Tab* t  = w->tabs.p[i];
        t->vx   = t->tx;
        t->vy   = t->ty;
        t->vw   = t->tw;
        t->veil = 0;
        t->sx = t->sy = t->sw = 0;
    }
    folders_settle(w);
    ghosts_drop(w);
    w->line_y = w->g.line.y;
    w->line_v = 0;
}

/**
 * Move a tab towards its place, or to the pointer that drags it.
 * @param w (Win*)
 * @param i (int)
 * @param dt (f32) ms
 * @return (bool) true while it moves
 */
static bool animate_tab(Win* w, int i, f32 dt) {
    Tab* t = w->tabs.p[i];
    f32 tx = t->tx, ty = t->ty, tw = t->tw;
    if (w->drag.on && w->drag.moved && w->drag.tab == t) {
        Geom* g = &w->g;
        if (win_side(w) && t->fav) {
            tx = w->drag.x - w->drag.grab;
            ty = w->drag.y - w->drag.grab_y;
        } else if (win_side(w))
            ty = CLAMP(w->drag.y - w->drag.grab_y, g->list.y - 4, g->list.y + g->list.h - SIDE_ROW);
        else
            tx = CLAMP(w->drag.x - w->drag.grab, g->tabs_x,
                       MAX(g->tabs_x, g->tabs_end - TAB_GAP - tw));
        f32 share = MIN(1, dt / 40), most = 3;
        t->sx += (CLAMP((tx - t->vx) / MAX(dt, 1), -most, most) - t->sx) * share;
        t->sy += (CLAMP((ty - t->vy) / MAX(dt, 1), -most, most) - t->sy) * share;
        t->vx   = tx;
        t->vy   = ty;
        t->vw   = tw;
        t->veil = 0;
        return fabsf(t->sx) + fabsf(t->sy) > .02f;
    }
    bool moving = motion_fade(&t->veil, 0, MOTION_ENTER, dt);
    if (!(tw > 0)) {
        t->vx = tx;
        t->vy = ty;
        t->vw = tw;
        t->sx = t->sy = t->sw = 0;
        return moving;
    }
    moving |= motion_spring(&t->vx, &t->sx, tx, dt);
    moving |= motion_spring(&t->vy, &t->sy, ty, dt);
    moving |= motion_spring(&t->vw, &t->sw, tw, dt);
    return moving;
}

/**
 * Move the progress line of a tab: it glides, fills up at the end and fades.
 * @param t (Tab*)
 * @param dt (f32) ms
 * @return (bool) true while it moves
 */
static bool animate_bar(Tab* t, f32 dt) {
    if (win_layer(t) == L__N) {
        t->bar   = t->loading ? t->progress : 0;
        t->bar_a = t->loading;
        return false;
    }
    if (t->loading) {
        f32 to = CLAMP(t->progress, .06f, 1);
        if (t->bar > to + .001f || t->bar_a < 1)
            t->bar = 0;
        t->bar_a = 1;
        if (to - t->bar <= .002f)
            return false;
        motion_go(&t->bar, to, MOTION_LINE, dt, .001f);
        return true;
    }
    if (t->bar_a <= 0)
        return false;
    motion_go(&t->bar, 1, MOTION_ENTER, dt, .002f);
    motion_fade(&t->bar_a, 0, MOTION_SLIDE, dt);
    if (t->bar_a <= 0)
        t->bar = 0;
    return true;
}

/**
 * Let the button of the downloads grow for a moment when one has arrived.
 * @param w (Win*)
 * @param dt (f32) ms
 * @return (bool) true while it does
 */
static bool animate_arrival(Win* w, f32 dt) {
    const size_t now = app.prof.dls.n + 1;
    if (w->dls_seen && now > w->dls_seen)
        w->pop_v = 2.4f;
    w->dls_seen = now;
    return motion_spring(&w->pop, &w->pop_v, 0, dt);
}

/**
 * Move everything that is on its way.
 * @param w (Win*)
 * @param now (f64)
 * @return (bool) true while something moves
 */
bool chrome_animate(Win* w, f64 now) {
    f32 dt = motion_dt(w, now);
    if (w->space_drawn != w->space && !w->drag.on)
        chrome_settle(w);
    w->space_drawn = w->space;
    bool moving    = folders_animate(w, dt);
    for (int i = 0; i < (int)w->tabs.n; i++) {
        moving |= animate_tab(w, i, dt);
        moving |= animate_bar(w->tabs.p[i], dt);
    }
    if (w->peek)
        moving |= animate_bar(w->peek, dt);
    moving |= motion_spring(&w->line_y, &w->line_v, w->g.line.y, dt);
    moving |= ghosts_animate(w, dt);
    moving |= animate_arrival(w, dt);
    if (moving)
        win_dirty(w, DIRTY(L_CHROME));
    moving |= glow_animate(w, dt);
    moving |= panes_animate(w, dt);
    moving |= side_animate(w, dt);
    moving |= swipe_animate(w, dt);
    moving |= site_animate(w, dt);
    moving |= permit_animate(w, dt);
    moving |= boost_animate(w, dt);
    w->last_anim = moving ? now : 0;
    return moving;
}

/**
 * Tell whether the mouse is over a control.
 * @param w (Win*)
 * @param kind (u8)
 * @param i (int)
 * @return (bool)
 */
bool hot(Win* w, u8 kind, int i) { return w->hover.kind == kind && w->hover.i == i; }

/**
 * Tell whether a control is pressed and still under the mouse.
 * @param w (Win*)
 * @param kind (u8)
 * @param i (int)
 * @return (bool)
 */
bool down(Win* w, u8 kind, int i) {
    return w->press.kind == kind && w->press.i == i && hot(w, kind, i);
}

/**
 * Draw the ground of a control that the pointer is on, or was a moment ago.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param rad (f32)
 * @param kind (u8)
 * @param i (int)
 * @return (void)
 */
void paint_hot(Win* w, Canvas* c, const Theme* t, Rect r, f32 rad, u8 kind, int i) {
    f32 a = glow_of(w, kind, i);
    if (down(w, kind, i))
        ui_rrect(c, r, rad, t->press);
    else if (a > 0)
        ui_rrect(c, r, rad, col_a(t->hover, a));
}

/**
 * Draw the ground of a row that has a button in it: the row is lit as long as the pointer is on
 * either.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param rad (f32)
 * @param kind (u8) of the row
 * @param inner (u8) of the button
 * @param i (int)
 * @return (void)
 */
void paint_warm(Win* w, Canvas* c, const Theme* t, Rect r, f32 rad, u8 kind, u8 inner, int i) {
    const f32 a = MIN(1, glow_of(w, kind, i) + glow_of(w, inner, i));
    if (kind != H_TAB && down(w, kind, i))
        ui_rrect(c, r, rad, t->press);
    else if (a > 0)
        ui_rrect(c, r, rad, col_a(t->hover, a));
}

/**
 * Draw an icon button with its hover and pressed look.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param kind (u8)
 * @param r (Rect)
 * @param ic (Icon)
 * @param enabled (bool)
 * @param size (f32)
 * @return (void)
 */
void button(Win* w, Canvas* c, const Theme* t, u8 kind, Rect r, Icon ic, bool enabled, f32 size) {
    if (rect_empty(r))
        return;
    if (enabled)
        paint_hot(w, c, t, r, 7, kind, 0);
    ui_icon(c, ic, r.x + r.w / 2, r.y + r.h / 2,
            enabled && !app.reduce_motion ? size * (1 - PRESSED * glow_pressed(w, kind, 0)) : size,
            enabled ? t->text : col_a(t->text, app.more_contrast ? .5f : .28f));
}

/**
 * Draw the icon of a site, else its first letter or a symbol, centred on cx, cy.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param s (const Surface*)
 * @param url (Str)
 * @param cx (f32)
 * @param cy (f32)
 * @param size (f32)
 * @return (void)
 */
void site_icon(Canvas* c, const Theme* t, const Surface* s, Str url, f32 cx, f32 cy, f32 size) {
    Rect r = {cx - size / 2, cy - size / 2, size, size};
    if (s && s->w > 0 && s->h > 0) {
        f32 k  = size / (f32)MAX(s->w, s->h);
        Rect d = {cx - (f32)s->w * k / 2, cy - (f32)s->h * k / 2, (f32)s->w * k, (f32)s->h * k};
        if (ui_icon_tone(s) == (t->dark ? -1 : 1))
            ui_rrect(c, grow(d, 1), 5, col_hex(t->dark ? 0xe4e4e7 : 0x3c3d42));
        mirror_image(c, s, (Rect){0, 0, (f32)s->w, (f32)s->h}, d, true);
        return;
    }
    Str h = url_host_of(url);
    if (str_starts(h, S("www.")))
        h = str_sub(h, 4, h.n);
    if (!h.n || !ch_alpha(h.p[0])) {
        ui_icon(c, str_starts(url, S("file:")) ? IC_FILE : IC_GLOBE, cx, cy, size - 1, t->dim);
        return;
    }
    char l = (char)(h.p[0] >= 'a' && h.p[0] <= 'z' ? h.p[0] - 32 : h.p[0]);
    ui_rrect(c, r, 4, tile_color(t));
    ui_text(c, r, str_n(&l, 1), (TextStyle){size * .64f, 650, false}, t->text, TX_CENTER | TX_CLIP);
}

/**
 * Draw the icon of a tab: a spinner, a sign for a page of ours or a failure, or the site's icon.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (Tab*)
 * @param x (f32) center
 * @param y (f32)
 * @param now (f64)
 * @return (void)
 */
void paint_tab_icon(Canvas* c, const Theme* t, Tab* tab, f32 x, f32 y, f64 now) {
    canvas_save(c);
    if (!tab->page && !app.more_contrast)
        canvas_set_alpha(c, .55f);
    if (tab_spins(tab))
        ui_spinner(c, x, y, 6, now, col_a(t->text, .14f), t->accent);
    else if (tab->failed)
        ui_icon(c, IC_WARN, x, y, 15, t->dim);
    else if (tab->url && str_starts(str_c(tab->url), S("about:")))
        ui_icon(c, pages_is_new_tab(str_c(tab->url)) ? IC_TAB : IC_INFO, x, y, 15, t->dim);
    else {
        tab_find_icon(tab);
        site_icon(c, t, tab->icon, str_c(tab->url), x, y, 16);
    }
    canvas_restore(c);
    agents_paint_dot(c, t, tab, x, y);
    paint_recording(c, t, tab, x, y);
}

/**
 * Return the color of the title of a tab that is not the active one: quieter when it is asleep.
 * @param w (const Win*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (Color)
 */
static Color rest_color(const Win* w, const Theme* t, const Tab* tab) {
    return pick_has(w, tab) ? chosen_text(t, false) : tab_awake(tab) ? t->rest : t->dim;
}

/**
 * Tell whether tab i is under the pointer that drags it.
 * @param w (const Win*)
 * @param i (int)
 * @return (bool)
 */
static bool lifted_tab(const Win* w, int i) {
    return w->drag.on && w->drag.moved && w->drag.tab == w->tabs.p[i];
}

/**
 * Draw what is under the text of a tab: raised, lit by the mouse, or tinted because it is chosen.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int)
 * @param r (Rect)
 * @return (void)
 */
static void paint_tab_ground(Win* w, Canvas* c, const Theme* t, int i, Rect r) {
    bool lifted = lifted_tab(w, i);
    f32 px      = 1 / w->dpr;
    if (i == w->active || lifted) {
        ui_shadow(c, r, 8, lifted ? 2 : .5f, lifted ? 4 : 1.2f,
                  col_a(t->shadow, lifted ? .9f : .5f));
        ui_rrect(c, r, 8, t->tab);
        ui_border(c, grow(r, t->dark ? 0 : px), 8, px, t->tab_edge);
    } else
        paint_warm(w, c, t, r, 8, H_TAB, H_TAB_CLOSE, i);
    if (pick_has(w, w->tabs.p[i]))
        pick_ground(c, t, r, i == w->active);
}

/**
 * Draw the icons of a tab in the strip: at its start, or in the middle when nothing else fits.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (Tab*)
 * @param r (Rect) of the tab
 * @param show_x (bool) its close button shows
 * @param now (f64)
 * @return (bool) there is room for the title
 */
static bool paint_icons(Canvas* c, const Theme* t, Tab* tab, Rect r, bool show_x, f64 now) {
    f32 more = panes_icons_w(tab), y = r.y + r.h / 2;
    bool tiny = r.w < 66 + more;
    if (tab->pinned && more > 0)
        panes_icons(c, t, tab, r.x + r.w / 2 - more / 2, y, now);
    else if (!tiny)
        panes_icons(c, t, tab, r.x + 17, y, now);
    else if (!show_x)
        paint_tab_icon(c, t, tab, r.x + r.w / 2, y, now);
    else if (r.w >= 54 + more)
        panes_icons(c, t, tab, r.x + 17, y, now);
    else if (r.w >= 66)
        paint_tab_icon(c, t, tab, r.x + 17, y, now);
    return !tiny;
}

/**
 * Draw the text of a tab along the top, and how long it is kept.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int)
 * @param r (Rect) the tab
 * @param end (f32) where the button that closes it begins; 0: it has none now
 * @return (void)
 */
static void paint_tab_text(Win* w, Canvas* c, const Theme* t, int i, Rect r, f32 end) {
    const Tab* tab = w->tabs.p[i];
    bool on        = i == w->active;
    f32 tx = r.x + 32 + panes_icons_w(tab), tw = end - tx;
    if (tab->till > 0 && end >= r.x + r.w - 10 && tw > 60)
        tw -= until_paint(c, (Rect){tx, r.y, tw, r.h}, tab->till, t->faint);
    ui_text(c, (Rect){tx, r.y, tw, r.h}, tab_label(tab), on ? T_TAB_ON : T_TAB,
            on ? t->text : rest_color(w, t, tab), TX_FADE);
}

/**
 * Draw tab i with icon, title and close button.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int)
 * @param now (f64)
 * @return (void)
 */
static void paint_tab(Win* w, Canvas* c, const Theme* t, int i, f64 now) {
    Tab* tab = w->tabs.p[i];
    Rect r = tab_rect(w, i), x = tab_close_rect(w, i);
    bool on = i == w->active, lifted = lifted_tab(w, i), along = pick_moves(w, tab);
    bool hot_close = hot(w, H_TAB_CLOSE, i), hovered = hot_close || hot(w, H_TAB, i);
    r.x = snap(r.x, w->dpr);
    if (lifted && !rect_empty(w->g.drop))
        return;
    if (along)
        canvas_push_layer(c, grow(r, 6), .4f, BLEND_SRC_OVER, NULL, 0);
    paint_tab_ground(w, c, t, i, r);
    bool show_x = !rect_empty(x) && (on || hovered) && !(lifted && w->pick.held);
    f32 badge   = lifted ? pick_badge(w, c, t, r) : 0;
    if (paint_icons(c, t, tab, r, show_x, now))
        paint_tab_text(w, c, t, i, r, (show_x ? x.x - 2 : r.x + r.w - 10) - badge);
    else if (tab->till > 0)
        ui_rrect(c, (Rect){r.x + r.w / 2 - 6, r.y + r.h - 4, 12, 2}, 1, t->faint);
    if (show_x) {
        if (hot_close)
            ui_rrect(c, x, 6, down(w, H_TAB_CLOSE, i) ? t->press : t->hover);
        ui_icon(c, IC_CLOSE, x.x + 10, x.y + 10, 13, hot_close ? t->text : t->dim);
    }
    if (along)
        canvas_pop_layer(c);
}

/**
 * Draw a tab as it is in its list and nothing else, for the picture that is left when it closes.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param i (int)
 * @return (void)
 */
void tab_paint_alone(Win* w, Canvas* c, int i) {
    const Theme t = chrome_theme(w);
    if (win_side(w))
        side_paint_alone(w, c, &t, i);
    else
        paint_tab(w, c, &t, i, now_ms());
}

/**
 * Draw the blinking caret of a field at x, if the window is key and nothing is selected.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param f (const TextField*)
 * @param x (f32)
 * @param box (Rect)
 * @param now (f64)
 * @return (void)
 */
static void paint_caret(Win* w, Canvas* c, const Theme* t, const TextField* f, f32 x, Rect box,
                        f64 now) {
    if (!w->key || f->caret != f->anchor || fmod(now - f->blink0, 1060) >= 530)
        return;
    Paint p = paint_color(t->accent);
    canvas_fill_rect(c, (Rect){snap(x, w->dpr) - .5f, box.y + (box.h - 17) / 2, 1.5f, 17}, &p);
}

/**
 * Draw a field with selection, marked text and caret, scrolled so that the caret shows.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param f (TextField*)
 * @param box (Rect)
 * @param focused (bool)
 * @param hint (const char*)
 * @param now (f64)
 * @return (void)
 */
void paint_text_field(Win* w, Canvas* c, const Theme* t, TextField* f, Rect box, bool focused,
                      const char* hint, f64 now) {
    Str s             = buf_str(&f->text);
    TextStyle st      = focused ? chrome_field_style(w) : ADDR_STYLE;
    const bool turned = canvas_transform(c).a < 0;
    if (!s.n) {
        f32 clear = focused ? 2 : 0;
        canvas_save(c);
        mirror_upright(c, box);
        if (hint)
            ui_text(c, (Rect){box.x + clear, box.y, box.w - (turned ? 2 : 1) * clear, box.h},
                    str_c(hint), st, t->faint, TX_FADE | (turned ? TX_RIGHT : 0));
        if (focused)
            paint_caret(w, c, t, f, turned ? box.x + box.w - 2 : box.x, box, now);
        canvas_restore(c);
        return;
    }
    f32 cx = ui_text_x(s, st, f->caret), full = ui_text_w(s, st);
    if (!focused)
        f->scroll = 0;
    else {
        if (cx - f->scroll < 0)
            f->scroll = cx;
        if (cx - f->scroll > box.w - 2)
            f->scroll = cx - box.w + 2;
        f->scroll = CLAMP(f->scroll, 0, MAX(0, full - box.w + 2));
    }
    canvas_save(c);
    mirror_upright(c, box);
    box.x += turned ? MAX(0, box.w - 2 - full) : 0;
    canvas_save(c);
    canvas_clip_rect(c, (Rect){box.x - 1, box.y, box.w + 2, box.h});
    if (focused && f->caret != f->anchor && f->mark_a == f->mark_b) {
        f32 ax = ui_text_x(s, st, f->anchor), l = MIN(ax, cx), r = MAX(ax, cx);
        f32 high  = MIN(box.h - 10, roundf(st.size * 1.55f));
        Color sel = w->key ? t->select : col_a(t->text, .12f);
        ui_rrect(c, (Rect){box.x - f->scroll + l, box.y + (box.h - high) / 2, r - l, high}, 3, sel);
    }
    canvas_concat(c, (Mat){1, 0, 0, 1, box.x - f->scroll, 0});
    ui_text(c, (Rect){0, box.y, full + 4, box.h}, s, st, t->text, TX_CLIP);
    if (f->mark_a != f->mark_b) {
        f32 a = ui_text_x(s, st, f->mark_a), b = ui_text_x(s, st, f->mark_b);
        Paint p = paint_color(t->dim);
        canvas_fill_rect(c, (Rect){a, box.y + box.h / 2 + 8, b - a, 1}, &p);
    }
    canvas_restore(c);
    if (focused)
        paint_caret(w, c, t, f, box.x + cx - f->scroll, box, now);
    canvas_restore(c);
}

/**
 * Draw the background and the edge of the address field.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param focused (bool)
 * @return (void)
 */
static void paint_addr_box(Win* w, Canvas* c, const Theme* t, bool focused) {
    Rect r = w->g.addr;
    f32 px = 1 / w->dpr;
    ui_rrect(c, r, 8, focused ? t->field_hot : t->field);
    if (focused) {
        ui_border(c, grow(r, 2.5f), 10.5f, 2.5f, col_a(t->accent, w->key ? .42f : .2f));
        ui_border(c, r, 8, px, col_a(t->accent, .8f));
        return;
    }
    ui_rrect(c, r, 8, col_a(t->hover, (t->dark ? .5f : .35f) * glow_of(w, H_ADDR, 0)));
    ui_border(c, r, 8, px, t->field_edge);
}

/**
 * Tell whether the page of a tab came over a connection that others can read or change.
 * @param tab (const Tab*)
 * @param url (Str)
 * @return (bool)
 */
bool is_insecure(const Tab* tab, Str url) {
    if (tab->pending || tab->failed)
        return false;
    return tab->security == 2 ||
           (str_starts(url, S("http://")) && !host_is_local(url_host_of(url)));
}

/**
 * Draw the icon that tells how the page was loaded, at the start of the address field.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @param url (Str)
 * @return (void)
 */
void paint_security(Win* w, Canvas* c, const Theme* t, const Tab* tab, Str url) {
    Rect r = w->g.security;
    f32 x = r.x + 14, y = r.y + r.h / 2;
    if (pages_is_new_tab(url)) {
        ui_icon(c, IC_SEARCH, x, y, 14, t->dim);
        return;
    }
    paint_hot(w, c, t, r, 6, H_SECURITY, 0);
    if (tab->security == 2)
        ui_icon(c, IC_WARN, x, y, 15, t->bad);
    else if (is_insecure(tab, url))
        ui_icon(c, IC_UNLOCK, x, y, 14, t->bad);
    else if (tab->security == 1 && !tab->pending)
        ui_icon(c, IC_LOCK, x, y, 13.5f, t->dim);
    else
        ui_icon(c,
                tab->failed                   ? IC_INFO
                : str_starts(url, S("file:")) ? IC_FILE
                : str_starts(url, S("http"))  ? IC_GLOBE
                                              : IC_INFO,
                x, y, 14, t->dim);
}

/**
 * Draw the URL of a page.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @param url (Str)
 * @param box (Rect)
 * @return (void)
 */
static void url_parts(Canvas* c, const Theme* t, const Tab* tab, Str url, Rect box) {
    UrlDisplay d = omni_display(url);
    TextStyle st = ADDR_STYLE;
    f32 x = box.x, right = box.x + box.w, host_w = ui_text_w(d.host, st);
    if (d.host.n && ui_text_w(d.pre, st) + host_w > box.w) {
        canvas_save(c);
        canvas_clip_rect(c, box);
        ui_text(c, (Rect){right - host_w, box.y, host_w + 2, box.h}, d.host, st, t->text, TX_CLIP);
        canvas_restore(c);
        return;
    }
    if (is_insecure(tab, url)) {
        x += 8 + ui_text(c, (Rect){x, box.y, right - x, box.h}, S("Not secure"),
                         (TextStyle){13, 500, false}, t->bad, TX_FADE);
        if (tab->security != 2)
            d.pre = S("");
    }
    x += ui_text(c, (Rect){x, box.y, right - x, box.h}, d.pre, st, t->dim, TX_FADE);
    x += ui_text(c, (Rect){x, box.y, right - x, box.h}, d.host, st, t->text, TX_FADE);
    ui_text(c, (Rect){x, box.y, right - x, box.h}, str_sub(d.rest, 0, 1024), st,
            d.host.n ? t->dim : t->text, TX_FADE);
}

/**
 * Draw an address, which reads from left to right in every language.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @param url (Str)
 * @param box (Rect)
 * @return (void)
 */
void paint_url(Canvas* c, const Theme* t, const Tab* tab, Str url, Rect box) {
    canvas_save(c);
    if (canvas_transform(c).a < 0) {
        mirror_upright(c, box);
        UrlDisplay d = omni_display(url);
        f32 full     = ui_text_w(d.pre, ADDR_STYLE) + ui_text_w(d.host, ADDR_STYLE) +
                       ui_text_w(str_sub(d.rest, 0, 1024), ADDR_STYLE);
        if (!is_insecure(tab, url) && full < box.w) {
            box.x += box.w - full - 1;
            box.w = full + 1;
        }
    }
    url_parts(c, t, tab, url, box);
    canvas_restore(c);
}

/**
 * Draw the progress of loading along the bottom edge of the address field.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @param r (Rect)
 * @return (void)
 */
void paint_load_bar(Canvas* c, const Theme* t, const Tab* tab, Rect r) {
    Path clip = {0};
    path_rrect(&clip, r, (f32[8]){8, 8, 8, 8, 8, 8, 8, 8});
    canvas_save(c);
    canvas_clip_path(c, &clip, false);
    Paint p = paint_color(col_a(t->accent, tab->bar_a));
    canvas_fill_rect(c, (Rect){r.x, r.y + r.h - 2, r.w * tab->bar, 2}, &p);
    canvas_restore(c);
    path_free(&clip);
}

/**
 * Draw the star, full when the page is bookmarked.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param url (Str)
 * @return (void)
 */
void paint_star(Win* w, Canvas* c, const Theme* t, Str url) {
    Rect r = w->g.star;
    if (rect_empty(r))
        return;
    bool marked = profile_mark_find(&app.prof, url) >= 0;
    if (!marked && keep_of_site(url) > 0)
        ui_rrect(c, (Rect){r.x + r.w - 9, r.y + 4, 5, 5}, 2.5f, t->mark);
    paint_hot(w, c, t, r, 6, H_STAR, 0);
    ui_icon(c, marked ? IC_STAR_FULL : IC_STAR, r.x + 13, r.y + r.h / 2, 15,
            marked ? t->mark : t->dim);
}

/**
 * Draw the button of the reader, in the accent color while it is on.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param tab (const Tab*)
 * @return (void)
 */
void paint_reader(Win* w, Canvas* c, const Theme* t, const Tab* tab) {
    Rect r = w->g.reader;
    if (rect_empty(r))
        return;
    paint_hot(w, c, t, r, 6, H_READER, 0);
    ui_icon(c, IC_READER, r.x + 13, r.y + r.h / 2, 15, tab->reader ? t->accent : t->dim);
}

/**
 * Draw the address field in the toolbar: the text with a caret, or the address with its host
 * marked.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param now (f64)
 * @return (void)
 */
void paint_addr(Win* w, Canvas* c, const Theme* t, f64 now) {
    Geom* g      = &w->g;
    Tab* tab     = bar_tab(w);
    Str url      = tab_url(tab);
    bool focused = w->focus == FOCUS_ADDR, blank = pages_is_new_tab(url);
    if (!rect_empty(g->card))
        return;
    paint_addr_box(w, c, t, focused);
    if (focused && (tab->addr_dirty || blank)) {
        u8 kind     = w->omni.n ? w->omni.s[MAX(0, w->omni.sel)].kind : SUG_SEARCH;
        bool search = kind == SUG_SEARCH || kind == SUG_SITE;
        ui_icon(c, search ? IC_SEARCH : IC_GLOBE, g->security.x + 14, g->addr.y + g->addr.h / 2, 14,
                t->dim);
    } else
        paint_security(w, c, t, tab, url);
    if (focused) {
        bar_search_paint(w, c, t);
        paint_text_field(w, c, t, &tab->addr, g->addr_text, true,
                         w->searching ? NULL : "Search or enter address", now);
    } else if (blank)
        ui_text(c, g->addr_text, S("Search or enter address"), ADDR_STYLE, t->faint, TX_FADE);
    else
        paint_url(c, t, tab, url, g->addr_text);
    paint_star(w, c, t, url);
    paint_shield(w, c, t, tab);
    paint_reader(w, c, t, tab);
    paint_permit_icon(w, c, t);
    if (tab->bar_a > 0)
        paint_load_bar(c, t, tab, g->addr);
}

/**
 * Draw the downloads button with a progress ring while any is active.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void paint_downloads_button(Win* w, Canvas* c, const Theme* t) {
    Rect r = w->g.downloads;
    if (rect_empty(r))
        return;
    i64 got = 0, total = 0;
    int active = 0;
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        if (d->state == DL_ACTIVE) {
            active++;
            if (d->total > 0) {
                got += d->got;
                total += d->total;
            }
        }
    }
    if (w->dl_open)
        ui_rrect(c, r, 7, t->press);
    else
        paint_hot(w, c, t, r, 7, H_DOWNLOADS, 0);
    f32 cx = r.x + 16, cy = r.y + 15, k = 1 + w->pop / 100;
    if (active) {
        ui_ring(c, cx, cy, 9.5f * MIN(k, 1.2f), total > 0 ? (f32)((f64)got / (f64)total) : .1f,
                col_a(t->text, .15f), t->accent);
        ui_icon(c, IC_DOWNLOAD, cx, cy, 10.5f * k, t->text);
    } else
        ui_icon(c, IC_DOWNLOAD, cx, cy, 16 * k, t->text);
    if (dl_waiting()) {
        ui_rrect(c, (Rect){cx + 3.5f, cy - 10.5f, 8, 8}, 4, t->bad);
        ui_rrect(c, (Rect){cx + 6.75f, cy - 9, 1.5f, 3}, .75f, on_bad(t));
        ui_rrect(c, (Rect){cx + 6.75f, cy - 5.5f, 1.5f, 1.5f}, .75f, on_bad(t));
    }
}

/**
 * Draw back, forward, and reload or stop.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void paint_nav(Win* w, Canvas* c, const Theme* t) {
    bool ck, busy = bar_tab(w)->loading;
    Geom* g = &w->g;
    button(w, c, t, H_BACK, g->back, IC_BACK, win_command_enabled(w, CMD_BACK, &ck), 17);
    button(w, c, t, H_FORWARD, g->forward, IC_FORWARD, win_command_enabled(w, CMD_FORWARD, &ck),
           17);
    button(w, c, t, H_RELOAD, g->reload, busy ? IC_STOP : IC_RELOAD, true, busy ? 15 : 16);
}

/**
 * Let tabs fade at an end of their list where it goes on out of sight.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect) the end
 * @param to (Point) unit vector from the end into the list
 * @param more (f32) how much of the list is out of sight there
 * @return (void)
 */
void paint_fade(Canvas* c, const Theme* t, Rect r, Point to, f32 more) {
    f32 a = MIN(1, more / FADE);
    if (a <= 0)
        return;
    Point from       = {to.x < 0 ? r.x + r.w : r.x, to.y < 0 ? r.y + r.h : r.y};
    Color ground     = theme_ground(t, from.y);
    GradStop stops[] = {{0, col_a(ground, a)}, {1, col_a(ground, 0)}};
    Paint p          = {.kind   = PAINT_LINEAR,
                        .p0     = from,
                        .p1     = {from.x + to.x * r.w, from.y + to.y * r.h},
                        .stops  = stops,
                        .nstops = 2,
                        .xf     = MAT_ID};
    canvas_fill_rect(c, r, &p);
}

/**
 * Draw the bookmarks of the bar.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_marks(Win* w, Canvas* c, const Theme* t) {
    int at = 0;
    for (size_t i = 0; i < w->g.marks.n; i++) {
        Rect r      = w->g.marks.p[i];
        Bookmark* m = &app.prof.marks.p[at];
        at          = marks_end(&app.prof, at);
        if (rect_empty(r))
            continue;
        paint_hot(w, c, t, r, 6, H_MARK, (int)i);
        if (mark_is_folder(m))
            ui_icon(c, IC_FOLDER, r.x + 15, r.y + r.h / 2, 14, t->dim);
        else
            site_icon(c, t, profile_icon(&app.prof, str_c(m->url)), str_c(m->url), r.x + 15,
                      r.y + r.h / 2, 14);
        ui_text(c, (Rect){r.x + 28, r.y, r.w - 34, r.h}, str_sub(str_c(m->title), 0, 80), T_SMALL,
                t->text, TX_FADE);
    }
}

/**
 * Draw the tab strip, the toolbar and the bookmarks bar.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param now (f64)
 * @return (void)
 */
static void paint_bar(Win* w, Canvas* c, f64 now) {
    Theme t = chrome_theme(w);
    Geom* g = &w->g;
    f32 px  = 1 / w->dpr;
    theme_fill(c, &t, (Rect){0, 0, w->w, g->chrome_h});
    if (!win_tab(w))
        return;
    canvas_save(c);
    canvas_clip_rect(c, (Rect){g->tabs_x - 4, 0, g->tabs_end - g->tabs_x + 4, g->strip_h});
    int n = (int)w->tabs.n;
    ghosts_paint(w, c);
    for (int i = 0; i < n; i++)
        if (i != w->active && w->tabs.p[i]->tw > 0 && !(w->pick.held && lifted_tab(w, i)))
            paint_tab(w, c, &t, i, now);
    for (int i = 0; i + 1 < n; i++) {
        if (i == w->active || i + 1 == w->active || w->drag.on || !(w->tabs.p[i]->tw > 0))
            continue;
        if (((w->hover.kind == H_TAB || w->hover.kind == H_TAB_CLOSE) &&
             (w->hover.i == i || w->hover.i == i + 1)))
            continue;
        Rect r  = tab_rect(w, i);
        Paint p = paint_color(col_a(t.text, .16f));
        canvas_fill_rect(c, (Rect){snap(r.x + r.w + TAB_GAP / 2, w->dpr), r.y + 8, px, r.h - 16},
                         &p);
    }
    f32 past = -g->tabs_end;
    for (int i = 0; i < n; i++)
        past = MAX(past,
                   w->tabs.p[i]->tw > 0 ? w->tabs.p[i]->tx + w->tabs.p[i]->tw - g->tabs_end : past);
    paint_fade(c, &t, (Rect){g->tabs_x - 4, 0, FADE + 4, g->strip_h}, (Point){1, 0}, w->tab_scroll);
    paint_fade(c, &t, (Rect){g->tabs_end - FADE, 0, FADE, g->strip_h}, (Point){-1, 0}, past);
    if (w->active < n)
        paint_tab(w, c, &t, w->active, now);
    int held = w->pick.held && w->drag.on ? tabs_find(w, split_head(w->drag.tab)) : -1;
    if (held >= 0 && held != w->active && lifted_tab(w, held))
        paint_tab(w, c, &t, held, now);
    canvas_restore(c);
    button(w, c, &t, H_NEW_TAB, g->new_tab, IC_PLUS, true, 14.5f);
    paint_nav(w, c, &t);
    paint_addr(w, c, &t, now);
    ext_paint(w, c, &t);
    paint_downloads_button(w, c, &t);
    button(w, c, &t, H_MENU, g->menu, IC_MENU, true, 15);
    private_paint(w, c, &t);
    paint_marks(w, c, &t);
    marks_paint_drop(w, c, &t);
    button(w, c, &t, H_MARK_MORE, g->marks_more, IC_MORE, true, 13);
    Paint p = paint_color(t.line);
    canvas_fill_rect(c, (Rect){0, g->chrome_h - px, w->w, px}, &p);
}

/**
 * Draw the background of a floating card with its shadow.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param rad (f32)
 * @param px (f32)
 * @return (void)
 */
void paint_card(Canvas* c, const Theme* t, Rect r, f32 rad, f32 px) {
    ui_shadow(c, r, rad, 5, 9, col_a(t->shadow, .8f));
    ui_shadow(c, r, rad, 1, 1.5f, col_a(t->shadow, .5f));
    ui_rrect(c, r, rad, t->card);
    ui_border(c, r, rad, px, t->card_edge);
}

/**
 * Split a suggestion into the text of its two columns.
 * @param s (const Suggest*)
 * @param title (Str*)
 * @param note (Buf*)
 * @return (void)
 */
void suggestion_text(const Suggest* s, Str* title, Buf* note) {
    Str url = str_c(s->url);
    *title  = str_c(s->title);
    if (s->kind == SUG_CMD)
        return;
    if (s->kind == SUG_FOLDER) {
        buf_puts(note, folder_note(s));
        return;
    }
    if (s->kind == SUG_SEARCH) {
        buf_printf(note, tr("Search with %s"), engine_name(app.prof.set.engine));
        return;
    }
    if (s->kind == SUG_SITE) {
        if (url.n)
            buf_printf(note, tr("Search %s"), engine_name(s->tab));
        else {
            *title = str_c(engine_name(s->tab));
            buf_puts(note, tr_text(S("Search this site")));
        }
        return;
    }
    if (s->kind == SUG_KEPT && s->note) {
        buf_puts(note, str_c(s->note));
        return;
    }
    UrlDisplay d = omni_display(url);
    if (str_eq(*title, url))
        *title = S("");
    if (d.host.n)
        url = str_n(d.host.p,
                    (size_t)(d.rest.n ? d.rest.p + d.rest.n - d.host.p : (ptrdiff_t)d.host.n));
    if (title->n)
        buf_puts(note, url);
    else
        *title = url;
}

/**
 * Draw one suggestion.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int)
 * @return (void)
 */
static void paint_suggestion(Win* w, Canvas* c, const Theme* t, int i) {
    static const u8 ic[] = {
        [SUG_SEARCH] = IC_SEARCH,      [SUG_URL] = IC_GLOBE,   [SUG_HISTORY] = IC_CLOCK,
        [SUG_BOOKMARK] = IC_STAR_FULL, [SUG_TAB] = IC_TAB,     [SUG_CMD] = IC_COMMAND,
        [SUG_FOLDER] = IC_FOLDER,      [SUG_SITE] = IC_SEARCH, [SUG_KEPT] = IC_STAR_FULL};
    Suggest* s = &w->omni.s[i];
    Rect row   = chrome_rect(w, (HitId){H_SUG, i});
    bool on    = i == w->omni.sel,
         web   = s->kind == SUG_KEPT || (s->kind != SUG_SEARCH && s->kind < SUG_CMD);
    bool big   = !rect_empty(w->g.card);
    Color fg = on ? t->on_accent : t->text, sub = on ? t->on_dim : t->dim;
    if (on)
        ui_rrect(c, row, 8, t->fill);
    else
        paint_hot(w, c, t, row, 8, H_SUG, i);
    f32 cy = row.y + row.h / 2, icon = row.x + (big ? 22 : 13), x = icon + (big ? 23 : 14);
    const Surface* fav = web ? profile_icon(&app.prof, str_c(s->url)) : NULL;
    if (fav)
        site_icon(c, t, fav, str_c(s->url), icon, cy, 16);
    else
        ui_icon(c, s->kind == SUG_CMD ? command_look(s->tab)->icon : ic[s->kind], icon, cy, 14.5f,
                on                                               ? fg
                : s->kind == SUG_BOOKMARK || s->kind == SUG_KEPT ? t->mark
                                                                 : t->dim);
    f32 right = row.x + row.w - 12;
    Str hint  = s->kind == SUG_TAB   ? w->bar == BAR_SPLIT ? S("Open Beside") : S("Switch to Tab")
                : s->kind == SUG_CMD ? str_c(command_keys(s->tab))
                : s->kind == SUG_SITE && !*s->url               ? S("Tab")
                : s->kind == SUG_FOLDER && w->bar != BAR_FOLDER ? S("Go to Folder")
                                                                : S("");
    if (hint.n) {
        f32 hw = ui_text_w(hint, T_SMALL);
        ui_text(c, (Rect){right - hw, row.y, hw + 1, row.h}, hint, T_SMALL, sub, TX_CLIP);
        right -= hw + 14;
    }
    Buf note = {0};
    Str title;
    suggestion_text(s, &title, &note);
    f32 tw = ui_text(c, (Rect){x, row.y, (right - x) * (note.n ? .62f : 1), row.h},
                     str_sub(title, 0, 300), T_BODY, fg, TX_FADE);
    if (note.n)
        ui_text(c, (Rect){x + tw + 12, row.y, right - x - tw - 12, row.h},
                str_sub(buf_str(&note), 0, 400), T_SMALL, sub, TX_FADE);
    buf_free(&note);
}

/**
 * Draw the suggestions; what they stand on is there already.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void paint_suggestions(Win* w, Canvas* c, const Theme* t) {
    for (int i = 0; i < w->omni.n; i++)
        paint_suggestion(w, c, t, i);
}

/**
 * Append a number of bytes as text, such as "1.2 MB".
 * @param b (Buf*)
 * @param n (i64)
 * @return (void)
 */
void size_text(Buf* b, i64 n) {
    if (n < 1000)
        buf_printf(b, trn((u64)MAX(n, 0), "%d byte", "%d bytes"), (int)n);
    else if (n < 1000000)
        buf_printf(b, "%.0f KB", (f64)n / 1e3);
    else if (n < 1000000000)
        buf_printf(b, "%.1f MB", (f64)n / 1e6);
    else
        buf_printf(b, "%.2f GB", (f64)n / 1e9);
}

/**
 * Draw how far a download is: a bar for each part of the file that has come.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param d (const Download*)
 * @return (void)
 */
static void paint_dl_bar(Canvas* c, const Theme* t, Rect r, const Download* d) {
    DlBar part[DL_BARS] = {{0, .3f}};
    int n               = d->total > 0 ? ranges_bars(d, part) : 1;
    ui_rrect(c, r, r.h / 2, col_a(t->text, .13f));
    for (int i = 0; i < n; i++) {
        f32 x = r.x + r.w * part[i].from, e = r.x + r.w * part[i].to;
        ui_rrect(c, (Rect){MIN(x, r.x + r.w - r.h), r.y, MAX(r.h, e - x), r.h}, r.h / 2, t->accent);
    }
}

/**
 * Draw the panel with the latest downloads.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_dl_panel(Win* w, Canvas* c, const Theme* t) {
    Rect r = w->g.dlp;
    paint_card(c, t, r, 11, 1 / w->dpr);
    int rows = dl_rows(w, NULL);
    ui_text(c, (Rect){r.x + 16, r.y, 160, 42}, S("Downloads"), T_BOLD, t->text, TX_FADE);
    paint_hot(w, c, t, w->g.dl_all, 6, H_DL_ALL, 0);
    ui_text(c, w->g.dl_all, S("Show all"), (TextStyle){12, 400, false}, t->link, TX_CENTER);
    for (int k = 0; k < rows; k++) {
        int ix      = (int)app.prof.dls.n - 1 - k;
        Download* d = app.prof.dls.p[ix];
        if (dl_asks(d)) {
            paint_held(w, c, t, ix);
            continue;
        }
        Rect row = dl_rect(w, (HitId){H_DL_ROW, ix});
        f32 cy   = row.y + row.h / 2;
        f32 lit =
            glow_of(w, H_DL_ROW, ix) + glow_of(w, H_DL_ACTION, ix) + glow_of(w, H_DL_PAUSE, ix);
        if (lit > 0)
            ui_rrect(c, row, 7, col_a(t->hover, MIN(1, lit)));
        const char* nm = strrchr(d->path, '/');
        nm             = nm ? nm + 1 : d->path;
        Buf b          = {0};
        Color sub      = t->dim;
        ui_icon(c, IC_FILE, row.x + 21, cy, 21, d->state == DL_DONE ? t->text : t->dim);
        switch (d->state) {
        case DL_ACTIVE:
            dl_progress(d, &b);
            break;
        case DL_DONE:
            size_text(&b, d->got);
            break;
        case DL_FAILED:
            buf_puts(&b, tr_text(S("Failed")));
            if (d->err) {
                buf_puts(&b, S(": "));
                buf_puts(&b, str_sub(str_c(d->err), 0, 80));
            }
            sub = t->bad;
            break;
        default:
            buf_puts(&b, tr_text(S("Canceled")));
        }
        Rect pause = dl_rect(w, (HitId){H_DL_PAUSE, ix});
        f32 tx = row.x + 42, tw = row.w - 42 - 40 - pause.w;
        ui_text(c, (Rect){tx, row.y + (d->state == DL_ACTIVE ? 3 : 7), tw, 18}, str_c(nm), T_BODY,
                t->text, TX_FADE);
        if (d->state == DL_ACTIVE) {
            paint_dl_bar(c, t, (Rect){tx, row.y + 26, tw, 3}, d);
            ui_text(c, (Rect){tx, row.y + 32, tw, 16}, buf_str(&b), (TextStyle){11, 400, false},
                    sub, TX_FADE);
        } else
            ui_text(c, (Rect){tx, row.y + 25, tw, 18}, buf_str(&b), T_SMALL, sub, TX_FADE);
        if (!rect_empty(pause))
            button(w, c, t, H_DL_PAUSE, pause, IC_PAUSE, true, 12);
        Rect a = dl_rect(w, (HitId){H_DL_ACTION, ix});
        paint_hot(w, c, t, a, 7, H_DL_ACTION, ix);
        ui_icon(c,
                d->state == DL_ACTIVE ? IC_CLOSE
                : d->state == DL_DONE ? IC_FOLDER
                                      : IC_RELOAD,
                a.x + 14, cy, 15, t->dim);
        buf_free(&b);
    }
}

/**
 * Draw the find bar with the number of matches.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param now (f64)
 * @return (void)
 */
static void paint_find(Win* w, Canvas* c, const Theme* t, f64 now) {
    Rect r = w->g.find;
    paint_card(c, t, r, 11, 1 / w->dpr);
    bool foc = w->focus == FOCUS_FIND, seeks = !w->find_n && w->find_busy,
         none = w->find.text.n && !w->find_n && !seeks;
    ui_icon(c, IC_SEARCH, r.x + 20, r.y + 20, 14, t->dim);
    Buf b = {0};
    if (w->find.text.n) {
        if (none)
            buf_puts(&b, tr_text(S("No matches")));
        else if (seeks)
            buf_puts(&b, tr_text(S("Searching\xE2\x80\xA6")));
        else
            buf_printf(&b, tr("%d of %d"), w->find_i, w->find_n);
    }
    f32 cw   = ui_text_w(buf_str(&b), T_SMALL);
    Rect box = w->g.find_text;
    box.w -= cw + 8;
    paint_text_field(w, c, t, &w->find, box, foc, "Find on page", now);
    ui_text(c, (Rect){box.x + box.w + 4, r.y, cw + 2, r.h}, buf_str(&b), T_SMALL,
            none ? t->bad : t->dim, TX_CLIP);
    buf_free(&b);
    Paint p = paint_color(col_a(t->text, .13f));
    canvas_fill_rect(c, (Rect){w->g.find_prev.x - 3, r.y + 10, 1 / w->dpr, 20}, &p);
    button(w, c, t, H_FIND_PREV, w->g.find_prev, IC_UP, w->find_n > 0, 15);
    button(w, c, t, H_FIND_NEXT, w->g.find_next, IC_DOWN, w->find_n > 0, 15);
    button(w, c, t, H_FIND_CLOSE, w->g.find_close, IC_CLOSE, true, 14.5f);
}

/**
 * Draw the empty bubble of a status or tooltip.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @return (void)
 */
void paint_bubble_box(Win* w, Canvas* c, const Theme* t, Rect r) {
    ui_shadow(c, r, 7, 1, 2.5f, col_a(t->shadow, .8f));
    ui_rrect(c, r, 7, t->card);
    ui_border(c, r, 7, 1 / w->dpr, t->card_edge);
}

/**
 * Draw a small bubble with one line of text, as for status and tooltips.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect)
 * @param s (Str)
 * @return (void)
 */
static void paint_bubble(Win* w, Canvas* c, const Theme* t, Rect r, Str s) {
    paint_bubble_box(w, c, t, r);
    ptrdiff_t gap = s.n > 4 ? (ptrdiff_t)s.n - 1 : 0;
    while (gap > 0 && !str_starts(str_sub(s, (size_t)gap, s.n), S(TIP_GAP)))
        gap--;
    Rect in_ = {r.x + 9, r.y, r.w - 18, r.h};
    if (gap > 0) {
        Str keys = str_sub(s, (size_t)gap + sizeof TIP_GAP - 1, s.n);
        f32 kw   = ui_text(c, in_, keys, T_SMALL, t->dim, TX_RIGHT);
        s        = str_sub(s, 0, (size_t)gap);
        in_.w -= kw + 10;
    }
    ui_text(c, in_, s, T_SMALL, t->text, TX_FADE);
}

/**
 * Draw the progress of the page over it while the sidebar with the address is hidden.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_edge_progress(Win* w, Canvas* c, const Theme* t) {
    Tab* tab = bar_tab(w);
    Rect a   = w->g.area;
    ui_rrect(c, (Rect){a.x + 8, a.y - PAGE_GAP + 2, (a.w - 16) * tab->bar, 2.5f}, 1.25f,
             col_a(t->accent, tab->bar_a));
}

/**
 * Draw the card that is open: only one is at a time, but the downloads may lie on that of the start
 * page.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param now (f64)
 * @return (void)
 */
static void paint_popup(Win* w, Canvas* c, const Theme* t, f64 now) {
    if (w->sw.shown)
        switch_paint(w, c, t);
    else if (!rect_empty(w->g.card)) {
        paint_command_card(w, c, t, now);
        if (!rect_empty(w->g.dlp))
            paint_dl_panel(w, c, t);
    } else if (!rect_empty(w->g.sug)) {
        paint_card(c, t, w->g.sug, 11, 1 / w->dpr);
        paint_suggestions(w, c, t);
    } else if (!rect_empty(w->g.dlp))
        paint_dl_panel(w, c, t);
    else if (!rect_empty(w->g.site))
        site_paint(w, c, t);
    else if (!rect_empty(w->g.permit))
        permit_paint(w, c, t);
    else if (!rect_empty(w->g.agent[AG_CARD]))
        agents_paint_card(w, c, t);
    else
        kept_paint(w, c, t, now);
}

/**
 * Paint what is above all: where a dragged page would go, the picture of a tab, or a tooltip.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_tip(Win* w, Canvas* c, const Theme* t) {
    if (!rect_empty(w->g.drop)) {
        panes_paint_landing(w, c, t);
        return;
    }
    if (w->sw.preview) {
        preview_paint(w, c, t);
        return;
    }
    if (pagetip_text(w).n && !w->panes.out) {
        if (!rect_empty(w->g.tip))
            pagetip_paint(w, c, t);
        return;
    }
    Buf b         = {0};
    const char* s = rect_empty(w->g.tip) ? NULL : chrome_tip(w, &b);
    if (s)
        paint_bubble(w, c, t, w->g.tip, str_c(s));
    buf_free(&b);
}

/**
 * Paint a layer that is one card or the bar of one pane.
 * @param w (Win*)
 * @param l (LayerId)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_own_layer(Win* w, LayerId l, Canvas* c, const Theme* t) {
    if (l == L_BOOST)
        boost_paint(w, c, t);
    else if (l == L_PHONE)
        phone_paint(w, c);
    else if (l == L_PICTURE)
        picture_paint(w, c, t);
    else if (l == L_AGENT)
        agents_paint_sign(w, c, t);
    else if (l == L_LOGIN)
        login_paint(w, c, t);
    else if (l == L_PASSKEY)
        passkey_paint(w, c, t);
    else if (l == L_STUCK)
        stuck_paint(w, c, t);
    else if (l <= L_BAR_LAST)
        panes_paint_bar(w, c, l - L_BAR1);
}

/**
 * Paint the sidebar, the bar, or what is there while they are out of sight.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param now (f64)
 * @return (void)
 */
static void paint_frame(Win* w, Canvas* c, const Theme* t, f64 now) {
    private_paint_top(w, c);
    if (!rect_empty(w->g.strip))
        fullpage_paint(w, c);
    else if (w->quick)
        quick_paint(w, c, now);
    else if (w->g.chrome_h > 0)
        paint_bar(w, c, now);
    else if (side_docked(w) || (win_side(w) && w->side_a > 0))
        side_paint(w, c, now);
    else
        paint_edge_progress(w, c, t);
}

/**
 * Paint a layer other than L_PAGE; c already maps window points.
 * @param w (Win*)
 * @param l (LayerId)
 * @param c (Canvas*)
 * @return (void)
 */
void chrome_paint(Win* w, LayerId l, Canvas* c) {
    f64 now = now_ms();
    Theme t = ui_theme(w->dark, true, app.accent);
    switch (l) {
    case L_LIT:
        dev_overlay_paint(w, c, &t);
        break;
    case L_INSPECT:
        inspect_paint(w, c, &t, now);
        break;
    case L_CHROME:
        paint_frame(w, c, &t, now);
        break;
    case L_CAPTION:
        caption_paint(w, c);
        break;
    case L_POPUP:
        paint_popup(w, c, &t, now);
        break;
    case L_FIND:
        if (w->find_open)
            paint_find(w, c, &t, now);
        break;
    case L_STATUS:
        if (!rect_empty(w->g.status))
            paint_bubble(w, c, &t, w->g.status, str_sub(str_c(noted(w)->status), 0, 600));
        break;
    case L_PEEK:
        if (w->peek)
            paint_peek(w, c, &t);
        else if (panes_lit(w) >= 0)
            panes_paint_divider(w, c, &t, panes_lit(w));
        break;
    case L_TOAST:
        if (!rect_empty(w->g.toast))
            paint_toast(w, c, &t);
        break;
    case L_TIP:
        paint_tip(w, c, &t);
        break;
    default:
        paint_own_layer(w, l, c, &t);
        break;
    }
    if (access_layer(w) == l) {
        if (l <= L_CHROME && l != L_PEEK)
            t = chrome_theme(w);
        access_paint(w, l, c, &t);
    }
}
