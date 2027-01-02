#include "keep_ui.h"
#include "inspect.h"
#include "agents.h"
#include "picture.h"
#include "access.h"
#include "os.h"
#include "kit.h"
#include "palette.h"
#include "pick.h"
#include "live.h"
#include "marks.h"
#include "searches.h"
#include "passkey_ask.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    G_WINDOW,
    G_SIDE,
    G_BAR,
    G_PINS,
    G_TABS,
    G_SPACES,
    G_CARD,
    G_ROWS,
    G_FIND,
    G_DOWNLOADS,
    G_PEEK,
    G_TOAST,
    G_SWITCH,
    G_SITE,
    G_BOOST,
    G_FAVS,
    G_PERMIT,
    G_LOGIN,
    G_PASSKEY,
    G_PICTURE,
    G_INSPECT,
    G_AGENT,
    G_KEPT,
    G_PANE,
    G__N = G_PANE + PANE_MAX
} Group;

#define G_(g) (256 + (g))
#define PARTS_MAX 25

static const u16 parts[G__N][PARTS_MAX] = {
    [G_WINDOW] = {G_(G_SWITCH), G_(G_PASSKEY), G_(G_PICTURE), G_(G_LOGIN),     G_(G_SITE),
                  G_(G_PERMIT), G_(G_SIDE),    G_(G_TABS),    G_(G_BAR),       G_(G_CARD),
                  G_(G_ROWS),   G_(G_FIND),    G_(G_BOOST),   G_(G_DOWNLOADS), G_(G_PEEK),
                  G_(G_TOAST),  H_CAPTION,     H_SPLIT_BAR,   H_FULL_LEAVE,    H_PAGE2,
                  G_(G_AGENT),  G_(G_KEPT),    H_PAGE,        G_(G_INSPECT)},
    [G_SIDE]   = {H_MENU,      H_SIDE_TOGGLE, H_BACK,      H_FORWARD,  H_RELOAD,   H_SECURITY,
                  H_PILL,      H_PERMIT_ICON, H_READER,    H_STAR,     H_SHIELD,   H_EXT,
                  G_(G_FAVS),  G_(G_PINS),    H_TIDY,      H_NEW_TAB,  G_(G_TABS), H_PLAYER,
                  H_DOWNLOADS, G_(G_SPACES),  H_SPACE_ADD, H_SIDE_EDGE},
    [G_BAR]  = {H_NEW_TAB, H_BACK, H_FORWARD, H_RELOAD, H_SECURITY, H_ADDR, H_PERMIT_ICON, H_READER,
                H_STAR, H_SHIELD, H_EXT, H_DOWNLOADS, H_MENU, H_MARK, H_MARK_MORE, H_KEEP,
                H_KEEP_MENU},
    [G_PINS] = {H_TAB, H_FOLDER_NAME},
    [G_TABS] = {H_TAB},
    [G_SPACES]    = {H_SPACE},
    [G_CARD]      = {H_ADDR, G_(G_ROWS)},
    [G_ROWS]      = {H_SUG},
    [G_FIND]      = {H_FIND_FIELD, H_FIND_PREV, H_FIND_NEXT, H_FIND_CLOSE},
    [G_DOWNLOADS] = {H_DL_ALL, H_DL_ROW},
    [G_PEEK]      = {H_PEEK_OPEN, H_PEEK_SPLIT, H_PEEK_CLOSE},
    [G_TOAST]     = {H_TOAST, H_TOAST_ACT},
    [G_SWITCH]    = {H_SWITCH},
    [G_SITE]      = {H_SITE},
    [G_BOOST]     = {H_BOOST_ACT},
    [G_FAVS]      = {H_TAB},
    [G_PERMIT]    = {H_PERMIT},
    [G_LOGIN]     = {H_LOGIN},
    [G_PASSKEY]   = {H_PASSKEY},
    [G_PICTURE]   = {H_PICTURE},
    [G_AGENT]     = {H_AGENT},
    [G_KEPT]      = {H_KEPT},
    [G_INSPECT]   = {H_INSPECT}};

/**
 * Tell whether the sidebar is on screen, docked or floating.
 * @param w (const Win*)
 * @return (bool)
 */
static bool side_seen(const Win* w) {
    return win_side(w) && (side_docked(w) || w->side_open || w->side_a > 0);
}

/**
 * Tell whether the tabs along the top and the bar are on screen.
 * @param w (const Win*)
 * @return (bool)
 */
static bool bar_seen(const Win* w) { return !win_side(w) && (!w->bare.on || w->side_open); }

/**
 * Tell whether the card about the site or one that wants an answer is there now.
 * @param w (Win*)
 * @param g (int)
 * @return (bool)
 */
static bool asks(Win* w, int g) {
    const Rect r = g == G_PERMIT    ? w->g.permit
                   : g == G_SITE    ? w->g.site
                   : g == G_LOGIN   ? login_rect(w, LC_NONE)
                   : g == G_PASSKEY ? passkey_rect(w, PKC_NONE)
                                    : picture_rect(w, PC_BAR);
    return (g != G_PERMIT || w->permit.on) && (g != G_SITE || w->focus == FOCUS_SITE) &&
           !rect_empty(r);
}

/**
 * Tell whether a panel above the page, or the bar of a page in a view, is there now.
 * @param w (Win*)
 * @param g (int)
 * @return (bool)
 */
static bool panel_shown(Win* w, int g) {
    if (g >= G_PANE)
        return !w->peek && g - G_PANE < w->g.panes.npanes;
    return !rect_empty(g == G_FIND        ? w->g.find
                       : g == G_DOWNLOADS ? w->g.dlp
                       : g == G_BOOST     ? w->g.boost
                       : g == G_INSPECT   ? inspect_rect(w, 0)
                       : g == G_KEPT      ? kept_rect(w, KC_CARD)
                       : g == G_AGENT     ? rect_union(w->g.agent[AG_CARD], w->g.agent[AG_SIGN])
                                          : w->g.toast);
}

/**
 * Tell whether a group is there now.
 * @param w (Win*)
 * @param g (int)
 * @param parent (int) the group that asks
 * @return (bool)
 */
static bool group_shown(Win* w, int g, int parent) {
    bool side = win_side(w), card = !rect_empty(w->g.card);
    switch (g) {
    case G_SIDE:
        return side;
    case G_BAR:
        return bar_seen(w);
    case G_FAVS:
        return side && favs_count(w, true) > 0;
    case G_PINS:
        return tabs_count(w, true) > 0 || folders_here(w);
    case G_TABS:
        return !w->quick && (parent == G_SIDE ? side : bar_seen(w)) &&
               (!side || tabs_count(w, false) > 0);
    case G_SPACES:
        return w->g.ndots > 0;
    case G_CARD:
        return card;
    case G_ROWS:
        return !rect_empty(w->g.sug) && card == (parent == G_CARD);
    case G_PEEK:
        return w->peek != NULL;
    case G_SWITCH:
        return w->sw.shown;
    case G_SITE:
    case G_PERMIT:
    case G_LOGIN:
    case G_PASSKEY:
    case G_PICTURE:
        return asks(w, g);
    default:
        return panel_shown(w, g);
    }
}

/**
 * Append the tabs of a group with their folders, those that are scrolled out of sight included.
 * @param w (Win*)
 * @param g (int) G_FAVS, G_PINS or G_TABS
 * @param out (HitIds*)
 * @return (void)
 */
static void add_tabs(Win* w, int g, HitIds* out) {
    if (g == G_PINS || g == G_FAVS) {
        if (g == G_PINS)
            folders_rows(w, out);
        else
            favs_rows(w, out);
        return;
    }
    for (int i = 0; i < (int)w->tabs.n; i++) {
        const Tab* t = w->tabs.p[i];
        if (tab_shown(w, t) && (!win_side(w) || !t->pinned))
            vec_push(out, (HitId){H_TAB, i});
    }
}

/**
 * Append the controls of a kind other than tabs that are on screen, with a row of the panel of
 * downloads its buttons.
 * @param w (Win*)
 * @param kind (u8)
 * @param out (HitIds*)
 * @return (void)
 */
void access_list(Win* w, u8 kind, HitIds* out) {
    static const u8 row[] = {H_DL_ROW, H_DL_PAUSE, H_DL_ACTION, H_DL_DELETE, H_DL_KEEP};
    if (kind == H_DL_ROW) {
        for (int i = (int)app.prof.dls.n - 1; i >= 0; i--)
            for (size_t k = 0; k < ARRAY_LEN(row); k++)
                if (!rect_empty(chrome_rect(w, (HitId){row[k], i})))
                    vec_push(out, (HitId){row[k], i});
        return;
    }
    int n = kind == H_SPACE       ? w->g.ndots
            : kind == H_MARK      ? w->g.marks_shown
            : kind == H_SUG       ? palette_on(w) ? (int)w->palette->list.rows.n : w->omni.n
            : kind == H_SWITCH    ? w->sw.n
            : kind == H_SITE      ? SITE__N
            : kind == H_BOOST_ACT ? BC__N
            : kind == H_PERMIT    ? PERMIT__N
            : kind == H_EXT       ? EXT_BUTTONS + 1
            : kind == H_CAPTION   ? CAPTION_N
            : kind == H_LOGIN     ? LC__N
            : kind == H_PICTURE   ? PC__N
            : kind == H_AGENT     ? AG__N
            : kind == H_KEPT      ? KC__N
            : kind == H_SPLIT_BAR ? w->g.panes.nbars
            : kind == H_PASSKEY   ? PKC__N
            : kind == H_INSPECT   ? IN__N
                                  : 1;
    for (int i = kind == H_INSPECT ? IN_PICK : 0; i < n; i++)
        if (!rect_empty(chrome_rect(w, (HitId){kind, i})))
            vec_push(out, (HitId){kind, i});
}

/**
 * Append the controls that the bar of a pane has room for.
 * @param w (Win*)
 * @param pane (int)
 * @param out (HitIds*)
 * @return (void)
 */
void access_bar(Win* w, int pane, HitIds* out) {
    for (int i = pane * PP__N; i < (pane + 1) * PP__N; i++)
        if (!rect_empty(panes_rect(&w->g, i)))
            vec_push(out, (HitId){H_PANE, i});
}

/**
 * Append the pages of a view in the order of their panes, each after its bar; of a view behind a
 * preview only the page that had the input.
 * @param w (Win*)
 * @param out (HitIds*)
 * @return (void)
 */
static void add_pages(Win* w, HitIds* out) {
    int on = split_pane(win_base(w));
    if (w->peek)
        vec_push(out, (HitId){H_PAGE2, on});
    for (int i = 0; !w->peek && i < w->g.panes.npanes; i++) {
        vec_push(out, (HitId){H_GROUP, G_PANE + i});
        vec_push(out, i == on ? (HitId){H_PAGE, 0} : (HitId){H_PAGE2, i});
    }
}

/**
 * Tell whether a part of a group is in another one at the moment: the address field, while the card
 * in the middle of the window has it.
 * @param w (const Win*)
 * @param g (int)
 * @param part (int)
 * @return (bool)
 */
static bool elsewhere(const Win* w, int g, int part) {
    return g == G_BAR && part == H_ADDR && !rect_empty(w->g.card);
}

/**
 * Append what a phone has in place of the other bars: its buttons, and the way out of the sidebar.
 * @param w (Win*)
 * @param out (HitIds*)
 * @return (void)
 */
static void add_phone(Win* w, HitIds* out) {
    if (!win_phone(w))
        return;
    if (w->side_open)
        vec_push(out, (HitId){H_PHONE, PH_BESIDE});
    for (int i = PH_BACK; i < PH__N && !rect_empty(w->g.phone); i++)
        vec_push(out, (HitId){H_PHONE, i});
}

/**
 * Append the children of a group, or of the window, in reading order.
 * @param w (Win*) with tabs
 * @param h (HitId) H_NONE for the window
 * @param out (HitIds*)
 * @return (void)
 */
void ax_kids(Win* w, HitId h, HitIds* out) {
    int g = h.kind == H_GROUP ? h.i : G_WINDOW;
    if (h.kind && h.kind != H_GROUP)
        return;
    if (g == G_WINDOW && win_side(w) && !side_seen(w) && !win_phone(w))
        vec_push(out, (HitId){H_SIDE_EDGE, 0});
    if (g >= G_PANE)
        access_bar(w, g - G_PANE, out);
    for (int k = 0; k < PARTS_MAX && parts[g][k]; k++) {
        int part = parts[g][k];
        if (elsewhere(w, g, part))
            continue;
        if (part == H_TAB)
            add_tabs(w, g, out);
        else if (part == H_PAGE2)
            add_pages(w, out);
        else if (part == H_PAGE && !w->peek && w->g.panes.npanes)
            continue;
        else if (part < G_(0))
            access_list(w, (u8)part, out);
        else if (group_shown(w, part - G_(0), g) && (part != G_(G_SIDE) || side_seen(w)))
            vec_push(out, (HitId){H_GROUP, part - G_(0)});
    }
    if (g == G_WINDOW)
        add_phone(w, out);
}

/**
 * Return the group that a control or a group is in.
 * @param w (Win*)
 * @param h (HitId)
 * @return (HitId) kind H_NONE for the window
 */
HitId ax_parent_of(Win* w, HitId h) {
    if (h.kind == H_SIDE_EDGE && !side_seen(w))
        return (HitId){0, 0};
    if (h.kind == H_TAB && (size_t)h.i < w->tabs.n)
        return (HitId){H_GROUP, !win_side(w)             ? G_TABS
                                : w->tabs.p[h.i]->fav    ? G_FAVS
                                : w->tabs.p[h.i]->pinned ? G_PINS
                                                         : G_TABS};
    if (h.kind == H_FOLDER)
        return (HitId){H_GROUP, G_PINS};
    if (h.kind == H_PANE)
        return (HitId){H_GROUP, G_PANE + h.i / PP__N};
    int part = h.kind == H_GROUP ? G_(h.i) : dl_part(h.kind) ? H_DL_ROW : h.kind;
    for (int g = 0; g < G__N; g++)
        for (int k = 0; k < PARTS_MAX && parts[g][k]; k++)
            if (parts[g][k] == part && !elsewhere(w, g, part) &&
                (g == G_WINDOW || group_shown(w, g, G_WINDOW) || group_shown(w, g, G_CARD)) &&
                (part < G_(0) || group_shown(w, h.i, g)))
                return g == G_WINDOW ? (HitId){0, 0} : (HitId){H_GROUP, g};
    return (HitId){0, 0};
}

/**
 * Return the smallest rect around two, of which one may be empty.
 * @param a (Rect)
 * @param b (Rect)
 * @return (Rect)
 */
static Rect join(Rect a, Rect b) {
    if (rect_empty(a) || rect_empty(b))
        return rect_empty(a) ? b : a;
    f32 x = MIN(a.x, b.x), y = MIN(a.y, b.y);
    return (Rect){x, y, MAX(a.x + a.w, b.x + b.w) - x, MAX(a.y + a.h, b.y + b.h) - y};
}

/**
 * Return where a control or a group is, in window points.
 * @param w (Win*)
 * @param h (HitId)
 * @return (Rect)
 */
Rect ax_rect(Win* w, HitId h) {
    Rect r = {0};
    if (h.kind != H_GROUP) {
        r = chrome_rect(w, h);
        if (h.kind == H_TAB && rect_empty(r) && (size_t)h.i < w->tabs.n) {
            const Tab* t = w->tabs.p[h.i];
            r            = (Rect){w->g.side.x + t->tx, t->ty, t->tw, SIDE_ROW};
        }
        if (h.kind == H_FOLDER && rect_empty(r))
            r = folder_rect(w, h.i);
        return r;
    }
    HitIds v = {0};
    ax_kids(w, h, &v);
    for (size_t i = 0; i < v.n; i++)
        r = join(r, v.p[i].kind == H_GROUP ? ax_rect(w, v.p[i]) : chrome_rect(w, v.p[i]));
    if (rect_empty(r) && v.n)
        r = ax_rect(w, v.p[0]);
    vec_free(&v);
    return r;
}

/**
 * Return where the edge of the sidebar is.
 * @param w (Win*)
 * @param h (HitId)
 * @return (Rect) empty when it is not shown
 */
Rect access_rect(Win* w, HitId h) {
    const Geom* g = &w->g;
    if (h.kind == H_SIDE_EDGE && win_side(w))
        return side_seen(w) ? (Rect){g->side.x + g->side.w - 3, 0, 6, g->side.h}
                            : (Rect){0, 0, PAGE_GAP, w->h};
    return (Rect){0};
}

/**
 * Return the role of a control of the card about a password.
 * @param i (int) a LoginControl
 * @return (const char*)
 */
static const char* login_role(int i) {
    return i == LC_NONE                     ? "AXStaticText"
           : i < LC_MORE || i >= LC_PASSKEY ? "AXMenuItem"
           : i == LC_WHO                    ? "AXMenuButton"
                                            : "AXButton";
}

/**
 * Return the role of a control of the card for passkeys.
 * @param i (int) PKC_*
 * @return (const char*)
 */
static const char* passkey_role(int i) {
    return i == PKC_NONE  ? "AXStaticText"
           : i < PKC_PIN  ? "AXMenuItem"
           : i == PKC_PIN ? "AXTextField"
                          : "AXButton";
}

/**
 * Return the role of a control on the bar for pictures, on the card about the look of a site or
 * on those of an agent and of the developer tools, or of a plain button.
 * @param h (HitId)
 * @return (const char*)
 */
static const char* card_role(HitId h) {
    if (h.kind == H_AGENT)
        return agents_role(h.i);
    if (h.kind == H_INSPECT)
        return inspect_typing(h.i) ? "AXTextField" : "AXButton";
    if (h.kind == H_TOAST || (h.kind == H_PICTURE && h.i == PC_BAR))
        return "AXStaticText";
    if (h.kind == H_BOOST_ACT && h.i == BC_DARK)
        return "AXCheckBox";
    const bool choice = h.kind == H_PICTURE || h.kind == H_BOOST_ACT;
    return choice && ax_has_state(h) ? "AXRadioButton" : "AXButton";
}

/**
 * Return the role of a control on the card about the site.
 * @param item (int) SiteItem
 * @return (const char*)
 */
static const char* site_role(int item) {
    return item == SITE_CARD                           ? "AXStaticText"
           : item == SITE_BLOCK || item == SITE_FOLLOW ? "AXCheckBox"
           : item == SITE_LINKS                        ? "AXMenuButton"
                                                       : "AXButton";
}

/**
 * Return the role of a group.
 * @param i (int)
 * @return (const char*)
 */
static const char* group_role(int i) {
    static const char* const groups[G__N] = {[G_BAR] = "AXToolbar",       [G_PINS] = "AXTabGroup",
                                             [G_TABS] = "AXTabGroup",     [G_FAVS] = "AXTabGroup",
                                             [G_SPACES] = "AXRadioGroup", [G_ROWS] = "AXList",
                                             [G_SWITCH] = "AXList"};
    return groups[i] ? groups[i] : "AXGroup";
}

/**
 * Return the role of the page: a button that brings it here when it is in another window.
 * @param w (Win*)
 * @return (const char*)
 */
static const char* page_role(Win* w) {
    return win_tab(w) && win_tab(w)->away ? "AXButton" : "AXWebArea";
}

/**
 * Return the role of a control or a group by its AppKit name.
 * @param w (Win*)
 * @param h (HitId)
 * @return (const char*)
 */
const char* ax_role_of(Win* w, HitId h) {
    switch (h.kind) {
    case H_GROUP:
        return group_role(h.i);
    case H_TAB:
    case H_SPACE:
        return "AXRadioButton";
    case H_ADDR:
    case H_FIND_FIELD:
    case H_FOLDER_NAME:
        return "AXTextField";
    case H_FOLDER:
        return "AXDisclosureTriangle";
    case H_PAGE:
        return page_role(w);
    case H_SUG:
    case H_SWITCH:
        return "AXMenuItem";
    case H_MARK_MORE:
    case H_MENU:
    case H_KEEP_MENU:
        return "AXMenuButton";
    case H_LOGIN:
        return login_role(h.i);
    case H_PASSKEY:
        return passkey_role(h.i);
    case H_SITE:
        return site_role(h.i);
    case H_PERMIT:
        return permit_role(h.i);
    case H_KEPT:
        return kept_role(h.i);
    case H_SPLIT_BAR:
        return "AXSplitter";
    case H_SIDE_EDGE:
        return side_seen(w) ? "AXSplitter" : "AXButton";
    default:
        return card_role(h);
    }
}

/**
 * Append the name of a tab, and what the drawing says about it.
 * @param t (const Tab*)
 * @param b (Buf*)
 * @return (void)
 */
static void name_tab(const Tab* t, Buf* b) {
    buf_puts(b, str_cut(tab_label(t), 160));
    if (t->permits && t->permits->recording)
        buf_puts(b, tr_text(S(", recording")));
    if (t->loading)
        buf_puts(b, tr_text(S(", loading")));
    else if (t->failed)
        buf_puts(b, tr_text(S(", did not load")));
    else if (tab_off(t))
        buf_puts(b, tr_text(S(", not open")));
    else if (!tab_awake(t))
        buf_puts(b, tr_text(S(", asleep")));
    else if (t->away == AWAY_SHOWN)
        buf_puts(b, tr_text(S(", in another window")));
    fav_note(t, b);
    live_tab_label(t, b);
    if (t->folder && (!t->win || win_side(t->win))) {
        buf_puts(b, tr_text(S(", in ")));
        buf_puts(b, str_c(t->folder->name));
        if (t->folder->up)
            buf_printf(b, tr(", level %d"), t->folder->level + 2);
    }
    bool first = true;
    for (int i = 0; i < split_count(t); i++) {
        const Tab* m = split_tab(t, i);
        if (m == t)
            continue;
        buf_puts(b, first ? tr_text(S(", beside ")) : tr_text(S(" and ")));
        buf_puts(b, str_cut(tab_label(m), 80));
        first = false;
    }
}

/**
 * Return how many folders a tab or a folder in the sidebar is in.
 * @param w (const Win*)
 * @param h (HitId)
 * @return (int)
 */
int ax_depth(const Win* w, HitId h) {
    if (row_id(w, h) < 0 || !win_side(w))
        return 0;
    const Folder* up = h.kind == H_TAB ? w->tabs.p[h.i]->folder : w->folders.list.p[h.i]->up;
    return up ? up->level + 1 : 0;
}

/**
 * Append the name of a row below the address field: what it leads to and what it does.
 * @param w (Win*)
 * @param i (int)
 * @param b (Buf*)
 * @return (void)
 */
static void name_row(Win* w, int i, Buf* b) {
    if (palette_on(w)) {
        palette_name(w, i, b);
        return;
    }
    if (i >= w->omni.n)
        return;
    const Suggest* s = &w->omni.s[i];
    buf_puts(b, str_cut(str_c(s->title), 200));
    switch (s->kind) {
    case SUG_SEARCH:
        buf_printf(b, tr(", search with %s"), engine_name(app.prof.set.engine));
        break;
    case SUG_CMD:
        buf_puts(b, tr_text(S(", command")));
        break;
    case SUG_SITE:
        buf_printf(b, tr(", search %s"), engine_name(s->tab));
        break;
    case SUG_FOLDER:
        buf_puts(b, s->tab > 0 ? tr_text(S(", folder")) : S(""));
        buf_puts(b, folder_note(s).n ? tr_text(S(" in ")) : S(""));
        buf_puts(b, folder_note(s));
        buf_puts(b,
                 w->bar == BAR_FOLDER ? tr_text(S(", move there")) : tr_text(S(", go to folder")));
        break;
    case SUG_TAB:
        buf_puts(b, w->bar == BAR_SPLIT ? tr_text(S(", open tab, show beside this"))
                                        : tr_text(S(", switch to tab")));
        break;
    case SUG_KEPT:
        buf_puts(b, tr_text(S(", kept page, ")));
        buf_puts(b, str_c(s->note ? s->note : s->url));
        break;
    default:
        buf_puts(b, s->kind == SUG_BOOKMARK ? tr_text(S(", bookmark, ")) : S(", "));
        buf_puts(b, str_cut(str_c(s->url), 200));
        break;
    }
}

/**
 * Append the name of a download, or of the button of its row.
 * @param h (HitId) H_DL_ROW or one of its buttons
 * @param b (Buf*)
 * @return (void)
 */
static void name_download(HitId h, Buf* b) {
    static const char* const state[]  = {", downloading", "", ", failed", ", canceled", ""};
    static const char* const action[] = {"Cancel ", NULL, "Try again: ", "Try again: ", ""};
    if (h.i < 0 || (size_t)h.i >= app.prof.dls.n)
        return;
    const Download* d = app.prof.dls.p[h.i];
    const char* slash = strrchr(d->path, '/');
    if (h.kind == H_DL_ACTION && action[MIN(d->state, DL_HELD)])
        buf_puts(b, tr_text(str_c(action[MIN(d->state, DL_HELD)])));
    else if (h.kind == H_DL_PAUSE)
        buf_printf(b, "%s ", tr("Pause"));
    else if (h.kind == H_DL_ACTION)
        buf_printf(b, "%s: ", os_brand.show_file);
    else if (h.kind != H_DL_ROW)
        buf_printf(b, "%s ", dl_verb(d, h.kind == H_DL_KEEP));
    buf_puts(b, str_c(slash ? slash + 1 : d->path));
    if (h.kind != H_DL_ROW)
        return;
    buf_puts(b, tr_text(str_c(state[MIN(d->state, DL_HELD)])));
    if (d->state == DL_ACTIVE) {
        buf_puts(b, S(", "));
        dl_progress(d, b);
    }
    if (dl_asks(d)) {
        buf_puts(b, S(". "));
        held_words(d, b);
        buf_puts(b, S(". "));
        held_hint(d, b);
        buf_printf(b, " %s", held_question(d));
    }
}

/**
 * Append the name of a group.
 * @param w (Win*)
 * @param g (int)
 * @param b (Buf*)
 * @return (void)
 */
static void name_group(Win* w, int g, Buf* b) {
    static const char* const names[G__N] = {
        [G_SIDE] = "Sidebar",       [G_BAR] = "Toolbar",       [G_PINS] = "Pinned tabs",
        [G_TABS] = "Tabs",          [G_SPACES] = "Spaces",     [G_CARD] = "Command bar",
        [G_ROWS] = "Suggestions",   [G_FIND] = "Find on page", [G_DOWNLOADS] = "Downloads",
        [G_PEEK] = "Preview",       [G_TOAST] = "Message",     [G_SWITCH] = "Tabs used last",
        [G_SITE] = "Site settings", [G_FAVS] = "Favorites",    [G_PERMIT] = "Question of the site",
        [G_LOGIN] = "Passwords",    [G_PASSKEY] = "Passkey",   [G_PICTURE] = "Picture of the page",
        [G_AGENT] = "AI agents",    [G_KEPT] = "Kept page",    [G_INSPECT] = "Developer tools"};
    if (g == G_LOGIN && login_mode(w) >= LOGIN_FILL) {
        buf_puts(b, tr_text(S("Addresses and cards")));
        return;
    }
    if (g >= G_PANE)
        buf_printf(b, tr("Page %d of %d"), g - G_PANE + 1, w->g.panes.npanes);
    if (g == G_BOOST)
        buf_puts(b, w->boost.mode == BOOST_PICK ? tr_text(S("Hide elements"))
                                                : tr_text(S("Style this site")));
    buf_puts(b, tr_text(str_c(names[g] ? names[g] : "")));
    if (app.prof.incognito && (g == G_SIDE || g == G_BAR))
        buf_puts(b, tr_text(S(" of a private window")));
    if (g == G_PEEK && w->peek) {
        buf_puts(b, S(": "));
        name_tab(w->peek, b);
    } else if (g == G_TABS && space_count() > 1) {
        buf_puts(b, tr_text(S(" of ")));
        buf_puts(b, space_name(w->space));
    }
}

/**
 * Append the title of the page, and that it is in another window.
 * @param w (Win*)
 * @param b (Buf*)
 * @return (void)
 */
static void name_page(Win* w, Buf* b) {
    buf_puts(b, str_c(win_tab(w)->title));
    if (win_tab(w)->away)
        buf_puts(b, tr_text(S(", open in another window, press to bring it here")));
}

/**
 * Append what assistive technology calls a control or a group.
 * @param w (Win*)
 * @param h (HitId)
 * @param b (Buf*)
 * @return (void)
 */
void ax_name(Win* w, HitId h, Buf* b) {
    switch (h.kind) {
    case H_GROUP:
        name_group(w, h.i, b);
        break;
    case H_TAB:
        if ((size_t)h.i < w->tabs.n) {
            name_tab(w->tabs.p[h.i], b);
            pick_note(w, w->tabs.p[h.i], b);
        }
        break;
    case H_SUG:
        name_row(w, h.i, b);
        break;
    case H_ADDR:
        buf_puts(b, w->bar == BAR_SPLIT     ? tr_text(S("Tab or address to open beside this page"))
                    : w->bar == BAR_FOLDER  ? tr_text(S("Folder to move to"))
                    : w->bar == BAR_NEW_TAB ? tr_text(S("Search, address or command"))
                    : palette_on(w)         ? tr_text(S("Command, tab, page or setting"))
                                            : tr_text(S("Address and search")));
        break;
    case H_FIND_FIELD:
        buf_puts(b, tr_text(S("Find on page")));
        break;
    case H_FOLDER_NAME:
        buf_puts(b, tr_text(str_c(folder_field_name(w))));
        break;
    case H_PAGE:
        name_page(w, b);
        break;
    case H_PAGE2:
        buf_puts(b, w->peek ? tr_text(S("Page behind the preview: "))
                            : tr_text(S("Page of the split view: ")));
        chrome_name(w, h, b);
        break;
    case H_MARK:
        if (marks_top(&app.prof, h.i) >= 0) {
            const Bookmark* m = &app.prof.marks.p[marks_top(&app.prof, h.i)];
            buf_printf(b, "%s%s", m->title, mark_is_folder(m) ? tr(", folder") : "");
        }
        break;
    case H_DL_ALL:
        buf_puts(b, tr_text(S("Show all downloads")));
        break;
    case H_SIDE_EDGE:
        buf_puts(b, side_seen(w) ? tr_text(S("Width of the sidebar")) : tr_text(S("Show sidebar")));
        break;
    case H_SPLIT_BAR:
        buf_puts(b, tr_text(S("Divider of the split view")));
        break;
    default:
        if (dl_part(h.kind))
            name_download(h, b);
        else
            chrome_name(w, h, b);
        break;
    }
}

/**
 * Append the value of a control: the text of a field or a message, or a number.
 * @param w (Win*)
 * @param h (HitId)
 * @param b (Buf*)
 * @return (bool) false when it has none, or only whether it is selected
 */
bool ax_text(Win* w, HitId h, Buf* b) {
    if (h.kind == H_ADDR)
        buf_puts(b, buf_str(&(w->bar ? &w->cmd : &win_tab(w)->addr)->text));
    else if (h.kind == H_FIND_FIELD)
        buf_puts(b, buf_str(&w->find.text));
    else if (h.kind == H_FOLDER_NAME)
        buf_puts(b, buf_str(&w->folders.name.text));
    else if (h.kind == H_KEPT && h.i == KC_NOTE && w->kept)
        buf_puts(b, buf_str(&w->kept->note.text));
    else if (h.kind == H_TOAST)
        buf_puts(b, str_c(w->toast.text ? w->toast.text : ""));
    else if (h.kind == H_SIDE_EDGE && side_seen(w))
        buf_printf(b, tr("%.0f points"), side_width(w));
    else if (h.kind == H_SPLIT_BAR && h.i < w->g.panes.nbars) {
        const SplitBar* s = &w->g.panes.bar[h.i];
        buf_printf(b, tr("%.0f percent"),
                   100 * (s->down ? (s->r.y - s->around.y) / MAX(1, s->around.h - s->r.h)
                                  : (s->r.x - s->around.x) / MAX(1, s->around.w - s->r.w)));
    } else
        return false;
    return true;
}

/**
 * Tell whether a control has a value that says whether it is selected or on.
 * @param h (HitId)
 * @return (bool)
 */
bool ax_has_state(HitId h) {
    return h.kind == H_TAB || h.kind == H_SPACE ||
           (h.kind == H_SITE && (h.i == SITE_BLOCK || h.i == SITE_FOLLOW)) ||
           (h.kind == H_PERMIT && h.i >= PERMIT_EXACT && h.i <= PERMIT_ALWAYS) ||
           (h.kind == H_AGENT && h.i >= AG_READ && h.i <= AG_OPEN) ||
           (h.kind == H_PICTURE && h.i >= PC_VISIBLE && h.i <= PC_AREA) ||
           (h.kind == H_BOOST_ACT && (h.i == BC_DARK || (h.i >= BC_FONT && h.i < BC_HIDE)));
}

/**
 * Tell whether a tab, a space, a suggestion or a tab of the switcher is the selected one, or a
 * switch or a choice for the site is on.
 * @param w (Win*)
 * @param h (HitId)
 * @return (bool)
 */
bool ax_selected(Win* w, HitId h) {
    return h.kind == H_TAB         ? h.i == w->active
           : h.kind == H_SPACE     ? h.i == w->space
           : h.kind == H_SWITCH    ? h.i == w->sw.sel
           : h.kind == H_SITE      ? site_switch(w, h.i)
           : h.kind == H_BOOST_ACT ? boost_chosen(w, h.i)
           : h.kind == H_PERMIT    ? permit_chosen(w, h.i)
           : h.kind == H_AGENT     ? agents_chosen(h.i)
           : h.kind == H_LOGIN     ? h.i && h.i == w->login->sel
           : h.kind == H_PICTURE   ? picture_chosen(h.i)
           : h.kind != H_SUG       ? false
           : palette_on(w)         ? h.i == w->palette->sel
                                   : h.i == w->omni.sel;
}

/**
 * Tell whether a control can be given the keyboard.
 * @param h (HitId)
 * @return (bool)
 */
bool ax_can_focus(HitId h) {
    static const u8 never[] = {H_NONE, H_GROUP, H_SUG, H_TOAST, H_PAGE2, H_SWITCH, H_FOLDER_NAME};
    return !memchr(never, h.kind, sizeof never);
}

/**
 * Return the title of the n-th action of a control besides pressing it.
 * @param w (Win*)
 * @param h (HitId)
 * @param n (int) an AxAction
 * @return (const char*) NULL when it does not apply now
 */
const char* ax_action(Win* w, HitId h, int n) {
    if (row_id(w, h) < 0 || (h.kind == H_FOLDER && n < AX_UP))
        return NULL;
    if (n == AX_UP || n == AX_DOWN)
        return !access_can_move(w, h, n == AX_UP ? -1 : 1) ? NULL
               : n == AX_UP                                ? "Move Up"
                                                           : "Move Down";
    const Tab* t = w->tabs.p[h.i];
    switch (n) {
    case AX_CLOSE:
        if (live_unopened(t))
            return "Dismiss Entry";
        return tab_off(t) ? NULL : t->split ? "Close These Pages" : "Close Tab";
    case AX_PIN:
        return t->fav ? "Remove from Favorites" : t->pinned ? "Unpin Tab" : "Pin Tab";
    case AX_SPLIT:
        return t->split                                       ? "End Split View"
               : h.i == w->active || !panes_fit(w, CMD_SPLIT) ? NULL
                                                              : "Open Beside This Page";
    default:
        return NULL;
    }
}

/**
 * Tell whether a tab, a space, a switch or a folder is on or open.
 * @param w (Win*)
 * @param h (HitId)
 * @return (int) -1 for what is neither on nor off
 */
int ax_on(Win* w, HitId h) {
    if (ax_has_state(h))
        return ax_selected(w, h);
    if (h.kind == H_FOLDER && (size_t)h.i < w->folders.list.n)
        return !w->folders.list.p[h.i]->shut;
    return -1;
}

/**
 * Tell whether a control, a field or the page has the keyboard.
 * @param w (Win*)
 * @param h (HitId)
 * @return (bool)
 */
bool ax_has_focus(Win* w, HitId h) {
    Focus f  = w->focus;
    HitId at = w->sw.shown ? (HitId){H_SWITCH, w->sw.sel} : access_at(w);
    if (!w->key)
        return false;
    if (at.kind)
        return at.kind == h.kind && at.i == h.i;
    return h.kind == H_ADDR          ? f == FOCUS_ADDR
           : h.kind == H_FIND_FIELD  ? f == FOCUS_FIND
           : h.kind == H_FOLDER_NAME ? f == FOCUS_FOLDER
           : h.kind == H_KEPT        ? f == FOCUS_KEPT && h.i == KC_NOTE
           : h.kind == H_SITE        ? f == FOCUS_SITE && h.i == w->site.at
           : h.kind == H_BOOST_ACT   ? h.i == boost_at(w)
                                     : h.kind == H_PAGE && f == FOCUS_PAGE && boost_at(w) < 0;
}

/**
 * Return the control that has the keyboard.
 * @param w (Win*)
 * @return (HitId) H_PAGE for all of the page
 */
HitId ax_focus(Win* w) {
    Focus f = w->focus;
    if (w->sw.shown)
        return (HitId){H_SWITCH, w->sw.sel};
    if (boost_at(w) >= 0)
        return (HitId){H_BOOST_ACT, boost_at(w)};
    if (f == FOCUS_SITE)
        return (HitId){H_SITE, w->site.at};
    if (f == FOCUS_KEPT)
        return (HitId){H_KEPT, KC_NOTE};
    HitId h = access_at(w);
    if (h.kind)
        return h;
    return (HitId){f == FOCUS_ADDR     ? H_ADDR
                   : f == FOCUS_FIND   ? H_FIND_FIELD
                   : f == FOCUS_FOLDER ? H_FOLDER_NAME
                                       : H_PAGE,
                   0};
}

/**
 * Tell whether a control does something now; Back and Forward may not.
 * @param w (Win*)
 * @param h (HitId)
 * @return (bool)
 */
bool ax_enabled_at(Win* w, HitId h) {
    bool checked;
    return h.kind == H_BACK      ? win_command_enabled(w, CMD_BACK, &checked)
           : h.kind == H_FORWARD ? win_command_enabled(w, CMD_FORWARD, &checked)
                                 : true;
}

/**
 * Carry out an action of a control, and say what came of it.
 * @param w (Win*)
 * @param h (HitId)
 * @param n (int) an AxAction
 * @return (bool) false when it does not apply now
 */
bool ax_act(Win* w, HitId h, int n) {
    if (app.in_page || !ax_action(w, h, n))
        return false;
    if (n >= AX_UP) {
        access_move(w, h, n == AX_UP ? -1 : 1);
        return true;
    }
    Tab* t = w->tabs.p[h.i];
    switch (n) {
    case AX_CLOSE:
        access_close(w, h.i);
        break;
    case AX_PIN:
        if (t->fav) {
            fav_remove(t);
            access_say(w, tr("Removed from favorites"));
            break;
        }
        tab_pin(t, !t->pinned);
        access_say(w, t->pinned ? tr("Tab pinned") : tr("Tab unpinned"));
        break;
    default:
        if (t->split)
            split_apart(t);
        else
            panes_join(w, t);
        access_say(w, t->split ? tr("%d pages in one view") : tr("Split view ended"),
                   split_count(t));
        break;
    }
    return true;
}

/**
 * Have assistive technology speak a message.
 * @param w (Win*)
 * @param fmt (const char*) as for printf
 * @return (void)
 */
void access_say(Win* w, const char* fmt, ...) {
    char text[600];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    free(app.said);
    app.said = str_dupz(str_cut(str_n(text, (size_t)MAX(n, 0)), sizeof text - 2));
    plat_ax_say(w, app.said);
}

/**
 * Say the suggestion that the arrow keys have come to; the field keeps the keyboard.
 * @param w (Win*)
 * @return (void)
 */
void access_say_row(Win* w) {
    Buf b = {0};
    name_row(w, w->omni.sel, &b);
    access_say(w, STR_FMT ", %d of %d", STR_ARG(buf_str(&b)), w->omni.sel + 1, w->omni.n);
    buf_free(&b);
}
