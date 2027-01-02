#include "keys.h"
#include "keydown.h"
#include "os.h"
#include "shell.h"
#include "unicode.h"
#include <stdio.h>

static const struct {
    u8 mod;
    const char *glyph, *word, *spoken, *typed;
} mod_names[] = {{KEY_CTRL, "⌃", "control", "Control", "ctrl"},
                 {KEY_ALT, "⌥", "option", "Option", "alt"},
                 {KEY_SHIFT, "⇧", "shift", "Shift", "shift"},
                 {KEY_META, "⌘", "command", "Command", "cmd"}};

static const struct {
    u32 key;
    const char *glyph, *word, *spoken;
} key_names[] = {{KEY_LEFT, "←", "left", "Left Arrow"},
                 {KEY_RIGHT, "→", "right", "Right Arrow"},
                 {KEY_UP, "↑", "up", "Up Arrow"},
                 {KEY_DOWN, "↓", "down", "Down Arrow"},
                 {KEY_TAB, "⇥", "tab", "Tab"},
                 {KEY_RETURN, "↩", "return", "Return"},
                 {KEY_ESC, "⎋", "escape", "Escape"},
                 {KEY_BACK, "⌫", "delete", "Delete"},
                 {KEY_DELETE, "⌦", "forward-delete", "Forward Delete"},
                 {KEY_SPACE, "Space", "space", "Space"},
                 {KEY_HOME, "↖", "home", "Home"},
                 {KEY_END, "↘", "end", "End"},
                 {KEY_PAGE_UP, "⇞", "page-up", "Page Up"},
                 {KEY_PAGE_DOWN, "⇟", "page-down", "Page Down"}};

/* clang-format off */
static const char TABS[] = "Tabs", SIDE[] = "Sidebar and spaces", SITE[] = "This page and site",
    ADDRESS[] = "Addresses", GO[] = "History, bookmarks and files", LOOK[] = "Window and appearance";

static const struct {
    int cmd;
    const char *group, *id;
} places[] = {
    {CMD_NEW_TAB, TABS, "new-tab"},
    {CMD_CLOSE_TAB, TABS, "close-tab"},
    {CMD_REOPEN, TABS, "reopen-tab"},
    {CMD_NEXT_TAB, TABS, "next-tab"},
    {CMD_PREV_TAB, TABS, "previous-tab"},
    {CMD_PIN, TABS, "pin-tab"},
    {CMD_KEEP_3, TABS, "keep-3-days"},
    {CMD_KEEP_1, TABS, "keep-until-tomorrow"},
    {CMD_KEEP_7, TABS, "keep-a-week"},
    {CMD_KEEP_DATE, TABS, "keep-until-date"},
    {CMD_DONE, TABS, "done-with-tab"},
    {CMD_TAB_RENAME, TABS, "rename-tab"},
    {CMD_DUP_TAB, TABS, "duplicate-tab"},
    {CMD_SPLIT, TABS, "split-view"},
    {CMD_PANE_NEXT, TABS, "next-pane"},
    {CMD_PANE_SWAP, TABS, "swap-panes"},
    {CMD_PANES_TURN, TABS, "turn-split-view"},
    {CMD_PANES_EVEN, TABS, "even-split-view"},
    {CMD_PANE_OUT, TABS, "pane-to-tab"},
    {CMD_PANE_CLOSE, TABS, "close-pane"},
    {CMD_PANES_APART, TABS, "end-split-view"},
    {CMD_PEEK_OPEN, TABS, "keep-preview"},
    {CMD_TIDY, TABS, "tidy-tabs"},
    {CMD_CLOSE_COPIES, TABS, "close-duplicates"},
    {CMD_PICK_ALL, TABS, "select-all-tabs"},
    {CMD_SLEEP_OTHERS, TABS, "sleep-tabs"},
    {CMD_TAB_UP, TABS, "move-tab-up"},
    {CMD_TAB_DOWN, TABS, "move-tab-down"},
    {CMD_MOVE_TAB_WINDOW, TABS, "tab-to-window"},
    {CMD_TAB_1, TABS, "tab-"},
    {CMD_SIDEBAR, SIDE, "sidebar"},
    {CMD_SIDEBAR_MODE, SIDE, "tabs-in-sidebar"},
    {CMD_COMPACT, SIDE, "compact-sidebar"},
    {CMD_FOLDER_NEW, SIDE, "new-folder"},
    {CMD_FOLDER_TAB, SIDE, "folder-with-tab"},
    {CMD_FOLDER_MOVE, SIDE, "move-to-folder"},
    {CMD_FOLDER_OUT, SIDE, "out-of-folder"},
    {CMD_FOLDERS_OPEN, SIDE, "expand-folders"},
    {CMD_FOLDERS_SHUT, SIDE, "collapse-folders"},
    {CMD_SPACE_NEW, SIDE, "new-space"},
    {CMD_SPACE_NEXT, SIDE, "next-space"},
    {CMD_SPACE_PREV, SIDE, "previous-space"},
    {CMD_SPACE_1, SIDE, "space-"},
    {CMD_LOCATION, ADDRESS, "edit-address"},
    {CMD_BAR, ADDRESS, "command-bar"},
    {CMD_COPY_URL, ADDRESS, "copy-address"},
    {CMD_COPY_MARKDOWN, ADDRESS, "copy-as-markdown"},
    {CMD_COPY_CLEAN, ADDRESS, "copy-without-tracking"},
    {CMD_PASTE_GO, ADDRESS, "paste-and-go"},
    {CMD_PASTE_SEARCH, ADDRESS, "paste-and-search"},
    {CMD_BACK, SITE, "back"},
    {CMD_FORWARD, SITE, "forward"},
    {CMD_RELOAD, SITE, "reload"},
    {CMD_RELOAD_HARD, SITE, "reload-without-cache"},
    {CMD_STOP, SITE, "stop"},
    {CMD_FIND, SITE, "find"},
    {CMD_FIND_NEXT, SITE, "find-next"},
    {CMD_FIND_PREV, SITE, "find-previous"},
    {CMD_FIND_SELECTION, SITE, "find-selection"},
    {CMD_ZOOM_IN, SITE, "zoom-in"},
    {CMD_ZOOM_OUT, SITE, "zoom-out"},
    {CMD_ZOOM_RESET, SITE, "actual-size"},
    {CMD_READER, SITE, "reader"},
    {CMD_SITE, SITE, "site-settings"},
    {CMD_SIGN_OUT, SITE, "sign-out"},
    {CMD_PERMISSIONS, SITE, "permissions"},
    {CMD_STOP_RECORDING, SITE, "stop-recording"},
    {CMD_BLOCK_SITE, SITE, "block-on-site"},
    {CMD_FOLLOW_SITE, SITE, "prevent-tracking-on-site"},
    {CMD_PIP, SITE, "picture-in-picture"},
    {CMD_STYLE_SITE, SITE, "style-site"},
    {CMD_HIDE_ELEMENT, SITE, "hide-element"},
    {CMD_FILL_PASSWORD, SITE, "fill-password"},
    {CMD_CODE_FROM_PAGE, SITE, "add-one-time-code"},
    {CMD_SPELLING, SITE, "check-spelling"},
    {CMD_SAVE_PAGE, SITE, "save-page"},
    {CMD_PAGE_MARKDOWN, SITE, "copy-page-as-markdown"},
    {CMD_SAVE_MARKDOWN, SITE, "save-page-as-markdown"},
    {CMD_TEXT_MARKDOWN, SITE, "copy-selection-as-markdown"},
    {CMD_HIGHLIGHT, SITE, "highlight"},
    {CMD_TRANSLATE, SITE, "translate-page"},
    {CMD_SHOW_ORIGINAL, SITE, "show-original"},
    {CMD_KEPT_COPY, SITE, "kept-copy"},
    {CMD_PRINT, SITE, "print"},
    {CMD_PICTURE, SITE, "picture-of-page"},
    {CMD_SHARE, SITE, "share"},
    {CMD_PHONE_SEND, SITE, "send-to-phone"},
    {CMD_SEARCH_ADD, SITE, "add-search"},
    {CMD_SOURCE, SITE, "page-source"},
    {CMD_INSPECT, SITE, "inspect"},
    {CMD_CONSOLE, SITE, "console"},
    {CMD_DEV_SERVE, SITE, "developer-tools-connect"},
    {CMD_HISTORY, GO, "history"},
    {CMD_CLEAR_HISTORY, GO, "clear-history"},
    {CMD_ARCHIVE, GO, "archive"},
    {CMD_BACKUPS, GO, "backups"},
    {CMD_SYNC, GO, "sync"},
    {CMD_PHONE, GO, "phone"},
    {CMD_BOOKMARK, GO, "bookmark"},
    {CMD_BOOKMARKS, GO, "bookmarks"},
    {CMD_BOOKMARKS_BAR, GO, "bookmarks-bar"},
    {CMD_DOWNLOADS, GO, "downloads"},
    {CMD_OPEN_FILE, GO, "open-file"},
    {CMD_LINKS, GO, "links"},
    {CMD_EXTENSIONS, GO, "extensions"},
    {CMD_AGENTS, GO, "agents"},
    {CMD_LIVE, SIDE, "live-folders"},
    {CMD_LIVE_FOLLOW, SIDE, "follow-site"},
    {CMD_LIVE_REFRESH, SIDE, "refresh-live-folders"},
    {CMD_PASSWORDS, GO, "passwords"},
    {CMD_AUTOFILL, GO, "autofill"},
    {CMD_PASSKEYS, GO, "passkeys"},
    {CMD_HOME, GO, "new-tab-page"},
    {CMD_IMPORT, GO, "import"},
    {CMD_EXPORT_MARKS, GO, "export-bookmarks"},
    {CMD_SEARCHES, GO, "site-searches"},
    {CMD_NEW_WINDOW, LOOK, "new-window"},
    {CMD_NEW_PRIVATE, LOOK, "new-private-window"},
    {CMD_QUICK, LOOK, "new-quick-window"},
    {CMD_QUICK_KEEP, LOOK, "keep-quick-page"},
    {CMD_CLOSE_WINDOW, LOOK, "close-window"},
    {CMD_FULLSCREEN, LOOK, "full-screen"},
    {CMD_FULL_PAGE, LOOK, "full-page-view"},
    {CMD_REGION_NEXT, LOOK, "focus-next"},
    {CMD_REGION_PREV, LOOK, "focus-previous"},
    {CMD_THEME_AUTO, LOOK, "theme-system"},
    {CMD_THEME_LIGHT, LOOK, "theme-light"},
    {CMD_THEME_DARK, LOOK, "theme-dark"},
    {CMD_TEXT_LARGER, LOOK, "larger-text"},
    {CMD_TEXT_SMALLER, LOOK, "smaller-text"},
    {CMD_SETTINGS, LOOK, "settings"},
    {CMD_SHORTCUTS, LOOK, "shortcuts"},
    {CMD_WELCOME, LOOK, "welcome"},
    {CMD_UPDATE, LOOK, "restart-to-update"},
    {CMD_PRIVACY, LOOK, "privacy"},
    {CMD_CREDITS, LOOK, "credits"},
    {CMD_CRASHES, LOOK, "crash-reports"},
    {CMD_ABOUT, LOOK, "about"},
    {CMD_QUIT, LOOK, "quit"},
};

typedef struct KeyGiven {
    int cmd;
    const char* keys;
} KeyGiven;

static const KeyGiven own_more[] = {{CMD_ZOOM_IN, "⌘="}};

static const KeyGiven sidebar_keys[] = {
    {CMD_PIN, "⌘D"},
    {CMD_SIDEBAR, "⌘S"},
    {CMD_SAVE_PAGE, "⇧⌘S"},
    {CMD_NEXT_TAB, "⌥⌘↓"},
    {CMD_NEXT_TAB, "⇧⌘]"},
    {CMD_PREV_TAB, "⌥⌘↑"},
    {CMD_PREV_TAB, "⇧⌘["},
    {CMD_SPACE_NEXT, "⌥⌘→"},
    {CMD_SPACE_PREV, "⌥⌘←"},
    {CMD_SPACE_1, "⌃1"},
    {CMD_SPACE_1 + 1, "⌃2"},
    {CMD_SPACE_1 + 2, "⌃3"},
    {CMD_SPACE_1 + 3, "⌃4"},
    {CMD_SPACE_1 + 4, "⌃5"},
    {CMD_SPACE_1 + 5, "⌃6"},
    {CMD_SPACE_1 + 6, "⌃7"},
    {CMD_SPACE_1 + 7, "⌃8"},
    {CMD_SPACE_1 + 8, "⌃9"},
    {CMD_SPLIT, "⌃⇧="},
    {CMD_DOWNLOADS, "⇧⌘J"},
    {CMD_COPY_MARKDOWN, "⌥⇧⌘C"},
    {CMD_TAB_UP, "⌥⇧⌘↑"},
    {CMD_TAB_DOWN, "⌥⇧⌘↓"},
};

typedef struct KeyUse {
    const char *keys, *what;
} KeyUse;

static const KeyUse fixed[] = {
    {"⌘C", "Copy"},           {"⌘X", "Cut"},
    {"⌘V", "Paste"},          {"⌥⇧⌘V", "Paste and Match Style"},
    {"⌘A", "Select All"},     {"⌘Z", "Undo"},
    {"⇧⌘Z", "Redo"},          {"⌘H", "Hide"},
    {"⌥⌘H", "Hide Others"},   {"⌘M", "Minimize"},
    {"⌃⇥", "Tab Used Last"},  {"⌃⇧⇥", "Tab Used Last, Backwards"},
};

static const KeyUse wanted[] = {
    {"⌘B", "make text bold"},              {"⌘I", "make text italic"},
    {"⌘U", "underline text"},              {"⌘K", "add a link or search"},
    {"⌘S", "save what you write"},         {"⌘P", "print"},
    {"⌘/", "list their own shortcuts"},    {"⌘↩", "send what you write"},
    {"⌘←", "go to the start of a line"},   {"⌘→", "go to the end of a line"},
    {"⌘↑", "go to the top"},               {"⌘↓", "go to the end"},
    {"⇧⌘←", "select to the start of a line"}, {"⇧⌘→", "select to the end of a line"},
    {"⇧⌘↑", "select to the top"},          {"⇧⌘↓", "select to the end"},
    {"⌘⌫", "delete to the start of a line"},
    {"⌃A", "go to the start of a line"},   {"⌃E", "go to the end of a line"},
    {"⌃F", "go one letter on"},            {"⌃B", "go one letter back"},
    {"⌃N", "go down a line"},              {"⌃P", "go up a line"},
    {"⌃D", "delete the next letter"},      {"⌃H", "delete a letter"},
    {"⌃K", "delete the rest of a line"},   {"⌃T", "swap two letters"},
    {"⌃O", "add a line"},                  {"⌃V", "go down a page"},
};
/* clang-format on */

/**
 * Append a combination, taking its names from one column of the tables.
 * @param k (KeyCombo)
 * @param how (int) 0 glyphs, 1 words of the settings file, 2 spoken words
 * @param out (Buf*)
 * @return (void)
 */
static void combo_put(KeyCombo k, int how, Buf* out) {
    static const char between[] = {0, '+', '-'};
    if (!k.key)
        return;
    for (size_t i = 0; i < ARRAY_LEN(mod_names); i++)
        if (k.mods & mod_names[i].mod) {
            const char* names[] = {mod_names[i].glyph, mod_names[i].word, mod_names[i].spoken};
            buf_puts(out, str_c(names[how]));
            if (how)
                buf_putc(out, between[how]);
        }
    for (size_t i = 0; i < ARRAY_LEN(key_names); i++)
        if (key_names[i].key == k.key) {
            const char* names[] = {key_names[i].glyph, key_names[i].word, key_names[i].spoken};
            buf_puts(out, str_c(names[how]));
            return;
        }
    if (k.key >= KEY_F1 && k.key <= KEY_F20) {
        buf_printf(out, how == 1 ? "f%d" : "F%d", (int)(k.key - KEY_F1) + 1);
        return;
    }
    char c[4];
    int n = utf8_put(c, how == 1 ? k.key : uc_simple_upper(k.key));
    buf_puts(out, str_n(c, (size_t)n));
}

/**
 * Append a combination as menus write it.
 * @param k (KeyCombo)
 * @param out (Buf*)
 * @return (void)
 */
void combo_glyphs(KeyCombo k, Buf* out) { combo_put(k, 0, out); }

/**
 * Append a combination as the settings file has it.
 * @param k (KeyCombo)
 * @param out (Buf*)
 * @return (void)
 */
void combo_text(KeyCombo k, Buf* out) { combo_put(k, 1, out); }

/**
 * Append a combination in words.
 * @param k (KeyCombo)
 * @param out (Buf*)
 * @return (void)
 */
void combo_spell(KeyCombo k, Buf* out) { combo_put(k, 2, out); }

/**
 * Tell whether a combination can be a shortcut: a character needs Command or Control, or typing it
 * would run the command.
 * @param k (KeyCombo)
 * @return (bool)
 */
bool combo_fits(KeyCombo k) {
    if (k.key >= KEY_F1 && k.key <= KEY_F20)
        return true;
    bool named = false;
    for (size_t i = 0; i < ARRAY_LEN(key_names); i++)
        named |= key_names[i].key == k.key;
    bool letter = k.key > ' ' && k.key != 0x7F && !(k.key >= 0x80 && k.key < 0xA1) &&
                  !(k.key >= 0xD800 && k.key <= KEY_FUNCTION_LAST) && k.key <= 0x10FFFF;
    return (named || letter) && k.mods & (KEY_META | KEY_CTRL);
}

/**
 * Take a word or a glyph from the front of a string; a word ends at a plus sign or the end.
 * @param s (Str*)
 * @param glyph (const char*)
 * @param word (const char*)
 * @param modifier (bool) something has to follow
 * @return (bool)
 */
static bool take_name(Str* s, const char* glyph, const char* word, bool modifier) {
    Str g = str_c(glyph), w = str_c(word);
    if (str_starts(*s, g) && s->n > g.n == modifier) {
        *s = str_sub(*s, g.n, s->n);
        return true;
    }
    if (s->n < w.n + modifier || !str_ieq(str_sub(*s, 0, w.n), w) ||
        (modifier ? s->p[w.n] != '+' : s->n != w.n))
        return false;
    *s = str_sub(*s, w.n + modifier, s->n);
    return true;
}

/**
 * Read the key at the end of a combination.
 * @param s (Str) one character, or the name of a key
 * @return (u32) 0 when it is none
 */
static u32 key_parse(Str s) {
    for (size_t i = 0; i < ARRAY_LEN(key_names); i++)
        if (take_name(&s, key_names[i].glyph, key_names[i].word, false))
            return key_names[i].key;
    if (s.n > 1 && ch_lower(s.p[0]) == 'f' && ch_digit(s.p[1])) {
        int n = s.p[1] - '0';
        if (s.n == 3 && ch_digit(s.p[2]))
            n = n * 10 + s.p[2] - '0';
        return n >= 1 && n <= 20 && s.n == (n > 9 ? 3u : 2u) ? KEY_F1 + (u32)n - 1 : 0;
    }
    if (!s.n)
        return 0;
    const char* p = s.p;
    u32 cp        = utf8_next(&p, s.p + s.n);
    return p == s.p + s.n && cp != 0xFFFD ? uc_simple_lower(cp) : 0;
}

/**
 * Read a combination written with glyphs or in the words of the settings file.
 * @param s (Str)
 * @param out (KeyCombo*)
 * @return (bool) false for what cannot be a shortcut
 */
bool combo_parse(Str s, KeyCombo* out) {
    *out       = (KeyCombo){0};
    bool found = true;
    while (found) {
        found = false;
        for (size_t i = 0; i < ARRAY_LEN(mod_names) && !found; i++)
            if (!(out->mods & mod_names[i].mod) &&
                (take_name(&s, mod_names[i].glyph, mod_names[i].word, true) ||
                 take_name(&s, mod_names[i].glyph, mod_names[i].typed, true))) {
                out->mods |= mod_names[i].mod;
                found = true;
            }
    }
    out->key = key_parse(s);
    return out->key && combo_fits(*out);
}

/**
 * Tell whether two combinations are the same.
 * @param a (KeyCombo)
 * @param b (KeyCombo)
 * @return (bool)
 */
static bool same(KeyCombo a, KeyCombo b) { return a.key == b.key && a.mods == b.mods; }

/**
 * Tell whether a character is of an alphabet that is not Latin, so that the place of its key says
 * more about a shortcut than the character does.
 * @param c (u32)
 * @return (bool)
 */
static bool foreign(u32 c) { return c >= 0x250 && !(c >= 0xE000 && c <= KEY_FUNCTION_LAST); }

/**
 * Return the combination that a key press is, in the form that also works with other layouts.
 * @param p (const KeyPress*)
 * @return (KeyCombo) key 0 for a key that types nothing
 */
KeyCombo combo_of(const KeyPress* p) {
    u32 key = p->plain && !foreign(p->plain) ? p->plain : p->place;
    return (KeyCombo){uc_simple_lower(key), p->mods};
}

static VEC(KeyRow) rows;
static bool ready;

/**
 * Return the settings with the choices of the user.
 * @return (Settings*)
 */
static Settings* chosen(void) { return &app_home()->prof.set; }

/**
 * Return the row of a command, or NULL.
 * @param cmd (int)
 * @return (KeyRow*)
 */
static KeyRow* row_of(int cmd) {
    for (size_t i = 0; i < rows.n; i++)
        if (rows.p[i].cmd == cmd)
            return &rows.p[i];
    return NULL;
}

/**
 * Return the command whose row has a combination.
 * @param k (KeyCombo)
 * @return (int) 0 when it is free
 */
static int holder(KeyCombo k) {
    for (size_t i = 0; k.key && i < rows.n; i++)
        if (same(rows.p[i].k[0], k) || same(rows.p[i].k[1], k))
            return rows.p[i].cmd;
    return 0;
}

/**
 * Give a command a combination that is written with glyphs, unless another one has it or the
 * command has two.
 * @param g (KeyGiven)
 * @return (void)
 */
static void give(KeyGiven g) {
    KeyCombo k;
    KeyRow* r = row_of(g.cmd);
    if (!r || r->own || !combo_parse(str_c(g.keys), &k) || holder(k))
        return;
    if (!r->k[0].key)
        r->k[0] = k;
    else if (!r->k[1].key)
        r->k[1] = k;
}

/**
 * Append the row of a command.
 * @param cmd (int)
 * @param group (const char*)
 * @param id (const char*) or NULL
 * @param title (const char*)
 * @return (void)
 */
static void row_add(int cmd, const char* group, const char* id, const char* title) {
    KeyRow r = {.cmd = cmd, .group = group};
    snprintf(r.title, sizeof r.title, "%s", title);
    if (id)
        snprintf(r.id, sizeof r.id, "%s", id);
    size_t n = 0;
    for (const char* s = title; !id && *s && n + 1 < sizeof r.id; s++)
        if (ch_alpha(*s) || ch_digit(*s))
            r.id[n++] = (char)ch_lower(*s);
        else if (n && r.id[n - 1] != '-')
            r.id[n++] = '-';
    vec_push(&rows, r);
}

/**
 * Append the rows of the nine tabs or the nine spaces.
 * @param cmd (int) CMD_TAB_1 or CMD_SPACE_1
 * @param group (const char*)
 * @param id (const char*) what the ids begin with
 * @return (void)
 */
static void rows_nine(int cmd, const char* group, const char* id) {
    char name[16], title[80];
    for (int i = 0; i < 9; i++) {
        snprintf(name, sizeof name, "%s%d", id, i + 1);
        snprintf(title, sizeof title, cmd == CMD_TAB_1 ? "Go to Tab %d" : "Go to Space %d", i + 1);
        row_add(cmd + i, group, name, cmd + i == CMD_TAB_9 ? "Go to Last Tab" : title);
    }
}

/**
 * Return the title of a command in the language of the interface, until the next call for a tab or
 * a space.
 * @param r (const KeyRow*)
 * @return (const char*)
 */
const char* keys_title(const KeyRow* r) {
    static char text[80];
    if (r->cmd >= CMD_TAB_1 && r->cmd < CMD_TAB_9)
        snprintf(text, sizeof text, tr("Go to Tab %d"), r->cmd - CMD_TAB_1 + 1);
    else if (r->cmd >= CMD_SPACE_1 && r->cmd <= CMD_SPACE_9)
        snprintf(text, sizeof text, tr("Go to Space %d"), r->cmd - CMD_SPACE_1 + 1);
    else
        return tr(r->title);
    return text;
}

/**
 * List all commands, without shortcuts yet.
 * @return (void)
 */
static void rows_build(void) {
    const CommandRow* c;
    rows.n = 0;
    for (size_t i = 0; i < ARRAY_LEN(places); i++)
        if (places[i].cmd == CMD_TAB_1 || places[i].cmd == CMD_SPACE_1)
            rows_nine(places[i].cmd, places[i].group, places[i].id);
        else
            for (int k = 0; (c = command_row(k)); k++)
                if (c->cmd == places[i].cmd)
                    row_add(c->cmd, places[i].group, places[i].id, c->title);
    for (int k = 0; (c = command_row(k)); k++)
        if (!row_of(c->cmd))
            row_add(c->cmd, "More", NULL, c->title);
}

/**
 * Tell whether the sidebar set says something about a command.
 * @param cmd (int)
 * @return (bool)
 */
static bool in_sidebar_keys(int cmd) {
    for (size_t i = 0; i < ARRAY_LEN(sidebar_keys); i++)
        if (sidebar_keys[i].cmd == cmd)
            return true;
    return false;
}

/**
 * Give out the shortcuts anew: the user's choices, then those of the set, then our own.
 * @return (void)
 */
static void build(void) {
    const Settings* s = chosen();
    const CommandRow* c;
    ready = true;
    rows_build();
    for (size_t i = 0; i < s->key_choices.n; i++) {
        KeyRow* r = row_of(s->key_choices.p[i].cmd);
        if (r) {
            r->own  = true;
            r->k[0] = s->key_choices.p[i].k;
        }
    }
    bool other = s->keys == KEYS_SIDEBAR;
    for (size_t i = 0; other && i < ARRAY_LEN(sidebar_keys); i++)
        give(sidebar_keys[i]);
    for (int k = 0; (c = command_row(k)); k++)
        if (!other || !in_sidebar_keys(c->cmd))
            give((KeyGiven){c->cmd, c->keys});
    char digit[] = "⌘1";
    for (int i = 0; i < 9; i++, digit[sizeof digit - 2]++)
        give((KeyGiven){CMD_TAB_1 + i, digit});
    for (size_t i = 0; i < ARRAY_LEN(own_more); i++)
        give(own_more[i]);
    for (size_t i = 0; i < rows.n; i++) {
        Buf b = {0};
        combo_glyphs(rows.p[i].k[0], &b);
        snprintf(rows.p[i].keys, sizeof rows.p[i].keys, STR_FMT, STR_ARG(buf_str(&b)));
        buf_free(&b);
    }
}

/**
 * Return all commands with their shortcuts, group by group.
 * @param n (int*)
 * @return (const KeyRow*) borrowed until a change
 */
const KeyRow* keys_list(int* n) {
    if (!ready)
        build();
    *n = (int)rows.n;
    return rows.p;
}

/**
 * Return the row of a command, or NULL.
 * @param cmd (int)
 * @return (const KeyRow*)
 */
const KeyRow* keys_row(int cmd) {
    if (!ready)
        build();
    return row_of(cmd);
}

/**
 * Return the shortcut of a command as menus write it.
 * @param cmd (int)
 * @return (const char*) empty when it has none
 */
const char* command_keys(int cmd) {
    if (!os_brand.meta_keys)
        return keys_label(cmd);
    const KeyRow* r = keys_row(cmd);
    if (r && cmd == CMD_QUICK_KEEP && !r->k[0].key)
        r = keys_row(CMD_OPEN_FILE);
    return r ? r->keys : "";
}

/**
 * Return the command that a combination runs.
 * @param k (KeyCombo)
 * @return (int) 0 for none
 */
int keys_owner(KeyCombo k) {
    if (!ready)
        build();
    return holder(k);
}

/**
 * Return the command that a key press runs: by its character, else by the place of the key.
 * @param p (const KeyPress*)
 * @return (int) 0 for none
 */
int keys_command(const KeyPress* p) {
    int cmd = keys_owner((KeyCombo){uc_simple_lower(p->plain), p->mods});
    if (!cmd && p->mods & KEY_SHIFT && p->shifted && p->shifted != uc_simple_upper(p->plain)) {
        cmd = keys_owner((KeyCombo){p->shifted, p->mods & (u8)~KEY_SHIFT});
        cmd = cmd ? cmd : keys_owner((KeyCombo){p->shifted, p->mods});
    }
    if (!cmd && (!p->plain || p->plain >= 0x80 || (p->place >= '0' && p->place <= '9')))
        cmd = keys_owner((KeyCombo){p->place, p->mods});
    return cmd;
}

/**
 * Tell whether a command runs again and again while its key is held down.
 * @param cmd (int)
 * @return (bool)
 */
bool keys_repeat(int cmd) {
    static const int again[] = {CMD_NEXT_TAB,   CMD_PREV_TAB,   CMD_FIND_NEXT,   CMD_FIND_PREV,
                                CMD_ZOOM_IN,    CMD_ZOOM_OUT,   CMD_TAB_UP,      CMD_TAB_DOWN,
                                CMD_BACK,       CMD_FORWARD,    CMD_CLOSE_TAB,   CMD_REOPEN,
                                CMD_SPACE_NEXT, CMD_SPACE_PREV, CMD_REGION_NEXT, CMD_REGION_PREV};
    for (size_t i = 0; i < ARRAY_LEN(again); i++)
        if (again[i] == cmd)
            return true;
    return false;
}

/**
 * Tell whether a command runs even when the page wants its key: the ways out of a page.
 * @param cmd (int)
 * @return (bool)
 */
bool keys_reserved(int cmd) {
    static const int ours[] = {CMD_NEW_TAB,      CMD_NEW_WINDOW, CMD_NEW_PRIVATE, CMD_CLOSE_TAB,
                               CMD_CLOSE_WINDOW, CMD_REOPEN,     CMD_NEXT_TAB,    CMD_PREV_TAB,
                               CMD_SPACE_NEXT,   CMD_SPACE_PREV, CMD_LOCK_SPACE,  CMD_QUICK,
                               CMD_QUIT};
    for (size_t i = 0; i < ARRAY_LEN(ours); i++)
        if (ours[i] == cmd)
            return true;
    return false;
}

/**
 * Look a combination up in a table.
 * @param t (const KeyUse*)
 * @param n (size_t)
 * @param k (KeyCombo)
 * @return (const char*) or NULL
 */
static const char* use_of(const KeyUse* t, size_t n, KeyCombo k) {
    KeyCombo c;
    for (size_t i = 0; i < n; i++)
        if (combo_parse(str_c(t[i].keys), &c) && same(c, k))
            return t[i].what;
    return NULL;
}

/**
 * Return the menu item or gesture that always has a combination.
 * @param k (KeyCombo)
 * @return (const char*) or NULL
 */
const char* keys_fixed(KeyCombo k) {
    KeyCombo quick;
    if (combo_parse(str_c(chosen()->quick_key), &quick) && same(quick, k))
        return "Quick Window from Any Program";
    return use_of(fixed, ARRAY_LEN(fixed), k);
}

/**
 * Return what pages or the fields in them do with a combination.
 * @param k (KeyCombo)
 * @return (const char*) as "pages use it to ..." goes on, or NULL
 */
const char* keys_wanted(KeyCombo k) { return use_of(wanted, ARRAY_LEN(wanted), k); }

static VEC(KeyChoice) before;
static u8 before_set;
static bool before_recent;

/**
 * Keep the choices as they are now for keys_undo.
 * @return (void)
 */
static void remember(void) {
    const Settings* s = chosen();
    before.n          = 0;
    before_set        = s->keys;
    before_recent     = s->tab_recent;
    for (size_t i = 0; i < s->key_choices.n; i++)
        vec_push(&before, s->key_choices.p[i]);
}

/**
 * Have menus, tooltips and pages show the shortcuts as they are now, and save them.
 * @return (void)
 */
static void changed(void) {
    KEEP_APP;
    ready = false;
    app_enter(app_home());
    profile_save_settings(&app.prof);
    plat_keys_changed();
    EACH_APP(a) {
        app_enter(a);
        pages_touch(LIB_KEYS);
        for (size_t i = 0; i < app.wins.n; i++)
            win_dirty(app.wins.p[i], DIRTY_UI);
    }
}

/**
 * Take the choice for a command off the list, so that it has what its set gives it.
 * @param cmd (int)
 * @return (void)
 */
static void drop_choice(int cmd) {
    for (size_t i = chosen()->key_choices.n; i-- > 0;)
        if (chosen()->key_choices.p[i].cmd == cmd)
            vec_remove(&chosen()->key_choices, i);
    ready = false;
}

/**
 * Give a command a shortcut, or none.
 * @param cmd (int)
 * @param k (KeyCombo)
 * @return (void)
 */
void keys_choose(int cmd, KeyCombo k) {
    remember();
    drop_choice(cmd);
    if (keys_owner(k))
        drop_choice(keys_owner(k));
    const KeyRow* r = keys_row(cmd);
    if (r && !(same(r->k[0], k) && (k.key || !r->k[1].key)))
        vec_push(&chosen()->key_choices, ((KeyChoice){cmd, k}));
    changed();
}

/**
 * Give a command back what its set has for it, also when another command got that meanwhile.
 * @param cmd (int)
 * @return (void)
 */
void keys_reset(int cmd) {
    Settings* s = chosen();
    size_t n    = s->key_choices.n;
    remember();
    s->key_choices.n = 0;
    ready            = false;
    const KeyRow* r  = keys_row(cmd);
    KeyCombo k       = r ? r->k[0] : (KeyCombo){0};
    s->key_choices.n = n;
    drop_choice(cmd);
    if (keys_owner(k) != cmd)
        drop_choice(keys_owner(k));
    changed();
}

/**
 * Forget all choices.
 * @return (void)
 */
void keys_reset_all(void) {
    remember();
    chosen()->key_choices.n = 0;
    changed();
}

/**
 * Change to another set of shortcuts; the user's own choices stay.
 * @param set (KeySet)
 * @return (void)
 */
void keys_use(KeySet set) {
    remember();
    chosen()->keys       = (u8)set;
    chosen()->keys_asked = true;
    if (set == KEYS_SIDEBAR)
        chosen()->tab_recent = true;
    changed();
}

/**
 * Take back the last change.
 * @return (void)
 */
void keys_undo(void) {
    Settings* s      = chosen();
    s->keys          = before_set;
    s->tab_recent    = before_recent;
    s->key_choices.n = 0;
    for (size_t i = 0; i < before.n; i++)
        vec_push(&s->key_choices, before.p[i]);
    changed();
}

/**
 * Take over a line of the settings file.
 * @param s (struct Settings*)
 * @param id (Str)
 * @param combo (Str) "none" for no shortcut
 * @return (void)
 */
void keys_load(struct Settings* s, Str id, Str combo) {
    KeyCombo k = {0};
    if (!str_eq(combo, S("none")) &&
        (!combo_parse(combo, &k) || use_of(fixed, ARRAY_LEN(fixed), k)))
        return;
    int n;
    const KeyRow *r = keys_list(&n), *end = r + n;
    while (r < end && !str_eq(str_c(r->id), id))
        r++;
    if (r == end)
        return;
    for (size_t i = 0; i < s->key_choices.n; i++)
        if (s->key_choices.p[i].cmd == r->cmd || (k.key && same(s->key_choices.p[i].k, k)))
            return;
    vec_push(&s->key_choices, ((KeyChoice){r->cmd, k}));
}

/**
 * Hand out the lines for the settings file.
 * @param s (const struct Settings*)
 * @param line (void (*)(void* ud, Str id, Str combo))
 * @param ud (void*)
 * @return (void)
 */
void keys_save(const struct Settings* s, void (*line)(void* ud, Str id, Str combo), void* ud) {
    for (size_t i = 0; i < s->key_choices.n; i++) {
        const KeyRow* r = keys_row(s->key_choices.p[i].cmd);
        Buf b           = {0};
        combo_text(s->key_choices.p[i].k, &b);
        if (r)
            line(ud, str_c(r->id), b.n ? buf_str(&b) : S("none"));
        buf_free(&b);
    }
}

/**
 * Give the shortcuts out anew when they are asked for next: the settings are others now.
 * @return (void)
 */
void keys_forget(void) {
    ready    = false;
    before.n = 0;
}
