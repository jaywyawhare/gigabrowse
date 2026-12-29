#include "keep_ui.h"
#include "agents.h"
#include "access.h"
#include "foldtree.h"
#include "kit.h"
#include "pick.h"
#include "passkey_ask.h"
#include "live.h"
#include "window_priv.h"
#include "mirror.h"
#include <limits.h>
#include <stdio.h>

#define EDGE_STEP 16.f
#define REGIONS (PANE_MAX + 9)
#define PAGE_ROWS 10

/**
 * Return the id of a tab or a folder, which stays the same when others come before it.
 * @param w (const Win*)
 * @param h (HitId)
 * @return (int) -1 for what has none
 */
int row_id(const Win* w, HitId h) {
    size_t i = (size_t)h.i;
    return h.kind == H_TAB && i < w->tabs.n              ? w->tabs.p[i]->id
           : h.kind == H_FOLDER && i < w->folders.list.n ? w->folders.list.p[i]->id
                                                         : -1;
}

/**
 * Return the index of the tab or the folder with an id.
 * @param w (const Win*)
 * @param kind (u8) H_TAB or H_FOLDER
 * @param id (int)
 * @return (int) -1 when it is gone
 */
int row_index(const Win* w, u8 kind, int id) {
    int n = (int)(kind == H_TAB ? w->tabs.n : w->folders.list.n);
    for (int i = 0; i < n; i++)
        if (row_id(w, (HitId){kind, i}) == id)
            return i;
    return -1;
}

/**
 * Return the index of a tab that the list shows.
 * @param w (const Win*)
 * @param id (int)
 * @return (int) -1 when it is gone, in another space or in a closed folder
 */
static int tab_index(const Win* w, int id) {
    int i = row_index(w, H_TAB, id);
    return i >= 0 && tab_shown(w, w->tabs.p[i]) && !tab_folded(w->tabs.p[i]) ? i : -1;
}

/**
 * Return the index of a folder that the list shows.
 * @param w (const Win*)
 * @param id (int)
 * @return (int) -1 when it is gone, in another space or in a closed one, or the tabs are along the
 *     top
 */
static int head_index(const Win* w, int id) {
    int i           = win_side(w) && !w->cover ? row_index(w, H_FOLDER, id) : -1;
    const Folder* f = i >= 0 ? w->folders.list.p[i] : NULL;
    return f && f->space == w->space && !folder_hidden(f->up) ? i : -1;
}

/**
 * Return the control that has the keyboard; the active tab stands in for one that is gone.
 * @param w (Win*)
 * @return (HitId) kind H_NONE while a page or a field has it
 */
HitId access_at(Win* w) {
    if (w->focus != FOCUS_CHROME || !w->tabs.n)
        return (HitId){0, 0};
    HitId h  = w->kbd;
    bool row = h.kind == H_TAB || h.kind == H_FOLDER;
    if (row)
        h.i = h.kind == H_TAB ? tab_index(w, h.i) : head_index(w, h.i);
    if (row ? h.i < 0 : rect_empty(chrome_rect(w, h)))
        return w->quick ? (HitId){H_KEEP, 0} : (HitId){H_TAB, w->active};
    return h;
}

/**
 * Return the row that the list has to show: the tab or folder with the keyboard, or the active tab.
 * @param w (Win*) with tabs
 * @return (HitId)
 */
HitId access_row(Win* w) {
    HitId h = access_at(w);
    return h.kind == H_TAB || h.kind == H_FOLDER ? h : (HitId){H_TAB, w->active};
}

/**
 * Tell whether a control is a row of the list of tabs.
 * @param h (HitId)
 * @return (bool)
 */
static bool is_row(HitId h) { return h.kind == H_TAB || h.kind == H_FOLDER || h.kind == H_NEW_TAB; }

/**
 * Give the keyboard to a control, and bring a hidden sidebar or a scrolled list to it.
 * @param w (Win*) nothing is done when it has just been closed
 * @param h (HitId) with the index of a tab or a folder
 * @return (void)
 */
void access_enter(Win* w, HitId h) {
    if (!w->tabs.n)
        return;
    if (h.kind == H_PAGE)
        boost_yield(w);
    if (h.kind == H_ADDR || h.kind == H_FIND_FIELD || h.kind == H_PAGE) {
        win_press(w, h);
        return;
    }
    if (h.kind == H_SITE) {
        site_enter(w, h.i);
        return;
    }
    if (h.kind == H_KEPT && h.i == KC_NOTE) {
        kept_focus(w);
        return;
    }
    if (h.kind == H_BOOST_ACT) {
        boost_enter(w, h.i);
        return;
    }
    if (!pick_live(w))
        pick_clear(w);
    if (h.kind == H_TAB)
        h.i = w->tabs.p[CLAMP(h.i, 0, (int)w->tabs.n - 1)]->id;
    if (h.kind == H_FOLDER)
        h.i = row_id(w, h);
    w->show_active |= is_row(h) || h.kind == H_TIDY;
    w->kbd        = h;
    w->pick.mouse = false;
    win_focus(w, FOCUS_CHROME);
    if (win_tucked(w) && access_layer(w) == L_CHROME) {
        w->side_open = w->side_held = true;
        w->side_close               = 0;
    }
}

/**
 * Append the rows of the list of tabs from top to bottom, or from left to right.
 * @param w (Win*)
 * @param out (HitIds*)
 * @return (void)
 */
static void add_rows(Win* w, HitIds* out) {
    bool side = win_side(w);
    if (w->quick)
        return;
    for (int pinned = 1; pinned >= 0; pinned--) {
        if (side && pinned) {
            favs_rows(w, out);
            folders_rows(w, out);
        }
        for (int i = 0; i < (int)w->tabs.n && !(side && pinned); i++)
            if (tab_shown(w, w->tabs.p[i]) && w->tabs.p[i]->pinned == pinned)
                vec_push(out, (HitId){H_TAB, i});
        if (side == pinned)
            vec_push(out, (HitId){H_NEW_TAB, 0});
    }
}

/**
 * Append all controls of a kind that are shown and can be used.
 * @param w (Win*)
 * @param kind (u8)
 * @param out (HitIds*)
 * @return (void)
 */
static void add_stops(Win* w, u8 kind, HitIds* out) {
    bool ck;
    if ((kind == H_BACK && !win_command_enabled(w, CMD_BACK, &ck)) ||
        (kind == H_FORWARD && !win_command_enabled(w, CMD_FORWARD, &ck)) ||
        (kind == H_ADDR && win_side(w)))
        return;
    if (kind == H_PANE) {
        if (!w->peek)
            access_bar(w, split_pane(win_base(w)), out);
        return;
    }
    size_t n = out->n;
    access_list(w, kind, out);
    if ((kind == H_PERMIT || kind == H_KEPT) && out->n > n)
        vec_remove(out, n);
    for (size_t i = out->n; kind == H_AGENT && i-- > n;)
        if (out->p[i].i == AG_CARD)
            vec_remove(out, i);
}

/**
 * List everything that the keyboard can reach outside of pages, in the order of the Tab key.
 * @param w (Win*)
 * @param out (HitIds*)
 * @return (void)
 */
static void list_stops(Win* w, HitIds* out) {
    static const u8 before[] = {H_PEEK_OPEN,   H_PEEK_SPLIT, H_PEEK_CLOSE, H_SIDE_TOGGLE, H_BACK,
                                H_FORWARD,     H_RELOAD,     H_SECURITY,   H_PILL,        H_ADDR,
                                H_PERMIT_ICON, H_READER,     H_STAR,       H_SHIELD,      H_EXT,
                                H_PERMIT,      H_AGENT,      H_KEPT,       H_MENU},
                    after[]  = {H_TIDY,      H_PLAYER,    H_DOWNLOADS,  H_KEEP,      H_KEEP_MENU,
                                H_DL_ALL,    H_DL_ROW,    H_SPACE,      H_SPACE_ADD, H_MARK,
                                H_MARK_MORE, H_SIDE_EDGE, H_PANE,       H_SPLIT_BAR, H_FIND_FIELD,
                                H_FIND_PREV, H_FIND_NEXT, H_FIND_CLOSE, H_TOAST_ACT};
    chrome_layout(w);
    if (!win_side(w))
        add_rows(w, out);
    for (size_t i = 0; i < ARRAY_LEN(before); i++)
        add_stops(w, before[i], out);
    if (win_side(w))
        add_rows(w, out);
    for (size_t i = 0; i < ARRAY_LEN(after); i++)
        add_stops(w, after[i], out);
}

/**
 * Return the place of a control in a list.
 * @param v (const HitIds*)
 * @param h (HitId)
 * @return (int) -1 when it is not there
 */
static int find_stop(const HitIds* v, HitId h) {
    for (size_t i = 0; i < v->n; i++)
        if (v->p[i].kind == h.kind && v->p[i].i == h.i)
            return (int)i;
    return -1;
}

/**
 * Move the keyboard to the control after or before another.
 * @param w (Win*)
 * @param from (HitId)
 * @param by (int) 1 or -1
 * @return (void)
 */
void access_step(Win* w, HitId from, int by) {
    HitIds v = {0};
    list_stops(w, &v);
    int n = (int)v.n, i = from.kind == H_PAGE && by < 0 ? n - 1 : find_stop(&v, from) + by;
    while (is_row(from) && i >= 0 && i < n && is_row(v.p[i]))
        i += by;
    HitId to = i >= 0 && i < n ? v.p[i] : (HitId){H_PAGE, 0};
    access_enter(w, is_row(to) ? (HitId){H_TAB, w->active} : to);
    vec_free(&v);
    Tab* t = win_tab(w);
    if (to.kind == H_PAGE && t && t->page && w->focus == FOCUS_PAGE && !app.in_page) {
        app.in_page++;
        page_tab_in(t->page, by > 0);
        app.in_page--;
    }
}

/**
 * Move the keyboard along the rows of the list of tabs, or along the controls around it.
 * @param w (Win*)
 * @param by (int) how many to go on; it stops at the ends
 * @return (void)
 */
static void step_arrow(Win* w, int by) {
    HitIds v   = {0};
    HitId from = access_at(w);
    list_stops(w, &v);
    int i = find_stop(&v, from), d = by < 0 ? -1 : 1, left = by * d;
    while (i >= 0 && left-- > 0 && i + d >= 0 && i + d < (int)v.n && v.p[i + d].kind != H_ADDR &&
           is_row(v.p[i + d]) == is_row(from))
        i += d;
    if (i >= 0)
        access_enter(w, v.p[i]);
    vec_free(&v);
}

/**
 * Move the edge of the sidebar, or a bar between the panes of a view.
 * @param w (Win*)
 * @param h (HitId) H_SIDE_EDGE or H_SPLIT_BAR
 * @param by (int) 1 or -1
 * @return (void)
 */
void access_resize(Win* w, HitId h, int by) {
    if (h.kind == H_SIDE_EDGE) {
        app.prof.set.side_w = side_width(w) + EDGE_STEP * (f32)by;
        app.prof.set.side_w = side_width(w);
        profile_save_settings(&app.prof);
        win_dirty(w, DIRTY_UI | DIRTY_PAGES);
    } else
        panes_step(w, h.i, by);
}

/**
 * Go along a folder with the left and right arrows: they close and open it, from what is in it the
 * left one goes to the folder, and from an open one the right one to the first row in it.
 * @param w (Win*)
 * @param h (HitId) the control with the keyboard
 * @param by (int) 1 or -1
 * @return (bool) false when it is neither a folder nor in one
 */
static bool fold(Win* w, HitId h, int by) {
    Folder* f  = h.kind == H_FOLDER ? w->folders.list.p[h.i] : NULL;
    Folder* up = f ? f->up : h.kind == H_TAB ? w->tabs.p[h.i]->folder : NULL;
    if (f && f->shut == (by > 0))
        folder_toggle(w, h.i);
    else if (up && by < 0)
        access_enter(w, (HitId){H_FOLDER, folder_index(w, folder_outside(up))});
    else if (f && by > 0 && f->n + f->inside)
        step_arrow(w, 1);
    return f || up;
}

/**
 * Do what an arrow key does at the control with the keyboard.
 * @param w (Win*)
 * @param along (bool) up and down, not left and right
 * @param by (int) 1 or -1
 * @return (void)
 */
static void arrow(Win* w, bool along, int by) {
    HitId h = access_at(w);
    if (h.kind == H_SIDE_EDGE || h.kind == H_SPLIT_BAR) {
        bool down = h.kind == H_SPLIT_BAR && w->g.panes.bar[h.i].down;
        if (along == down)
            access_resize(w, h, by);
    } else if (along && dl_part(h.kind)) {
        HitId to = {h.kind, h.i - by};
        if (rect_empty(chrome_rect(w, to)))
            to.kind = H_DL_ROW;
        if (!rect_empty(chrome_rect(w, to)))
            access_enter(w, to);
    } else if (h.kind == H_TAB && win_side(w) && w->tabs.p[h.i]->fav)
        step_arrow(w, fav_arrow(w, h.i, along, by));
    else if (!along && win_side(w) && fold(w, h, by))
        return;
    else if (!is_row(h) || along == win_side(w))
        step_arrow(w, by);
}

/**
 * Close a tab, and offer to bring it back when the browser can, with those closed just before.
 * @param w (Win*)
 * @param i (int)
 * @return (void)
 */
void access_close(Win* w, int i) {
    const Tab* t = w->tabs.p[i];
    int back = view_returns(t), n = back;
    n += w->toast.undo > 0 && w->toast.until > now_ms() ? w->toast.undo : 0;

    bool quiet = w->tabs.n == 1 || live_unopened(t);
    win_press(w, (HitId){H_TAB_CLOSE, i});
    if (quiet)
        return;
    bool stays = tabs_find(w, t) >= 0;
    if (!stays && back) {
        char m[160];
        snprintf(m, sizeof m,
                 n == 1 ? tr("Tab closed") : trn((u64)n, "Tab closed", "Closed %d tabs"), n);
        win_toast(w, m, n);
    } else if (stays && tab_off(t))
        access_say(w, t->fav ? tr("Favorite closed, it keeps its place")
                             : tr("Pinned tab closed, it keeps its place"));
}

/**
 * Close the tab with the keyboard, which then goes to the next one, or to the one before.
 * @param w (Win*)
 * @return (void)
 */
static void close_here(Win* w) {
    HitId h = access_at(w);
    if (h.kind != H_TAB)
        return;
    HitIds v = {0};
    list_stops(w, &v);
    int at = find_stop(&v, h), next = -1;
    for (int k = at + 1; k < (int)v.n && next < 0; k++)
        next = v.p[k].kind == H_TAB ? w->tabs.p[v.p[k].i]->id : -1;
    for (int k = at - 1; k >= 0 && next < 0; k--)
        next = v.p[k].kind == H_TAB ? w->tabs.p[v.p[k].i]->id : -1;
    vec_free(&v);
    int id = w->tabs.p[h.i]->id;
    access_close(w, h.i);
    int stays = tab_index(w, id), to = stays >= 0 ? stays : tab_index(w, next);
    access_enter(w, (HitId){H_TAB, to >= 0 ? to : w->active});
}

/**
 * Do what a click on the control with the keyboard does.
 * @param w (Win*)
 * @param stay (bool) keep the keyboard on a tab that is shown, and do not go to its page
 * @return (void)
 */
static void press_here(Win* w, bool stay) {
    HitId h  = access_at(w);
    size_t n = app.prof.dls.n;
    win_press(w, h);
    if (dl_part(h.kind) && h.kind != H_DL_ROW && h.kind != H_DL_ACTION) {
        chrome_layout(w);
        access_enter(w, (HitId){H_DL_ROW, app.prof.dls.n < n && h.i ? h.i - 1 : h.i});
        return;
    }
    bool again = h.kind == H_SPACE || (h.kind == H_TAB && stay);
    if (again && h.i < (h.kind == H_TAB ? (int)w->tabs.n : w->g.ndots))
        access_enter(w, h);
    else if (h.kind == H_TAB && w->focus == FOCUS_CHROME)
        win_focus(w, FOCUS_PAGE);
}

/**
 * Close the find bar, the preview or the panel of downloads that has the keyboard, or go from the
 * rest of the chrome to the page.
 * @param w (Win*)
 * @return (void)
 */
static void leave(Win* w) {
    u8 k = access_at(w).kind;
    if (w->dl_open && (k == H_DOWNLOADS || k == H_DL_ALL || dl_part(k))) {
        w->dl_open = false;
        access_enter(w, (HitId){H_DOWNLOADS, 0});
    } else if (k >= H_FIND_PREV && k <= H_FIND_CLOSE)
        win_press(w, (HitId){H_FIND_CLOSE, 0});
    else if (k >= H_PEEK_OPEN && k <= H_PEEK_CLOSE)
        win_press(w, (HitId){H_PEEK_CLOSE, 0});
    else if (k == H_PERMIT)
        win_press(w, (HitId){H_PERMIT, PERMIT_CLOSE});
    else if (k == H_KEPT)
        win_press(w, (HitId){H_KEPT, KC_CLOSE});
    else if (k == H_AGENT && access_at(w).i < AG_SIGN)
        win_press(w, (HitId){H_AGENT, AG_REFUSE});
    else if (k == H_LOGIN)
        win_press(w, (HitId){H_LOGIN, LC_LATER});
    else if (k == H_PASSKEY)
        win_press(w, (HitId){H_PASSKEY, PKC_CANCEL});
    else
        win_focus(w, FOCUS_PAGE);
}

/**
 * Carry out an editing command, by its AppKit name, at the control with the keyboard.
 * @param w (Win*) its focus is FOCUS_CHROME
 * @param cmd (Str)
 * @return (void)
 */
void access_edit(Win* w, Str cmd) {
    static const struct {
        const char* cmd;
        bool along;
        int by;
    } arrows[] = {{"moveUp", true, -1},
                  {"moveDown", true, 1},
                  {"moveLeft", false, -1},
                  {"moveRight", false, 1}},
      jumps[]  = {{"scrollToBeginningOfDocument", true, -INT_MAX},
                  {"scrollToEndOfDocument", true, INT_MAX},
                  {"scrollPageUp", true, -PAGE_ROWS},
                  {"scrollPageDown", true, PAGE_ROWS}};

    if (pick_key(w, cmd))
        return;
    for (size_t i = 0; i < ARRAY_LEN(arrows); i++)
        if (str_eq(mirror_arrow(cmd), str_c(arrows[i].cmd)))
            arrow(w, arrows[i].along, arrows[i].by);
    for (size_t i = 0; i < ARRAY_LEN(jumps); i++)
        if (str_eq(cmd, str_c(jumps[i].cmd)))
            step_arrow(w, jumps[i].by);
    if (str_eq(cmd, S("insertTab")) || str_eq(cmd, S("insertBacktab")))
        access_step(w, access_at(w), str_eq(cmd, S("insertTab")) ? 1 : -1);
    else if (str_eq(cmd, S("insertNewline")))
        press_here(w, false);
    else if (str_eq(cmd, S("deleteBackward")) || str_eq(cmd, S("deleteForward")))
        close_here(w);
    else if (str_eq(cmd, S("cancelOperation")))
        leave(w);
}

/**
 * Take text typed while a control has the keyboard: Space presses it.
 * @param w (Win*)
 * @param s (Str)
 * @return (void)
 */
void access_type(Win* w, Str s) {
    if (str_eq(s, S(" ")))
        press_here(w, true);
}

/**
 * Show the context menu of the control with the keyboard.
 * @param w (Win*)
 * @return (bool) false when none has it
 */
bool access_menu(Win* w) {
    HitId h = access_at(w);
    if (!h.kind)
        return false;
    win_menu(w, h);
    return true;
}

/**
 * List the parts of the window that F6 goes around, from the page on.
 * @param w (Win*) with tabs
 * @param out (HitId*) room for REGIONS
 * @return (int) how many
 */
static int list_regions(Win* w, HitId* out) {
    int n = 0;
    if (w->peek || !win_base(w)->split)
        out[n++] = (HitId){H_PAGE, 0};
    for (int i = 0; !n && i < split_count(win_base(w)); i++)
        out[i] = (HitId){H_PAGE2, i};
    n = n ? n : split_count(win_base(w));
    if (w->peek)
        out[n++] = (HitId){H_PEEK_OPEN, 0};
    if (w->permit.on && !rect_empty(w->g.permit))
        out[n++] = (HitId){H_PERMIT, PERMIT_BLOCK};
    if (!rect_empty(kept_rect(w, KC_CARD)))
        out[n++] = (HitId){H_KEPT, KC_NOTE};
    if (!rect_empty(w->g.agent[AG_CARD]) || !rect_empty(w->g.agent[AG_STOP]))
        out[n++] = (HitId){H_AGENT, rect_empty(w->g.agent[AG_CARD]) ? AG_STOP : AG_REFUSE};
    if (w->boost.mode == BOOST_PANEL)
        out[n++] = (HitId){H_BOOST_ACT, BC_DARK};
    if (login_mode(w) == LOGIN_SAVE || login_mode(w) == LOGIN_KEEP)
        out[n++] = (HitId){H_LOGIN, LC_SAVE};
    out[n++] = w->quick ? (HitId){H_KEEP, 0} : (HitId){H_TAB, w->active};
    out[n++] = (HitId){H_ADDR, 0};
    if (!w->toast.undo || w->toast.until <= now_ms())
        return n;
    int at = 0;
    while (at < n - 1 && out[at].kind != w->toast.from)
        at++;
    for (int i = n++; i > at + 1; i--)
        out[i] = out[i - 1];
    out[at + 1] = (HitId){H_TOAST_ACT, 0};
    return n;
}

/**
 * Return the kind that stands in list_regions for the part with the keyboard.
 * @param w (Win*) with tabs
 * @return (u8)
 */
static u8 region_now(Win* w) {
    u8 k   = access_at(w).kind;
    Tab* t = win_base(w);
    if (w->focus == FOCUS_ADDR || w->focus == FOCUS_SITE)
        return H_ADDR;
    if (w->focus == FOCUS_FOLDER)
        return H_TAB;
    if (w->focus == FOCUS_KEPT || k == H_KEPT)
        return H_KEPT;
    if (boost_at(w) >= 0)
        return H_BOOST_ACT;
    if (w->focus != FOCUS_CHROME)
        return t->split && !w->peek ? H_PAGE2 : H_PAGE;
    return k == H_TOAST_ACT || k == H_PERMIT || k == H_AGENT || k == H_LOGIN ? k
           : k >= H_PEEK_OPEN && k <= H_PEEK_CLOSE                           ? H_PEEK_OPEN
           : w->quick                                                        ? H_KEEP
                                                                             : H_TAB;
}

/**
 * Move the keyboard to the next part of the window: each page of the view, a message with a
 * button, the title of a preview, the panel that styles a site, the list of tabs, the address.
 * @param w (Win*)
 * @param by (int) 1 or -1
 * @return (void)
 */
void access_region(Win* w, int by) {
    if (!w->tabs.n)
        return;
    chrome_layout(w);
    HitId r[REGIONS];
    u8 now = region_now(w);
    if (!w->toast.from)
        w->toast.from = now;
    int n = list_regions(w, r), i = 0;
    Tab* t = win_base(w);
    for (int k = 0; k < n; k++)
        i = r[k].kind == now && (now != H_PAGE2 || r[k].i == split_pane(t)) ? k : i;
    HitId to = r[(i + by + n) % n];
    if (to.kind == H_PAGE2) {
        win_select(w, tabs_find(w, split_tab(t, to.i)));
        to = (HitId){H_PAGE, 0};
    }
    access_enter(w, to);
}

/**
 * Return the place of a tab among the pinned or the other tabs of its space, from 0.
 * @param w (const Win*)
 * @param t (const Tab*)
 * @return (int)
 */
static int rank_of(const Win* w, const Tab* t) {
    int n = 0;
    for (size_t i = 0; i < w->tabs.n && w->tabs.p[i] != t; i++)
        n += !w->tabs.p[i]->fav && w->tabs.p[i]->pinned == t->pinned && tab_shown(w, w->tabs.p[i]);
    return n;
}

/**
 * Tell whether a tab is moved with the folders around it, or is a folder.
 * @param w (const Win*)
 * @param h (HitId) H_TAB or H_FOLDER, with a valid index
 * @return (bool)
 */
static bool among_folders(const Win* w, HitId h) {
    return h.kind == H_FOLDER || (win_side(w) && w->tabs.p[h.i]->pinned && folders_here(w));
}

/**
 * Tell whether a tab or a folder can go one place up or down among the pinned or the other tabs.
 * @param w (Win*)
 * @param h (HitId)
 * @param by (int) 1 or -1
 * @return (bool)
 */
bool access_can_move(Win* w, HitId h, int by) {
    if (row_id(w, h) < 0)
        return false;
    if (h.kind == H_TAB && w->tabs.p[h.i]->fav)
        return fav_step(w->tabs.p[h.i], by, false);
    if (among_folders(w, h))
        return folders_step(w, h, by, false);
    int to = rank_of(w, w->tabs.p[h.i]) + by;
    return to >= 0 && to < tabs_count(w, w->tabs.p[h.i]->pinned);
}

/**
 * Tell whether a command that moves a tab or sizes the text of the interface makes sense now.
 * @param w (Win*) with tabs
 * @param cmd (int)
 * @return (bool) true for any other command
 */
bool access_fits(Win* w, int cmd) {
    if (cmd == CMD_TAB_UP || cmd == CMD_TAB_DOWN)
        return access_can_move(w, access_row(w), cmd == CMD_TAB_UP ? -1 : 1);
    if (cmd == CMD_TEXT_LARGER || cmd == CMD_TEXT_SMALLER)
        return app.prof.set.text != (cmd == CMD_TEXT_LARGER ? TEXT_LARGE : TEXT_SMALL);
    return true;
}

/**
 * Move a tab or a folder one place up or down among the pinned or the other tabs of its space.
 * @param w (Win*)
 * @param h (HitId)
 * @param by (int) 1 or -1
 * @return (void)
 */
void access_move(Win* w, HitId h, int by) {
    if (!access_can_move(w, h, by))
        return;
    Tab* t            = h.kind == H_TAB ? w->tabs.p[h.i] : NULL;
    const Folder* f   = t ? NULL : w->folders.list.p[h.i];
    const Folder* was = t ? t->folder : f->up;
    if (t && t->fav) {
        fav_step(t, by, true);
        return;
    }
    if (among_folders(w, h))
        folders_step(w, h, by, true);
    else
        tabs_place(w, t, t->pinned, rank_of(w, t) + by);
    w->show_active    = true;
    const Folder* now = t ? t->folder : f->up;
    if (now != was && now && now->up && folder_within(now, was))
        access_say(w, tr("Moved into %s, level %d"), now->name, level_in(now) + 1);
    else if (now != was && now && folder_within(now, was))
        access_say(w, tr("Moved into %s"), now->name);
    else if (now != was)
        access_say(w, tr("Moved out of %s"), was->name);
    else if (!t)
        access_say(w, by < 0 ? tr("Folder moved up") : tr("Folder moved down"));
    else
        access_say(w, tr("Moved to place %d of %d"), rank_of(w, t) + 1, tabs_count(w, t->pinned));
}

/**
 * Carry out a command that moves the keyboard or a row, or sizes the text of the interface.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is another command
 */
bool access_command(Win* w, int cmd) {
    if (!w->tabs.n || !access_fits(w, cmd))
        return false;
    switch (cmd) {
    case CMD_REGION_NEXT:
    case CMD_REGION_PREV:
        access_region(w, cmd == CMD_REGION_NEXT ? 1 : -1);
        return true;
    case CMD_TAB_UP:
    case CMD_TAB_DOWN:
        access_move(w, access_row(w), cmd == CMD_TAB_UP ? -1 : 1);
        return true;
    case CMD_TEXT_LARGER:
    case CMD_TEXT_SMALLER:
        app.prof.set.text += cmd == CMD_TEXT_LARGER ? 1 : -1;
        profile_save_settings(&app.prof);
        plat_marks_changed();
        return true;
    default:
        return false;
    }
}

/**
 * Keep a message while its button has the keyboard, and let a sidebar go that the keyboard left.
 * @param w (Win*)
 * @param now (f64)
 * @return (void)
 */
void access_tick(Win* w, f64 now) {
    if (w->toast.undo && access_at(w).kind == H_TOAST_ACT)
        w->toast.until = MAX(w->toast.until, now + 1500);
    if (w->side_held && access_layer(w) != L_CHROME) {
        w->side_held  = false;
        w->side_close = now + 120;
    }
}

/**
 * Return the layer that the control with the keyboard is drawn on.
 * @param w (Win*)
 * @return (LayerId) L__N when there is none
 */
LayerId access_layer(Win* w) {
    switch (access_at(w).kind) {
    case H_NONE:
        return L__N;
    case H_TOAST_ACT:
        return L_TOAST;
    case H_AGENT:
        return access_at(w).i < AG_SIGN ? L_POPUP : L_AGENT;
    case H_LOGIN:
        return L_LOGIN;
    case H_INSPECT:
        return L_INSPECT;
    case H_PASSKEY:
        return L_PASSKEY;
    case H_FIND_PREV:
    case H_FIND_NEXT:
    case H_FIND_CLOSE:
        return L_FIND;
    case H_DL_ALL:
    case H_DL_ROW:
    case H_DL_ACTION:
    case H_DL_PAUSE:
    case H_PERMIT:
    case H_KEPT:
    case H_DL_KEEP:
    case H_DL_DELETE:
        return L_POPUP;
    case H_PEEK_OPEN:
    case H_PEEK_SPLIT:
    case H_PEEK_CLOSE:
    case H_SPLIT_BAR:
        return L_PEEK;
    case H_PANE:
        return (LayerId)(L_BAR1 + access_at(w).i / PP__N);
    default:
        return L_CHROME;
    }
}

/**
 * Draw the ring around the control with the keyboard, in the accent color.
 * @param w (Win*)
 * @param l (LayerId) the layer being painted
 * @param c (Canvas*)
 * @param t (const Theme*) of this layer
 * @return (void)
 */
void access_paint(Win* w, LayerId l, Canvas* c, const Theme* t) {
    if (!w->key || w->sw.shown)
        return;
    HitId h    = access_at(w);
    Rect r     = chrome_rect(w, h);
    Color ring = t->accent;
    if (rect_empty(r) || (is_row(h) && pick_quiet(w)))
        return;
    if (h.kind == H_SPLIT_BAR)
        return;
    if (h.kind == H_SIDE_EDGE) {
        ui_rrect(c, (Rect){r.x + r.w / 2 - 1.5f, r.y + 10, 3, r.h - 20}, 1.5f, ring);
        return;
    }
    if (l == L_TOAST) {
        Color ground = toast_color(t);
        ring         = color_fit(ring, &ground, 1, 3.1f);
    }
    if ((h.kind == H_PERMIT && h.i == PERMIT_ALLOW) || (h.kind == H_AGENT && h.i == AG_ALLOW))
        r = grow(r, 3.5f);
    canvas_save(c);
    if (win_side(w) && (is_row(h) || h.kind == H_TIDY) && !(h.kind == H_TAB && w->tabs.p[h.i]->fav))
        canvas_clip_rect(c, grow(w->g.list, 2));
    ui_border(c, r, h.kind == H_PILL || h.kind == H_PERMIT || is_row(h) ? 8 : 7, 2, ring);
    canvas_restore(c);
}
