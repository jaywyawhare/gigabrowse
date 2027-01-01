#include "keydown.h"
#include "access.h"
#include "palette.h"
#include "os.h"
#include <stdio.h>
#include <string.h>

enum { VK_ENTER = 36, VK_TAB = 48, VK_F10 = 109, VK_MENU = 110, VK_F6 = 97 };

static const struct {
    const char* code;
    u8 legacy;
} keytab[128] = {
    [0]   = {"KeyA", 65},
    [1]   = {"KeyS", 83},
    [2]   = {"KeyD", 68},
    [3]   = {"KeyF", 70},
    [4]   = {"KeyH", 72},
    [5]   = {"KeyG", 71},
    [6]   = {"KeyZ", 90},
    [7]   = {"KeyX", 88},
    [8]   = {"KeyC", 67},
    [9]   = {"KeyV", 86},
    [10]  = {"IntlBackslash", 192},
    [11]  = {"KeyB", 66},
    [12]  = {"KeyQ", 81},
    [13]  = {"KeyW", 87},
    [14]  = {"KeyE", 69},
    [15]  = {"KeyR", 82},
    [16]  = {"KeyY", 89},
    [17]  = {"KeyT", 84},
    [18]  = {"Digit1", 49},
    [19]  = {"Digit2", 50},
    [20]  = {"Digit3", 51},
    [21]  = {"Digit4", 52},
    [22]  = {"Digit6", 54},
    [23]  = {"Digit5", 53},
    [24]  = {"Equal", 187},
    [25]  = {"Digit9", 57},
    [26]  = {"Digit7", 55},
    [27]  = {"Minus", 189},
    [28]  = {"Digit8", 56},
    [29]  = {"Digit0", 48},
    [30]  = {"BracketRight", 221},
    [31]  = {"KeyO", 79},
    [32]  = {"KeyU", 85},
    [33]  = {"BracketLeft", 219},
    [34]  = {"KeyI", 73},
    [35]  = {"KeyP", 80},
    [36]  = {"Enter", 13},
    [37]  = {"KeyL", 76},
    [38]  = {"KeyJ", 74},
    [39]  = {"Quote", 222},
    [40]  = {"KeyK", 75},
    [41]  = {"Semicolon", 186},
    [42]  = {"Backslash", 220},
    [43]  = {"Comma", 188},
    [44]  = {"Slash", 191},
    [45]  = {"KeyN", 78},
    [46]  = {"KeyM", 77},
    [47]  = {"Period", 190},
    [48]  = {"Tab", 9},
    [49]  = {"Space", 32},
    [50]  = {"Backquote", 192},
    [51]  = {"Backspace", 8},
    [53]  = {"Escape", 27},
    [54]  = {"MetaRight", 93},
    [55]  = {"MetaLeft", 91},
    [56]  = {"ShiftLeft", 16},
    [57]  = {"CapsLock", 20},
    [58]  = {"AltLeft", 18},
    [59]  = {"ControlLeft", 17},
    [60]  = {"ShiftRight", 16},
    [61]  = {"AltRight", 18},
    [62]  = {"ControlRight", 17},
    [63]  = {"Fn", 0},
    [64]  = {"F17", 128},
    [65]  = {"NumpadDecimal", 110},
    [67]  = {"NumpadMultiply", 106},
    [69]  = {"NumpadAdd", 107},
    [71]  = {"NumLock", 12},
    [72]  = {"AudioVolumeUp", 175},
    [73]  = {"AudioVolumeDown", 174},
    [74]  = {"AudioVolumeMute", 173},
    [75]  = {"NumpadDivide", 111},
    [76]  = {"NumpadEnter", 13},
    [78]  = {"NumpadSubtract", 109},
    [79]  = {"F18", 129},
    [80]  = {"F19", 130},
    [81]  = {"NumpadEqual", 187},
    [82]  = {"Numpad0", 96},
    [83]  = {"Numpad1", 97},
    [84]  = {"Numpad2", 98},
    [85]  = {"Numpad3", 99},
    [86]  = {"Numpad4", 100},
    [87]  = {"Numpad5", 101},
    [88]  = {"Numpad6", 102},
    [89]  = {"Numpad7", 103},
    [90]  = {"F20", 131},
    [91]  = {"Numpad8", 104},
    [92]  = {"Numpad9", 105},
    [93]  = {"IntlYen", 220},
    [94]  = {"IntlRo", 189},
    [95]  = {"NumpadComma", 188},
    [96]  = {"F5", 116},
    [97]  = {"F6", 117},
    [98]  = {"F7", 118},
    [99]  = {"F3", 114},
    [100] = {"F8", 119},
    [101] = {"F9", 120},
    [102] = {"Lang2", 0},
    [103] = {"F11", 122},
    [104] = {"Lang1", 0},
    [105] = {"F13", 124},
    [106] = {"F16", 127},
    [107] = {"F14", 125},
    [108] = {"AltRight", 225},
    [109] = {"F10", 121},
    [110] = {"ContextMenu", 93},
    [111] = {"F12", 123},
    [113] = {"F15", 126},
    [114] = {"Help", 47},
    [115] = {"Home", 36},
    [116] = {"PageUp", 33},
    [117] = {"Delete", 46},
    [118] = {"F4", 115},
    [119] = {"End", 35},
    [120] = {"F2", 113},
    [121] = {"PageDown", 34},
    [122] = {"F1", 112},
    [123] = {"ArrowLeft", 37},
    [124] = {"ArrowRight", 39},
    [125] = {"ArrowDown", 40},
    [126] = {"ArrowUp", 38},
};

/**
 * Return the DOM key value of a virtual key that types no text, or NULL.
 * @param vk (int)
 * @return (const char*)
 */
static const char* named_key(int vk) {
    static const char* const names[128] = {
        [36] = "Enter",      [48] = "Tab",          [51] = "Backspace",  [53] = "Escape",
        [54] = "Meta",       [55] = "Meta",         [56] = "Shift",      [57] = "CapsLock",
        [58] = "Alt",        [59] = "Control",      [60] = "Shift",      [61] = "Alt",
        [62] = "Control",    [63] = "Fn",           [71] = "Clear",      [76] = "Enter",
        [108] = "AltGraph",  [110] = "ContextMenu", [114] = "Help",      [115] = "Home",
        [116] = "PageUp",    [117] = "Delete",      [119] = "End",       [121] = "PageDown",
        [123] = "ArrowLeft", [124] = "ArrowRight",  [125] = "ArrowDown", [126] = "ArrowUp"};
    if (vk < 0 || vk > 127)
        return NULL;
    if (!os_brand.meta_keys && (vk == 71 || vk == 114))
        return vk == 71 ? "NumLock" : "Insert";
    const char* c = keytab[vk].code;
    return names[vk] ? names[vk] : c && c[0] == 'F' && ch_digit(c[1]) ? c : NULL;
}

static const u8 evdev[128] = {
    [1] = 54,    [2] = 19,    [3] = 20,    [4] = 21,    [5] = 22,    [6] = 24,    [7] = 23,
    [8] = 27,    [9] = 29,    [10] = 26,   [11] = 30,   [12] = 28,   [13] = 25,   [14] = 52,
    [15] = 49,   [16] = 13,   [17] = 14,   [18] = 15,   [19] = 16,   [20] = 18,   [21] = 17,
    [22] = 33,   [23] = 35,   [24] = 32,   [25] = 36,   [26] = 34,   [27] = 31,   [28] = 37,
    [29] = 60,   [30] = 1,    [31] = 2,    [32] = 3,    [33] = 4,    [34] = 6,    [35] = 5,
    [36] = 39,   [37] = 41,   [38] = 38,   [39] = 42,   [40] = 40,   [41] = 51,   [42] = 57,
    [43] = 43,   [44] = 7,    [45] = 8,    [46] = 9,    [47] = 10,   [48] = 12,   [49] = 46,
    [50] = 47,   [51] = 44,   [52] = 48,   [53] = 45,   [54] = 61,   [55] = 68,   [56] = 59,
    [57] = 50,   [58] = 58,   [59] = 123,  [60] = 121,  [61] = 100,  [62] = 119,  [63] = 97,
    [64] = 98,   [65] = 99,   [66] = 101,  [67] = 102,  [68] = 110,  [69] = 72,   [71] = 90,
    [72] = 92,   [73] = 93,   [74] = 79,   [75] = 87,   [76] = 88,   [77] = 89,   [78] = 70,
    [79] = 84,   [80] = 85,   [81] = 86,   [82] = 83,   [83] = 66,   [86] = 11,   [87] = 104,
    [88] = 112,  [89] = 95,   [96] = 77,   [97] = 63,   [98] = 76,   [100] = 62,  [102] = 116,
    [103] = 127, [104] = 117, [105] = 124, [106] = 125, [107] = 120, [108] = 126, [109] = 122,
    [110] = 115, [111] = 118, [113] = 75,  [114] = 74,  [115] = 73,  [117] = 82,  [121] = 96,
    [122] = 105, [123] = 103, [124] = 94,  [125] = 56,  [126] = 55,  [127] = 111,
};

/**
 * Return our number of a key that Linux or Android names by its evdev code.
 * @param code (int)
 * @return (int) -1 when it has none
 */
int keys_from_evdev(int code) { return code > 0 && code < 128 ? (int)evdev[code] - 1 : -1; }

/**
 * Return our number of a key that Windows names by its scan code.
 * @param scan (int)
 * @param extended (bool) the code came after E0
 * @return (int) -1 when it has none
 */
int keys_from_scan(int scan, bool extended) {
    static const u8 far_keys[][2] = {
        {0x1C, 96},  {0x1D, 97},  {0x20, 113}, {0x2E, 114}, {0x30, 115}, {0x35, 98},  {0x38, 100},
        {0x45, 69},  {0x47, 102}, {0x48, 103}, {0x49, 104}, {0x4B, 105}, {0x4D, 106}, {0x4F, 107},
        {0x50, 108}, {0x51, 109}, {0x52, 110}, {0x53, 111}, {0x5B, 125}, {0x5C, 126}, {0x5D, 127}};
    if (!extended)
        return keys_from_evdev(scan == 0x73 ? 89 : scan == 0x7D ? 124 : scan < 89 ? scan : 0);
    for (size_t i = 0; i < ARRAY_LEN(far_keys); i++)
        if (far_keys[i][0] == scan)
            return keys_from_evdev(far_keys[i][1]);
    return -1;
}

/**
 * Return what a page is told about a key.
 * @param k (const KeyIn*)
 * @return (KeyInfo)
 */
KeyInfo keys_info(const KeyIn* k) {
    int vk        = k->vk >= 0 && k->vk < 128 ? k->vk : 127;
    KeyInfo o     = {.ctrl    = k->m.ctrl,
                     .shift   = k->m.shift,
                     .alt     = k->m.alt,
                     .meta    = k->m.meta,
                     .repeat  = k->repeat,
                     .code    = str_c(keytab[vk].code ? keytab[vk].code : ""),
                     .keycode = keytab[vk].legacy};
    const char* n = named_key(vk);
    Str s         = k->m.ctrl || k->m.meta ? k->plain : k->text;
    if (n) {
        o.key = str_c(n);
        if (!strcmp(n, "Insert")) {
            o.code    = o.key;
            o.keycode = 45;
        }
        return o;
    }
    o.key = s.n ? s : S("Dead");
    if (s.n == 1 && ch_alpha(s.p[0]))
        o.keycode = s.p[0] & ~32;
    return o;
}

static int kept;

/**
 * Note that the page shall not see the release of a key.
 * @param vk (int) -1: of none
 * @return (void)
 */
void keys_keep(int vk) { kept = vk + 1; }

/**
 * Tell whether the page saw no press of a key that comes up; asking forgets it.
 * @param vk (int)
 * @return (bool)
 */
bool keys_kept(int vk) {
    bool k = kept == vk + 1;
    kept   = 0;
    return k;
}

/**
 * Tell whether a window is still open: pages can close it while they get a key.
 * @param w (const Win*)
 * @return (bool)
 */
bool win_alive(const Win* w) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            if (a->wins.p[i] == w)
                return true;
    }
    return false;
}

/**
 * Move the focus for F6, and show the menu of the control with the keyboard for Shift-F10 and the
 * menu key; false when the key is none of these, or a menu key that is for the page.
 * @param w (Win*)
 * @param vk (int)
 * @param m (Mods)
 * @return (bool)
 */
static bool focus_key(Win* w, int vk, Mods m) {
    if (vk == VK_F6 && !m.meta && !m.alt) {
        win_command(w, m.shift ? CMD_REGION_PREV : CMD_REGION_NEXT);
        return true;
    }
    return ((vk == VK_F10 && m.shift) || vk == VK_MENU) && access_menu(w);
}

/**
 * Act on Ctrl-Tab, Command or Control with 1 to 9, and the keys that move the focus.
 * @param w (Win*)
 * @param k (const KeyIn*)
 * @return (bool) false when the key is none of these
 */
bool keys_window(Win* w, const KeyIn* k) {
    Mods m = k->m;
    if (!m.ctrl)
        switch_end(w, true);
    if (!win_alive(w))
        return true;
    kept = m.ctrl && (k->vk == VK_TAB || w->sw.on) ? k->vk + 1 : 0;
    if (!w->sw.on && focus_key(w, k->vk, m)) {
        kept = k->vk + 1;
        return true;
    }
    if (k->vk == VK_TAB && m.ctrl && !m.meta && !m.alt) {
        switch_step(w, m.shift ? -1 : 1, k->repeat);
        return true;
    }
    const KeyInfo info = keys_info(k);
    if (switch_key(w, info.key))
        return true;
    if (palette_key(w, &info)) {
        kept = k->vk + 1;
        return true;
    }
    bool held = os_brand.meta_keys ? m.meta && !m.ctrl : m.ctrl && !m.meta;
    if (held && !m.alt && !m.shift && k->plain.n == 1 && k->plain.p[0] >= '1' &&
        k->plain.p[0] <= '9') {
        win_command(w, CMD_TAB_1 + k->plain.p[0] - '1');
        kept = k->vk + 1;
        return true;
    }
    return false;
}

enum { HELD = 1, SHIFT = 2, ALT = 4 };

static const struct {
    int cmd, mods;
    const char* key;
} shortcuts[] = {
    {CMD_NEW_TAB, HELD, "t"},
    {CMD_NEW_WINDOW, HELD, "n"},
    {CMD_NEW_PRIVATE, HELD | SHIFT, "n"},
    {CMD_REOPEN, HELD | SHIFT, "t"},
    {CMD_OPEN_FILE, HELD, "o"},
    {CMD_LOCATION, HELD, "l"},
    {CMD_LOCATION, ALT, "d"},
    {CMD_CLOSE_TAB, HELD, "w"},
    {CMD_CLOSE_TAB, HELD, "F4"},
    {CMD_CLOSE_WINDOW, HELD | SHIFT, "w"},
    {CMD_TIDY, HELD | SHIFT, "k"},
    {CMD_SAVE_PAGE, HELD, "s"},
    {CMD_PRINT, HELD, "p"},
    {CMD_BAR, HELD, "k"},
    {CMD_QUICK, HELD | ALT, "q"},
    {CMD_COPY_URL, HELD | SHIFT, "c"},
    {CMD_FIND, HELD, "f"},
    {CMD_FIND_NEXT, HELD, "g"},
    {CMD_FIND_NEXT, 0, "F3"},
    {CMD_FIND_PREV, HELD | SHIFT, "g"},
    {CMD_FIND_PREV, SHIFT, "F3"},
    {CMD_FIND_SELECTION, HELD, "e"},
    {CMD_SIDEBAR, HELD, "b"},
    {CMD_SPLIT, HELD | ALT, "n"},
    {CMD_PEEK_OPEN, HELD | ALT, "o"},
    {CMD_READER, HELD | ALT, "r"},
    {CMD_RELOAD, HELD, "r"},
    {CMD_RELOAD, 0, "F5"},
    {CMD_RELOAD_HARD, HELD | SHIFT, "r"},
    {CMD_RELOAD_HARD, HELD, "F5"},
    {CMD_ZOOM_RESET, HELD, "0"},
    {CMD_ZOOM_IN, HELD, "+"},
    {CMD_ZOOM_IN, HELD, "="},
    {CMD_ZOOM_IN, HELD | SHIFT, "+"},
    {CMD_ZOOM_IN, HELD | SHIFT, "="},
    {CMD_ZOOM_OUT, HELD, "-"},
    {CMD_BOOKMARKS_BAR, HELD | SHIFT, "b"},
    {CMD_BOOKMARKS, HELD | SHIFT, "o"},
    {CMD_BOOKMARK, HELD, "d"},
    {CMD_HIGHLIGHT, HELD | SHIFT, "e"},
    {CMD_DOWNLOADS, HELD, "j"},
    {CMD_SOURCE, HELD, "u"},
    {CMD_INSPECT, HELD | SHIFT, "i"},
    {CMD_INSPECT, 0, "F12"},
    {CMD_CONSOLE, HELD | SHIFT, "j"},
    {CMD_FULLSCREEN, 0, "F11"},
    {CMD_BACK, ALT, "ArrowLeft"},
    {CMD_BACK, HELD, "["},
    {CMD_FORWARD, ALT, "ArrowRight"},
    {CMD_FORWARD, HELD, "]"},
    {CMD_HOME, ALT, "Home"},
    {CMD_HISTORY, HELD, "h"},
    {CMD_CLEAR_HISTORY, HELD | SHIFT, "Delete"},
    {CMD_NEXT_TAB, HELD, "PageDown"},
    {CMD_PREV_TAB, HELD, "PageUp"},
    {CMD_TAB_DOWN, HELD | SHIFT, "PageDown"},
    {CMD_TAB_UP, HELD | SHIFT, "PageUp"},
    {CMD_PIN, HELD | ALT, "p"},
    {CMD_SPACE_NEXT, HELD | ALT, "ArrowRight"},
    {CMD_SPACE_PREV, HELD | ALT, "ArrowLeft"},
    {CMD_SETTINGS, HELD, ","},
    {CMD_REGION_NEXT, 0, "F6"},
    {CMD_REGION_PREV, SHIFT, "F6"},
    {CMD_QUIT, HELD, "q"},
};

static const struct {
    const char* key;
    int mods;
    const char* cmd;
    bool extend;
} edits[] = {
    {"ArrowLeft", 0, "moveLeft", true},
    {"ArrowRight", 0, "moveRight", true},
    {"ArrowUp", 0, "moveUp", true},
    {"ArrowDown", 0, "moveDown", true},
    {"ArrowLeft", HELD, "moveWordLeft", true},
    {"ArrowRight", HELD, "moveWordRight", true},
    {"ArrowUp", HELD, "moveParagraphBackward", true},
    {"ArrowDown", HELD, "moveParagraphForward", true},
    {"Home", 0, "moveToBeginningOfLine", true},
    {"End", 0, "moveToEndOfLine", true},
    {"Home", HELD, "moveToBeginningOfDocument", true},
    {"End", HELD, "moveToEndOfDocument", true},
    {"PageUp", 0, "pageUp", true},
    {"PageDown", 0, "pageDown", true},
    {"Backspace", 0, "deleteBackward", false},
    {"Backspace", SHIFT, "deleteBackward", false},
    {"Backspace", HELD, "deleteWordBackward", false},
    {"Backspace", HELD | SHIFT, "deleteToBeginningOfLine", false},
    {"Backspace", ALT, "undo", false},
    {"Delete", 0, "deleteForward", false},
    {"Delete", HELD, "deleteWordForward", false},
    {"Delete", SHIFT, "cut", false},
    {"Enter", 0, "insertNewline", false},
    {"Enter", SHIFT, "insertLineBreak", false},
    {"Enter", HELD, "insertLineBreak", false},
    {"Enter", ALT, "insertLineBreak", false},
    {"Tab", 0, "insertTab", false},
    {"Tab", SHIFT, "insertBacktab", false},
    {"Escape", 0, "cancelOperation", false},
    {"Escape", SHIFT, "cancelOperation", false},
    {"Insert", SHIFT, "paste", false},
    {"Insert", HELD, "copy", false},
    {"a", HELD, "selectAll", false},
    {"c", HELD, "copy", false},
    {"x", HELD, "cut", false},
    {"v", HELD, "paste", false},
    {"v", HELD | SHIFT, "pasteAsPlainText", false},
    {"z", HELD, "undo", false},
    {"z", HELD | SHIFT, "redo", false},
    {"y", HELD, "redo", false},
};

/**
 * Return the modifier keys of a press as shortcuts name them.
 * @param m (Mods)
 * @return (int) -1 for the modifier key that no shortcut here has
 */
static int held_mods(Mods m) {
    if (os_brand.meta_keys ? m.ctrl : m.meta)
        return -1;
    return (m.ctrl || m.meta ? HELD : 0) | (m.shift ? SHIFT : 0) | (m.alt ? ALT : 0);
}

/**
 * Return what a key is called in the tables: its name, or the letter it types.
 * @param k (const KeyIn*)
 * @param store (char[2]) two bytes to keep the letter in
 * @return (Str)
 */
static Str key_name(const KeyIn* k, char store[2]) {
    const char *n = named_key(k->vk), *code = keytab[k->vk & 127].code;
    if (n)
        return str_c(n);
    store[0] = store[1] = 0;
    if (k->plain.n == 1)
        store[0] = ch_lower(k->plain.p[0]);
    else if (code && !strncmp(code, "Key", 3))
        store[0] = ch_lower(code[3]);
    else if (code && !strncmp(code, "Digit", 5))
        store[0] = code[5];
    return str_c(store);
}

/**
 * Return the browser's own command for a key.
 * @param w (Win*)
 * @param name (Str) from key_name
 * @param m (int) from held_mods
 * @return (int) 0 when it has none that can be done now
 */
static int shortcut_of(Win* w, Str name, int m) {
    bool checked;
    for (size_t i = 0; m >= 0 && i < ARRAY_LEN(shortcuts); i++)
        if (shortcuts[i].mods == m && str_eq(name, str_c(shortcuts[i].key)) &&
            win_command_enabled(w, shortcuts[i].cmd, &checked))
            return shortcuts[i].cmd;
    return 0;
}

/**
 * Edit text or scroll with a key that types nothing.
 * @param w (Win*)
 * @param name (Str) from key_name
 * @param m (int) from held_mods
 * @return (bool) false when it does neither
 */
static bool run_edit(Win* w, Str name, int m) {
    for (size_t i = 0; i < ARRAY_LEN(edits); i++) {
        bool more = edits[i].extend && m == (edits[i].mods | SHIFT);
        if ((edits[i].mods != m && !more) || !str_eq(name, str_c(edits[i].key)))
            continue;
        char cmd[64];
        snprintf(cmd, sizeof cmd, "%s%s", edits[i].cmd, more ? "AndModifySelection" : "");
        if (!strcmp(cmd, "cancelOperation") && w->focus == FOCUS_PAGE && win_tab(w) &&
            win_tab(w)->loading)
            win_command(w, CMD_STOP);
        win_edit(w, cmd);
        return true;
    }
    return false;
}

/**
 * Do all that the press of a key does.
 * @param w (Win*)
 * @param k (const KeyIn*)
 * @return (void)
 */
void keys_down(Win* w, const KeyIn* k) {
    plat_wake();
    if (keys_window(w, k))
        return;
    char store[2];
    const int m     = held_mods(k->m);
    const Str name  = key_name(k, store);
    const int cmd   = shortcut_of(w, name, m);
    const KeyInfo i = keys_info(k);
    bool runs;
    const bool took = win_shortcut(w, &i, cmd, &runs);
    if (!win_alive(w) || (took && !(cmd && m & HELD)))
        return;
    if (cmd && k->repeat && !keys_repeat(cmd))
        return;
    if (cmd) {
        if (runs)
            win_command(w, cmd);
        return;
    }
    if (m >= 0 && !run_edit(w, name, m) && !(m & HELD) && !named_key(k->vk) && k->text.n &&
        (u8)k->text.p[0] >= 32)
        win_insert_text(w, k->text);
}

/**
 * Do what the release of a key does.
 * @param w (Win*)
 * @param k (const KeyIn*)
 * @return (void)
 */
void keys_up(Win* w, const KeyIn* k) {
    KeyInfo i = keys_info(k);
    if (!keys_kept(k->vk))
        win_key(w, &i, false);
    plat_wake();
}

/**
 * Do what a modifier key does that goes down or up.
 * @param w (Win*)
 * @param vk (int)
 * @param m (Mods) those held from now on
 * @param down (bool)
 * @return (void)
 */
void keys_changed(Win* w, int vk, Mods m, bool down) {
    KeyInfo i = keys_info(&(KeyIn){.vk = vk, .m = m});
    win_key(w, &i, down);
    if (win_alive(w) && !m.ctrl)
        switch_end(w, true);
    plat_wake();
}

/**
 * Return the shortcut of a command as the interface shows it.
 * @param cmd (int)
 * @return (const char*) "" when it has none; valid for ever
 */
const char* keys_label(int cmd) {
    static char label[ARRAY_LEN(shortcuts)][40];
    static const char* const names[][2] = {{"ArrowLeft", "Left"},
                                           {"ArrowRight", "Right"},
                                           {"PageUp", "Page Up"},
                                           {"PageDown", "Page Down"}};
    static char tabs[9][8];
    if (cmd >= CMD_TAB_1 && cmd < CMD_TAB_1 + 9) {
        snprintf(tabs[cmd - CMD_TAB_1], sizeof tabs[0], "Ctrl+%d", cmd - CMD_TAB_1 + 1);
        return tabs[cmd - CMD_TAB_1];
    }
    if (cmd == CMD_QUICK_KEEP)
        cmd = CMD_OPEN_FILE;
    if (cmd == CMD_STOP)
        return "Esc";
    for (size_t i = 0; i < ARRAY_LEN(shortcuts); i++) {
        if (shortcuts[i].cmd != cmd)
            continue;
        const char* key = shortcuts[i].key;
        for (size_t j = 0; j < ARRAY_LEN(names); j++)
            if (!strcmp(key, names[j][0]))
                key = names[j][1];
        char one[2] = {key[0], 0};
        int m       = shortcuts[i].mods;
        if (ch_alpha(one[0]))
            one[0] &= ~32;
        if (!label[i][0])
            snprintf(label[i], sizeof label[i], "%s%s%s%s", m & HELD ? "Ctrl+" : "",
                     m & ALT ? "Alt+" : "", m & SHIFT ? "Shift+" : "", key[1] ? key : one);
        return label[i];
    }
    return "";
}
