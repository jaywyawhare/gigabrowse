#include "palette.h"
#include "pages_priv.h"
#include "release.h"
#include "searches.h"
#include "window_priv.h"
#include <stddef.h>
#include <stdio.h>

typedef struct Setting {
    const char *title, *key;
    const char* also;
    size_t at;
    u8 size;
    bool flip;
    u8 icon;
    int cmd;

    struct {
        int v;
        const char* label;
    } of[5];
} Setting;

/* clang-format off */
#define AT(field) offsetof(Settings, field), sizeof(((Settings*)0)->field)
#define YES_NO(yes, no) {{1, yes}, {0, no}}

static const Setting settings[] = {
    {"Search with", "search", "search engine, google, duckduckgo, bing", 0, 0, false, IC_SEARCH, 0, {{0}}},
    {"Appearance", "theme", "theme, dark mode, light mode", AT(theme), false, IC_HALF, 0,
     {{THEME_AUTO, "Match System"}, {THEME_LIGHT, "Light"}, {THEME_DARK, "Dark"}}},
    {"Text of the interface", "text", "font size, ui size", AT(text), false, IC_TEXT, 0,
     {{TEXT_SMALL, "Small"}, {TEXT_NORMAL, "Normal"}, {TEXT_LARGE, "Large"}}},
    {"Language of the interface", "language", "locale, translation", 0, 0, false, IC_GLOBE, 0, {{0}}},
    {"Tabs", "side", "sidebar, vertical tabs, horizontal tabs", AT(sidebar), false, IC_SIDEBAR, CMD_SIDEBAR_MODE,
     YES_NO("In a Sidebar", "Along the Top")},
    {"Control-Tab goes to", "recent", "tab order, switch tabs", AT(tab_recent), false, IC_KEYBOARD, 0,
     YES_NO("Tab Used Last", "Next in the List")},
    {"Rows of the sidebar", "compact", "density, dense", AT(compact), false, IC_MENU, CMD_COMPACT,
     YES_NO("Compact", "Comfortable")},
    {"Bookmarks bar", "bar", "favorites bar", AT(bookmarks_bar), false, IC_STAR, CMD_BOOKMARKS_BAR,
     YES_NO("Show", "Hide")},
    {"Ads and trackers", "block", "adblock, ad blocker", AT(block), false, IC_SHIELD, 0, YES_NO("Block", "Allow")},
    {"Cross-site tracking", "follow", "third party cookies", AT(no_follow), true, IC_SHIELD, 0,
     {{0, "Prevent"}, {1, "Allow"}}},
    {"WebGPU for pages", "webgpu", "", AT(webgpu), false, IC_BOLT, 0, YES_NO("On", "Off")},
    {"Clock on new tabs", "clock", "start page", AT(clock), false, IC_CLOCK, 0, YES_NO("Show", "Hide")},
    {"Shortcuts", "keys", "arc keys, hotkeys, key bindings", AT(keys), false, IC_KEYBOARD, 0,
     {{KEYS_OWN, "Standard"}, {KEYS_SIDEBAR, "Sidebar Keys"}}},
    {"When the browser opens", "restore", "startup, launch, restore session", AT(restore), false, IC_POWER, 0,
     YES_NO("Restore Windows and Tabs", "Start with a New Tab")},
    {"Same tabs in all windows", "same", "sync windows", AT(same_tabs), false, IC_WINDOWS, 0, YES_NO("On", "Off")},
    {"Keep closed tabs", "archive", "", AT(archive), false, IC_ARCHIVE, 0,
     {{0, "Never"}, {1, "30 Days"}, {2, "90 Days"}, {3, "A Year"}, {4, "Forever"}}},
    {"Put unused tabs to sleep", "sleep", "memory, suspend", AT(sleep), false, IC_MOON, 0,
     {{0, "Off"}, {1, "After 30 Minutes"}, {2, "After 2 Hours"}}},
    {"Downloads at a time", "dlqueue", "download queue", AT(dl_at_once), false, IC_FILE, 0,
     {{0, "No Limit"}, {1, "1"}, {3, "3"}}},
    {"Download speed", "dlspeed", "bandwidth, speed limit", AT(dl_speed), false, IC_FILE, 0,
     {{0, "No Limit"}, {1, "100 KB/s"}, {2, "500 KB/s"}, {3, "1 MB/s"}, {4, "5 MB/s"}}},
    {"Check spelling while typing", "spelling", "spellcheck", AT(spelling), false, IC_TEXT, CMD_SPELLING,
     YES_NO("On", "Off")},
    {"Fill in forms", "fillin", "autofill, addresses, credit card", AT(autofill), false, IC_CARD, 0,
     YES_NO("When I Choose", "Never")},
    {"Offer to save what I enter", "fillkeep", "autofill, forms", AT(autofill_keep), false, IC_CARD, 0,
     YES_NO("On", "Off")},
    {"Offer to save passwords", "pwoffer", "password manager", AT(vault_offer), false, IC_KEY, 0, YES_NO("On", "Off")},
    {"Lock them again", "pwlock", "lock passwords, password timeout", AT(vault_lock), false, IC_LOCK, 0,
     {{0, "After 1 Minute"}, {1, "After 5 Minutes"}, {2, "After an Hour"}, {3, "When You Quit"}}},
    {"Phishing, malware and look-alike names", "danger", "dangerous sites, safe browsing, warnings", AT(danger), false,
     IC_WARN, 0, YES_NO("Warn", "Don\xE2\x80\x99t Warn")},
    {"Look for updates", "updates", "automatic updates", AT(updates), false, IC_SYNC, 0,
     {{UPDATES_DAILY, "Once a Day"}, {UPDATES_BY_HAND, "Only When Asked"}}},
};
/* clang-format on */

/**
 * Return the settings of the ordinary windows, which private ones follow.
 * @return (const Settings*)
 */
static const Settings* kept(void) { return &app_home()->prof.set; }

/**
 * Tell whether a setting means something now, as about:settings shows it only then.
 * @param s (const Setting*)
 * @return (bool)
 */
static bool applies(const Setting* s) {
    if (s->cmd == CMD_COMPACT || s->cmd == CMD_BOOKMARKS_BAR)
        return kept()->sidebar == (s->cmd == CMD_COMPACT);
    if (!strcmp(s->key, "fillkeep"))
        return kept()->autofill;
    return strcmp(s->key, "updates") || update_possible();
}

/**
 * Return what a setting is set to, as the address of about:settings has it.
 * @param s (const Setting*)
 * @return (int)
 */
static int value_of(const Setting* s) {
    const u8* at = (const u8*)kept() + s->at;
    int v        = s->size == 1 ? *at : 0;
    if (!strcmp(s->key, "search"))
        return kept()->engine;
    if (!strcmp(s->key, "language"))
        for (int i = 0; i < LANGUAGES; i++)
            if (!strcmp(kept()->language, words_languages[i].tag))
                return i + 1;
    if (!strcmp(s->key, "updates") && v != UPDATES_DAILY)
        v = UPDATES_BY_HAND;
    return s->flip ? !v : v;
}

/**
 * Return the n-th value of a setting and what it is called.
 * @param s (const Setting*)
 * @param n (int)
 * @param v (int*)
 * @return (const char*) in the language of the interface; NULL after the last
 */
static const char* label_of(const Setting* s, int n, int* v) {
    *v = n;
    if (!strcmp(s->key, "search"))
        return n < engine_count() ? engine_name(n) : NULL;
    if (!strcmp(s->key, "language"))
        return !n ? tr("Match System") : n <= LANGUAGES ? words_languages[n - 1].name : NULL;
    if ((size_t)n >= ARRAY_LEN(s->of) || !s->of[n].label)
        return NULL;
    *v = s->of[n].v;
    return tr(s->of[n].label);
}

/**
 * Return what the present value of a setting is called.
 * @param s (const Setting*)
 * @return (const char*)
 */
static const char* present(const Setting* s) {
    const char* label;
    for (int n = 0, v; (label = label_of(s, n, &v)); n++)
        if (v == value_of(s))
            return label;
    return "";
}

/**
 * Count the values of a setting, up to three.
 * @param s (const Setting*)
 * @return (int)
 */
static int count_values(const Setting* s) {
    int n = 0, v;
    while (n < 3 && label_of(s, n, &v))
        n++;
    return n;
}

/**
 * Return the name of a setting for palette_used.c.
 * @param i (int)
 * @param out (char*) 40 bytes
 * @return (const char*) out
 */
const char* setting_id(int i, char* out) {
    snprintf(out, 40, "setting:%s", settings[i].key);
    return out;
}

/**
 * List the settings that fit what was typed, with their values.
 * @param q (Seek*)
 * @param all (bool) also those that a command stands for
 * @param l (SeekList*)
 * @return (void)
 */
void settings_find(Seek* q, bool all, SeekList* l) {
    char id[40];
    for (int i = 0; i < (int)ARRAY_LEN(settings); i++) {
        const Setting* s = &settings[i];
        if ((!all && s->cmd) || !applies(s))
            continue;
        const Str title = str_c(s->title), said = tr_text(title);
        f32 fit = seek_fit(q, said, str_c(s->also));
        if (said.p != title.p)
            fit = MAX(fit, seek_fit(q, title, S("")) - 1);
        if (fit <= 0)
            continue;
        seek_add(l, (SeekRow){.group = SEEK_SETTINGS,
                              .kind  = SEEK_SETTING,
                              .icon  = s->icon,
                              .more  = count_values(s) > 2,
                              .id    = i,
                              .score = fit + used_boost(q->all, setting_id(i, id)),
                              .title = tr(s->title),
                              .says  = present(s)});
    }
}

/**
 * List the values of a setting.
 * @param i (int)
 * @param q (Seek*)
 * @param l (SeekList*)
 * @return (void)
 */
void settings_values(int i, Seek* q, SeekList* l) {
    const Setting* s = &settings[i];
    const char* label;
    for (int n = 0, v; (label = label_of(s, n, &v)); n++)
        seek_add(l, (SeekRow){.group = SEEK_SETTINGS,
                              .kind  = SEEK_VALUE,
                              .icon  = s->icon,
                              .state = v == value_of(s) ? SEEK_CHOSEN : SEEK_PLAIN,
                              .id    = i,
                              .value = v,
                              .score = seek_fit(q, str_c(label), S("")),
                              .title = label,
                              .head  = s->title});
}

/**
 * Return the other value of a setting that has two.
 * @param i (int)
 * @return (int)
 */
int setting_other(int i) {
    const Setting* s = &settings[i];
    int v;
    label_of(s, 0, &v);
    if (v == value_of(s))
        label_of(s, 1, &v);
    return v;
}

/**
 * Change a setting as about:settings does, in all windows, and have that page show it.
 * @param i (int)
 * @param v (int)
 * @return (void)
 */
void setting_set(int i, int v) {
    KEEP_APP;
    char value[16];
    snprintf(value, sizeof value, "%d", v);
    char* key = str_dupz(str_c(settings[i].key));
    app_enter(app_home());
    settings_action(&app.prof, &(Query){.k = {key}, .v = {value}, .n = 1});
    settings_reload();
    free(key);
}
