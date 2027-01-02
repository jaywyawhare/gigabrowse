#include "keep_ui.h"
#include "match.h"
#include "searches.h"
#include "window_priv.h"
#include "keydown.h"
#include "os.h"
#include "phones.h"
#include <stdio.h>
#include <string.h>

/* clang-format off */
static const CommandRow commands[] = {
    {CMD_NEW_WINDOW, "New Window", "⌘N"},
    {CMD_QUICK, "New Quick Window", ""},
    {CMD_QUICK_KEEP, "Open This Page as a Tab", ""},
    {CMD_NEW_PRIVATE, "New Private Window", "⇧⌘N"},
    {CMD_REOPEN, "Reopen Closed Tab", "⇧⌘T"},
    {CMD_SPLIT, "Split View: Add a Page", "⌥⌘N"},
    {CMD_PANE_NEXT, "Split View: Next Page", "⌃⌘P"},
    {CMD_PANE_SWAP, "Split View: Swap with Next Page", "⌃⌘X"},
    {CMD_PANES_TURN, "Split View: Swap Rows and Columns", "⌃⌘T"},
    {CMD_PANES_EVEN, "Split View: Make Sizes Even", ""},
    {CMD_PANE_OUT, "Split View: Take This Page Out", "⌃⌘O"},
    {CMD_PANE_CLOSE, "Split View: Close This Page", "⌃⌘W"},
    {CMD_PANES_APART, "Split View: End", ""},
    {CMD_PIN, "Pin or Unpin Tab", "⌥⌘P"},
    {CMD_FAV, "Favorite: Add or Remove This Tab", "⌥⌘F"},
    {CMD_LOCK_SPACE, "Lock or Unlock This Space", ""},
    {CMD_PIP, "Picture in Picture", "⇧⌘P"},
    {CMD_READER, "Show or Hide Reader", "⌥⌘R"},
    {CMD_TIDY, "Tidy Up Tabs", "⇧⌘K"},
    {CMD_SLEEP_OTHERS, "Put Other Tabs to Sleep", ""},
    {CMD_COPY_URL, "Copy Address of This Page", "⇧⌘C"},
    {CMD_SPACE_NEW, "New Space", ""},
    {CMD_FOLDER_NEW, "New Folder", ""},
    {CMD_FOLDER_TAB, "New Folder with This Tab", ""},
    {CMD_PICK_ALL, "Select All Tabs", ""},
    {CMD_FOLDER_MOVE, "Move Tab to Folder", ""},
    {CMD_FOLDER_OUT, "Take Tab Out of Folder", ""},
    {CMD_FOLDERS_OPEN, "Expand All Folders", ""},
    {CMD_FOLDERS_SHUT, "Collapse All Folders", ""},
    {CMD_KEEP_3, "Keep Tab for 3 Days", "⇧⌘D"},
    {CMD_KEEP_1, "Keep Tab Until Tomorrow", ""},
    {CMD_KEEP_7, "Keep Tab for a Week", ""},
    {CMD_KEEP_DATE, "Keep Tab Until a Date", ""},
    {CMD_DONE, "Done With This Tab: Move to Archive", ""},
    {CMD_ARCHIVE, "Archive of Closed Tabs", ""},
    {CMD_BACKUPS, "Backups of Your Tabs", ""},
    {CMD_SPACE_NEXT, "Next Space", "⌃⌘→"},
    {CMD_SPACE_PREV, "Previous Space", "⌃⌘←"},
    {CMD_SIDEBAR, "Show or Hide Sidebar", "⌃⌘S"},
    {CMD_SIDEBAR_MODE, "Tabs in Sidebar or Along the Top", ""},
    {CMD_FULL_PAGE, "Full Page View: Hide Sidebar, Tabs and Toolbar", "⌥⌘S"},
    {CMD_COMPACT, "Sidebar: Compact or Comfortable", ""},
    {CMD_BLOCK_SITE, "Block Ads and Trackers on This Site, On or Off", ""},
    {CMD_FOLLOW_SITE, "Prevent Cross-Site Tracking on This Site, On or Off", ""},
    {CMD_SITE, "Site Settings", ""},
    {CMD_PERMISSIONS, "Permissions of Sites: Location, Camera, Notifications", ""},
    {CMD_STOP_RECORDING, "Stop Camera, Microphone and Location", ""},
    {CMD_STYLE_SITE, "Style This Site: Dark Page, Text Size, Font, Width", ""},
    {CMD_HIDE_ELEMENT, "Hide Element on This Site", ""},
    {CMD_THEME_AUTO, "Appearance: Match System", ""},
    {CMD_THEME_LIGHT, "Appearance: Light", ""},
    {CMD_THEME_DARK, "Appearance: Dark", ""},
    {CMD_TEXT_LARGER, "Larger Interface Text", ""},
    {CMD_TEXT_SMALLER, "Smaller Interface Text", ""},
    {CMD_REGION_NEXT, "Focus Next Part of Window", "F6"},
    {CMD_REGION_PREV, "Focus Previous Part of Window", "⇧F6"},
    {CMD_TAB_UP, "Move Tab Up", "⌥⌘↑"},
    {CMD_TAB_DOWN, "Move Tab Down", "⌥⌘↓"},
    {CMD_HISTORY, "Show All History", "⌘Y"},
    {CMD_CLEAR_HISTORY, "Clear History", ""},
    {CMD_CLEAR_SPACE, "Clear Sign-ins and Site Data of This Space", ""},
    {CMD_DOWNLOADS, "Downloads", "⌥⌘L"},
    {CMD_BOOKMARKS, "Edit Bookmarks", "⌥⌘B"},
    {CMD_BOOKMARK, "Keep This Page as a Bookmark", "⌘D"},
    {CMD_HIGHLIGHT, "Highlight Selection", "⇧⌘E"},
    {CMD_KEPT_COPY, "Open Kept Copy of This Page", ""},
    {CMD_FIND, "Find on Page", "⌘F"},
    {CMD_RELOAD, "Reload Page", "⌘R"},
    {CMD_DUP_TAB, "Duplicate Tab", ""},
    {CMD_MOVE_TAB_WINDOW, "Move Tab to New Window", ""},
    {CMD_SOURCE, "View Page Source", "⌥⌘U"},
    {CMD_INSPECT, "Inspect Page", "⌥⌘I"},
    {CMD_CONSOLE, "JavaScript Console", "⌥⌘J"},
    {CMD_DEV_SERVE, "Let Other Developer Tools Connect", ""},
    {CMD_SAVE_PAGE, "Save Page As", "⌘S"},
    {CMD_PAGE_MARKDOWN, "Copy Page as Markdown", ""},
    {CMD_TEXT_MARKDOWN, "Copy Selection as Markdown", ""},
    {CMD_SAVE_MARKDOWN, "Save Page as Markdown", ""},
    {CMD_TRANSLATE, "Translate Page", ""},
    {CMD_SHOW_ORIGINAL, "Show Original", ""},
    {CMD_PRINT, "Print or Save as PDF", "⌘P"},
    {CMD_OPEN_FILE, "Open File", "⌘O"},
    {CMD_FULLSCREEN, "Full Screen", "⌃⌘F"},
    {CMD_LINKS, "Links From Other Programs", ""},
    {CMD_AGENTS, "AI Agents", ""},
    {CMD_LIVE, "Live Folders", ""},
    {CMD_LIVE_FOLLOW, "Follow This Site in a Folder", ""},
    {CMD_LIVE_REFRESH, "Refresh Live Folders", ""},
    {CMD_IMPORT, "Import From Another Browser", ""},
    {CMD_PASSWORDS, "Passwords", ""},
    {CMD_PASSKEYS, "Passkeys", ""},
    {CMD_FILL_PASSWORD, "Fill Password on This Page", ""},
    {CMD_CODE_FROM_PAGE, "Add One-Time Code From This Page", ""},
    {CMD_AUTOFILL, "Addresses and Cards", ""},
    {CMD_SPELLING, "Check Spelling While Typing", ""},
    {CMD_EXTENSIONS, "Extensions", ""},
    {CMD_SYNC, "Sync With Your Other Devices", ""},
    {CMD_PHONE, "Connect a Phone", ""},
    {CMD_PHONE_SEND, "Send Page to Phone", ""},
    {CMD_SETTINGS, "Settings", "⌘,"},
    {CMD_NEW_TAB, "New Tab", "⌘T"},
    {CMD_CLOSE_TAB, "Close Tab", "⌘W"},
    {CMD_LOCATION, "Edit Address", "⌘L"},
    {CMD_BAR, "Command Bar", "⌘K"},
    {CMD_BACK, "Back", "⌘["},
    {CMD_FORWARD, "Forward", "⌘]"},
    {CMD_PEEK_OPEN, "Open Preview as Tab", "⌥⌘O"},
    {CMD_WELCOME, "Welcome", ""},
    {CMD_EXPORT_MARKS, "Export Bookmarks", ""},
    {CMD_SEARCH_ADD, "Add Search of This Site", ""},
    {CMD_SEARCHES, "Site Searches: Edit", ""},
    {CMD_PICTURE, "Take Picture of This Page", ""},
    {CMD_SHARE, "Share This Page", ""},
    {CMD_UPDATE, "Restart to Update", ""},
    {CMD_PRIVACY, "Privacy: What Is Sent and Kept", ""},
    {CMD_CREDITS, "Credits and Licenses", ""},
    {CMD_CRASHES, "Crash Reports", ""},
    {CMD_SHORTCUTS, "Keyboard Shortcuts", ""},
    {CMD_NEXT_TAB, "Show Next Tab", "⇧⌘]"},
    {CMD_PREV_TAB, "Show Previous Tab", "⇧⌘["},
    {CMD_CLOSE_WINDOW, "Close Window", "⇧⌘W"},
    {CMD_STOP, "Stop Loading", "⌘."},
    {CMD_RELOAD_HARD, "Reload Ignoring Cache", "⇧⌘R"},
    {CMD_FIND_NEXT, "Find Next", "⌘G"},
    {CMD_FIND_PREV, "Find Previous", "⇧⌘G"},
    {CMD_FIND_SELECTION, "Use Selection for Find", "⌘E"},
    {CMD_ZOOM_IN, "Zoom In", "⌘+"},
    {CMD_ZOOM_OUT, "Zoom Out", "⌘-"},
    {CMD_ZOOM_RESET, "Actual Size", "⌘0"},
    {CMD_BOOKMARKS_BAR, "Show or Hide Bookmarks Bar", "⇧⌘B"},
    {CMD_HOME, "New Tab Page", "⇧⌘H"},
    {CMD_TAB_RENAME, "Rename Tab", ""},
    {CMD_CLOSE_COPIES, "Close Duplicate Tabs", ""},
    {CMD_PASTE_GO, "Paste and Go", ""},
    {CMD_PASTE_SEARCH, "Paste and Search", ""},
    {CMD_COPY_MARKDOWN, "Copy Address as Markdown Link", ""},
    {CMD_COPY_CLEAN, "Copy Address Without Tracking Parts", ""},
    {CMD_SIGN_OUT, "Sign Out of This Site", ""},
    {CMD_ABOUT, "About " APP_NAME, ""},
    {CMD_QUIT, "Quit " APP_NAME, "⌘Q"},
};
/* clang-format on */

/**
 * Return a row of the table of commands.
 * @param i (int)
 * @return (const CommandRow*) NULL after the last
 */
const CommandRow* command_row(int i) {
    return (size_t)i < ARRAY_LEN(commands) ? &commands[i] : NULL;
}

/**
 * Open the address field on its card, empty, to make a new tab or add a page to the view.
 * @param w (Win*)
 * @param mode (BarMode)
 * @return (void)
 */
void bar_open(Win* w, BarMode mode) {
    win_close_popups(w);
    bar_search_drop(w);
    w->bar = (u8)mode;
    field_set(&w->cmd, S(""), false);
    win_focus(w, FOCUS_ADDR);
    bar_offer(w, S(""));
}

/**
 * Tell whether every word of what was typed begins a word of a title.
 * @param title (Str)
 * @param q (Str)
 * @return (bool)
 */
static bool begins_words(Str title, Str q) {
    for (size_t i = 0; i < q.n;) {
        while (i < q.n && ch_ws(q.p[i]))
            i++;
        size_t a = i;
        while (i < q.n && !ch_ws(q.p[i]))
            i++;
        Str word   = str_sub(q, a, i);
        bool found = !word.n;
        for (size_t k = 0; k + word.n <= title.n && !found; k++)
            found = (!k || ch_ws(title.p[k - 1])) && str_ieq(str_sub(title, k, k + word.n), word);
        if (!found)
            return false;
    }
    return true;
}

/**
 * Tell whether a tab can be found by its title: not the one in front, an empty one, one behind a
 * lock, or a favorite that is not in use here.
 * @param w (Win*)
 * @param t (const Tab*) of that window
 * @return (bool)
 */
bool bar_lists_tab(Win* w, const Tab* t) {
    const Tab* base = win_base(w);
    const bool here = t == base || (w->bar == BAR_SPLIT && t->split && t->split == base->split);
    return !here && !tab_shut(t) && !pages_is_new_tab(str_c(t->url)) &&
           !(t->fav && tab_off(t) && !tab_shown(w, t));
}

/**
 * Offer the tabs of the window that match, the most recent ones when nothing is typed.
 * @param w (Win*)
 * @param q (Str)
 * @param now (f64) wall_ms
 * @return (void)
 */
static void offer_tabs(Win* w, Str q, f64 now) {
    Words words;
    words_parse(&words, q);
    for (size_t i = 0; i < w->tabs.n; i++) {
        Tab* t = w->tabs.p[i];
        Str u = str_c(t->url), title = tab_label(t);
        f64 age = (now - t->seen) / 6e4;
        if (!bar_lists_tab(w, t) || (q.n && !(words_score(&words, title, u) > 0) &&
                                     !(words_score(&words, str_c(t->title), u) > 0)))
            continue;
        omni_offer(&w->omni, SUG_TAB, title, u, t->id,
                   (w->bar == BAR_SPLIT ? OMNI_FIRST : 90) + 30 / (1 + age));
    }
    words_free(&words);
}

/**
 * Offer the commands that match what was typed.
 * @param w (Win*)
 * @param q (Str) at least two characters
 * @return (void)
 */
static void offer_commands(Win* w, Str q) {
    int n = 0;
    for (size_t i = 0; i < ARRAY_LEN(commands) && n < 3; i++) {
        Str title = str_c(phones_title(commands[i].cmd, commands[i].title, os_brand.mobile));
        bool ck;
        const Str said = tr_text(title);
        if (!(begins_words(said, q) || begins_words(title, q)) ||
            !win_command_enabled(w, commands[i].cmd, &ck))
            continue;
        bool first = str_ieq(str_sub(said, 0, MIN(q.n, said.n)), q) ||
                     str_ieq(str_sub(title, 0, MIN(q.n, title.n)), q);
        char url[24];
        snprintf(url, sizeof url, "command:%d", commands[i].cmd);
        omni_offer(&w->omni, SUG_CMD, said, str_c(url), commands[i].cmd,
                   (first ? 85 : 45) - (f64)n++);
    }
}

/**
 * Add tabs and commands to the suggestions for what was typed.
 * @param w (Win*)
 * @param typed (Str)
 * @return (void)
 */
void bar_offer(Win* w, Str typed) {
    Str q = str_trim(typed);
    if (!q.n && w->bar == BAR_EDIT)
        return;
    if (w->bar == BAR_FOLDER) {
        char* keep = str_dupz(typed);
        omni_clear(&w->omni);
        w->omni.typed = keep;
        folders_offer(w, str_trim(str_c(keep)));
    } else
        offer_tabs(w, q, wall_ms());
    if (q.n >= 2 && (w->bar == BAR_EDIT || w->bar == BAR_NEW_TAB)) {
        offer_commands(w, q);
        folders_offer(w, q);
        keeps_offer(w, q);
    }
    w->omni.open = w->omni.n > 0;
    win_dirty(w, DIRTY_UI);
}

/**
 * Return the tab of the window with an id, or NULL.
 * @param w (const Win*)
 * @param id (int)
 * @return (Tab*)
 */
static Tab* tab_by_id(const Win* w, int id) {
    for (size_t i = 0; i < w->tabs.n; i++)
        if (w->tabs.p[i]->id == id)
            return w->tabs.p[i];
    return NULL;
}

/**
 * Offer the one search there is while the address field searches a site.
 * @param w (Win*) whose field searches one
 * @return (void)
 */
void bar_search_edited(Win* w) {
    const int engine = w->searching - 1;
    Str words        = str_trim(buf_str(&addr_field(w)->text));
    Buf url          = {0};
    omni_clear(&w->omni);
    if (words.n) {
        engine_url(engine, words, &url);
        omni_offer(&w->omni, SUG_SITE, words, buf_str(&url), engine, OMNI_FIRST);
        w->omni.open = true;
    }
    buf_free(&url);
    win_dirty(w, DIRTY_UI);
}

/**
 * Make the address field search the site that was named in it.
 * @param w (Win*)
 * @param engine (int)
 * @return (void)
 */
static void take_search(Win* w, int engine) {
    w->searching = engine + 1;
    field_set(addr_field(w), S(""), false);
    addr_edited(w, false);
    access_say(w, tr("Search %s"), engine_name(engine));
}

/**
 * Search the site that is offered for what was typed.
 * @param w (Win*)
 * @return (bool) false when none is
 */
bool bar_complete_search(Win* w) {
    for (int i = 0; w->bar != BAR_FOLDER && w->omni.open && i < w->omni.n; i++)
        if (w->omni.s[i].kind == SUG_SITE && !*w->omni.s[i].url) {
            take_search(w, w->omni.s[i].tab);
            return true;
        }
    return false;
}

/**
 * Forget that the address field searches a site, so that its words are not taken for an address.
 * @param w (Win*)
 * @return (void)
 */
void bar_search_drop(Win* w) {
    if (!w->searching)
        return;
    w->searching = 0;
    if (w->bar == BAR_EDIT && win_tab(w))
        win_tab(w)->addr_dirty = false;
}

/**
 * Leave the search of a site: by Escape, or by deleting when no words are left.
 * @param w (Win*)
 * @param cmd (Str) an editing command
 * @return (bool)
 */
bool bar_search_key(Win* w, Str cmd) {
    const bool escape = str_eq(cmd, S("cancelOperation")) || str_eq(cmd, S("cancel"));
    if (!w->searching || !(escape || (str_starts(cmd, S("delete")) && !addr_field(w)->text.n)))
        return false;
    w->searching = 0;
    addr_edited(w, false);
    return true;
}

/**
 * Return how wide the name of the searched site is before the field.
 * @param w (const Win*) whose field searches one
 * @param label (Buf*) gets the text
 * @return (f32)
 */
static f32 search_chip(const Win* w, Buf* label) {
    buf_printf(label, tr("Search %s"), engine_name(w->searching - 1));
    return MIN(200, ui_text_w(buf_str(label), T_SMALL)) + 16;
}

/**
 * Give the name of the searched site its room at the start of the address field.
 * @param w (const Win*)
 * @param g (Geom*) with the field placed
 * @return (void)
 */
void bar_search_place(const Win* w, Geom* g) {
    Buf label = {0};
    if (w->searching) {
        const f32 taken = search_chip(w, &label) + 6;
        g->addr_text.x += taken;
        g->addr_text.w = MAX(10, g->addr_text.w - taken);
    }
    buf_free(&label);
}

/**
 * Draw the name of the searched site before the field.
 * @param w (const Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void bar_search_paint(const Win* w, Canvas* c, const Theme* t) {
    Buf label = {0};
    if (w->searching) {
        const Rect a   = w->g.addr_text;
        const f32 wide = search_chip(w, &label);
        const Rect r   = {a.x - wide - 6, a.y + a.h / 2 - 12, wide, 24};
        ui_rrect(c, r, 6, t->hover);
        ui_text(c, (Rect){r.x + 8, r.y, r.w - 15, r.h}, buf_str(&label), T_SMALL, t->text, TX_FADE);
    }
    buf_free(&label);
}

/**
 * Load an address in the active tab or a new one.
 * @param w (Win*)
 * @param url (Str)
 * @param mode (BarMode) of the bar it was typed in
 * @param new_tab (bool)
 * @return (void)
 */
void bar_go(Win* w, Str url, BarMode mode, bool new_tab) {
    bool alone = w->quick || pages_is_new_tab(tab_url(win_tab(w)));
    if (!new_tab && (mode == BAR_EDIT || (mode == BAR_NEW_TAB && alone)))
        win_navigate(w, url);
    else if (w->cover && locks_elsewhere(w->space) < 0)
        locks_refuse(w, CMD_NEW_TAB);
    else
        win_open(w, url, true, mode == BAR_NEW_TAB ? -1 : w->active + 1);
}

/**
 * Do what a suggestion says, or load what was typed when there is none.
 * @param w (Win*)
 * @param row (int) -1 for the text itself
 * @param new_tab (bool) keep the page of the active tab
 * @return (void)
 */
void bar_run(Win* w, int row, bool new_tab) {
    BarMode mode = (BarMode)w->bar;
    Tab* t       = win_tab(w);
    Buf url      = {0};
    int kind = SUG_URL, id = 0;
    if (row >= 0 && row < w->omni.n) {
        kind = w->omni.s[row].kind;
        id   = w->omni.s[row].tab;
        buf_puts(&url, str_c(w->omni.s[row].url));
        if (kind == SUG_SITE && !url.n) {
            take_search(w, id);
            return;
        }
    } else if (mode != BAR_FOLDER && !w->searching)
        omni_classify(buf_str(&addr_field(w)->text), app.prof.set.engine, &url);
    if (!url.n)
        return;
    if (kind == SUG_TAB || kind == SUG_CMD || kind == SUG_FOLDER || new_tab || mode != BAR_EDIT) {
        t->addr_dirty = false;
        win_focus(w, FOCUS_PAGE);
        win_close_popups(w);
    }
    Tab* other = kind == SUG_TAB ? tab_by_id(w, id) : NULL;
    if (kind == SUG_CMD)
        win_command(w, id);
    else if (kind == SUG_FOLDER)
        folder_picked(w, id, buf_str(&url), mode == BAR_FOLDER);
    else if (mode == BAR_SPLIT) {
        if (!other)
            other = win_open(w, buf_str(&url), false, w->active + 1);
        panes_join(w, other);
    } else if (other)
        win_select(w, tabs_find(w, other));
    else
        bar_go(w, buf_str(&url), mode, new_tab);
    buf_free(&url);
}
