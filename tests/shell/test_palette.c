#define FAKE_ENGINE_NO_MAIN
#include "../scratch.h"
#include "rows.h"
#include "../../src/shell/access.h"
#include "../../src/shell/keydown.h"
#include "../../src/shell/palette.h"
#include "../../src/shell/spaces.h"
#include "os.h"

/**
 * Return a row that is listed.
 * @param w (const Win*)
 * @param i (int)
 * @return (const SeekRow*) an empty one when there are fewer
 */
static const SeekRow* row(const Win* w, int i) {
    static const SeekRow none = {.id = -1, .kind = 255, .title = "", .note = "", .url = ""};
    return palette_on(w) && (size_t)i < w->palette->list.rows.n ? &w->palette->list.rows.p[i]
                                                                : &none;
}

/**
 * Find the first row of a kind with an id.
 * @param w (const Win*)
 * @param kind (int)
 * @param id (int)
 * @return (int) -1 when there is none
 */
static int place(const Win* w, int kind, int id) {
    for (size_t i = 0; palette_on(w) && i < w->palette->list.rows.n; i++)
        if (w->palette->list.rows.p[i].kind == kind && w->palette->list.rows.p[i].id == id)
            return (int)i;
    return -1;
}

/**
 * Tell whether a group is listed.
 * @param w (const Win*)
 * @param group (int)
 * @return (bool)
 */
static bool has(const Win* w, int group) {
    for (size_t i = 0; i < w->palette->list.rows.n; i++)
        if (w->palette->list.rows.p[i].group == group)
            return true;
    return false;
}

/**
 * Open the list and type into it, in the place of what was there.
 * @param w (Win*)
 * @param text (const char*)
 * @return (void)
 */
static void ask(Win* w, const char* text) {
    if (!palette_on(w))
        win_command(w, CMD_BAR);
    win_edit(w, "selectAll");
    win_edit(w, "deleteBackward");
    for (Str s = str_c(text); s.n;) {
        const char* p = s.p;
        utf8_next(&p, s.p + s.n);
        win_insert_text(w, str_sub(s, 0, (size_t)(p - s.p)));
        s = str_sub(s, (size_t)(p - s.p), s.n);
    }
    settle(w);
}

/**
 * Press a key with the main modifier.
 * @param w (Win*)
 * @param key (const char*) as pages name it
 * @return (bool) whether the list took it
 */
static bool held(Win* w, const char* key) {
    KeyInfo k = {.key = str_c(key), .code = S("")};
    if (os_brand.meta_keys)
        k.meta = true;
    else
        k.ctrl = true;
    return palette_key(w, &k);
}

/**
 * Check that nothing typed gives groups, and that Command-K opens and closes.
 * @param w (Win*) with three tabs
 * @return (void)
 */
static void empty(Win* w) {
    win_command(w, CMD_BAR);
    settle(w);
    CHECK(palette_on(w) && w->focus == FOCUS_ADDR && !rect_empty(w->g.card));
    CHECK(has(w, SEEK_NOW) && has(w, SEEK_TABS) && has(w, SEEK_HINTS));
    CHECK(!has(w, SEEK_RECENT) && !has(w, SEEK_WEB) && !has(w, SEEK_COMMANDS));
    CHECK(row(w, 0)->group == SEEK_NOW && place(w, SEEK_COMMAND, CMD_BAR) < 0);
    CHECK(place(w, SEEK_TAB, win_tab(w)->id) < 0);
    win_command(w, CMD_BAR);
    CHECK(!palette_on(w) && w->focus == FOCUS_PAGE);
    fake.chosen = true;
    win_command(w, CMD_BAR);
    CHECK(row(w, 0)->id == CMD_FIND_SELECTION);
    fake.chosen = false;
    win_edit(w, "cancelOperation");
    CHECK(!palette_on(w) && w->focus == FOCUS_PAGE);
    win_command(w, CMD_NEW_TAB);
    if (w->bar == BAR_NEW_TAB) {
        win_insert_text(w, S("dark"));
        win_command(w, CMD_BAR);
        CHECK(palette_on(w) && row(w, 0)->id == CMD_THEME_DARK);
    }
    win_focus(w, FOCUS_PAGE);
}

/**
 * Check what Return does with what was typed: a command, a tab, an address, a search.
 * @param w (Win*)
 * @return (void)
 */
static void runs(Win* w) {
    Tab* a         = win_open(w, S("https://alpha.example/"), true, -1);
    Tab* b         = win_open(w, S("https://beta.example/"), true, -1);
    const size_t n = w->tabs.n;
    fake_host(a->page)->title(a, S("Otters of Norway"));
    ask(w, "close");
    CHECK(row(w, 0)->id == CMD_CLOSE_TAB && vec_last(&w->palette->list.rows).group == SEEK_WEB);
    win_edit(w, "insertNewline");
    CHECK(w->tabs.n == n - 1 && !palette_on(w) && tabs_find(w, b) < 0);
    win_open(w, S("https://gamma.example/"), true, -1);
    ask(w, "otters");
    CHECK(row(w, 0)->kind == SEEK_TAB && row(w, 0)->id == a->id);
    win_edit(w, "insertNewline");
    CHECK(win_tab(w) == a && w->focus == FOCUS_PAGE);
    ask(w, "delta.example/x");
    CHECK(row(w, 0)->group == SEEK_CERTAIN);
    win_edit(w, "insertNewline");
    CHECK_STR(tab_url(win_tab(w)), S("https://delta.example/x"));
    CHECK(w->tabs.n == n + 1);
    ask(w, "weather in berlin");
    CHECK(row(w, 0)->kind == SEEK_SEARCH && w->palette->list.rows.n == 1);
    CHECK(held(w, "Enter"));
    CHECK_STR(tab_url(win_tab(w)), S("https://delta.example/x"));
    CHECK(w->tabs.n == n + 2);
    ask(w, "dark");
    CHECK(row(w, 0)->id == CMD_THEME_DARK && row(w, 0)->state == SEEK_PLAIN);
    win_edit(w, "insertNewline");
    CHECK(app.prof.set.theme == THEME_DARK);
    ask(w, "dark");
    CHECK(row(w, 0)->state == SEEK_CHOSEN);
    win_command(w, CMD_THEME_AUTO);
    win_focus(w, FOCUS_PAGE);
}

/**
 * Check the signs that limit the list, the arrows, and the keys for rows and tabs.
 * @param w (Win*)
 * @return (void)
 */
static void keys(Win* w) {
    ask(w, ">");
    CHECK(w->palette->list.rows.n > 80 && has(w, SEEK_COMMANDS) && !has(w, SEEK_TABS));
    ask(w, ">otters");
    CHECK(!has(w, SEEK_TABS) && !has(w, SEEK_WEB));
    ask(w, "@");
    CHECK(w->palette->list.rows.n >= 3 && has(w, SEEK_TABS) && !has(w, SEEK_COMMANDS));
    ask(w, "@otters");
    CHECK(w->palette->list.rows.n == 1);
    ask(w, "/otters");
    CHECK(!has(w, SEEK_COMMANDS) && !has(w, SEEK_WEB) && !has(w, SEEK_TABS));
    ask(w, "@");
    const int n = (int)w->palette->list.rows.n, first = row(w, 0)->id, second = row(w, 1)->id;
    win_edit(w, "moveUp");
    CHECK(w->palette->sel == n - 1);
    win_edit(w, "moveDown");
    win_edit(w, "moveDown");
    CHECK(w->palette->sel == 1);
    const size_t tabs = w->tabs.n;
    CHECK(held(w, "Backspace") && w->tabs.n == tabs - 1 && palette_on(w));
    CHECK(place(w, SEEK_TAB, second) < 0 && row(w, 0)->id == first);
    CHECK(held(w, "1") && win_tab(w)->id == first && !palette_on(w));
    CHECK(!held(w, "1"));
    ask(w, "@");
    win_command(w, CMD_CLOSE_TAB);
    win_focus(w, FOCUS_PAGE);
}

/**
 * Check that a choice goes up for the same letters, is said to have keys once, is kept in a file,
 * and is gone with the history.
 * @param w (Win*)
 * @param dir (const char*)
 * @return (void)
 */
static void learns(Win* w, const char* dir) {
    char path[600];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/commands", dir);
    used_clear();
    ask(w, "copy");
    const int first = row(w, 0)->id, other = CMD_COPY_CLEAN;
    CHECK(first == CMD_COPY_URL && place(w, SEEK_COMMAND, other) > 0);
    palette_run(w, place(w, SEEK_COMMAND, other), false);
    ask(w, "copy");
    CHECK(row(w, 0)->id == other);
    win_focus(w, FOCUS_PAGE);
    CHECK(file_read(path, &b) && str_find(buf_str(&b), S("copy-without-tracking")) >= 0);
    CHECK(str_find(buf_str(&b), S("example")) < 0);
    win_command(w, CMD_BAR);
    CHECK(has(w, SEEK_RECENT) && place(w, SEEK_COMMAND, other) >= 0);
    for (int i = 0; i < 5; i++) {
        w->toast.until = 0;
        ask(w, "reload");
        win_edit(w, "insertNewline");
        const bool said = w->toast.until > 0 && strstr(w->toast.text, "Next time");
        CHECK(said == (i == 2));
    }
    for (int i = 0; i < 400; i++) {
        char t[24];
        snprintf(t, sizeof t, "letters %d", i);
        used_note(str_c(t), "pin-tab");
    }
    b.n = 0;
    CHECK(file_read(path, &b) && b.n < 30000);
    CHECK(!strcmp(used_recent(0), "pin-tab"));
    used_clear();
    b.n = 0;
    CHECK(!used_recent(0) && file_read(path, &b) && !b.n);
    buf_free(&b);
}

/**
 * Check that a private window finds commands but notes nothing.
 * @return (void)
 */
static void in_private(void) {
    KEEP_APP;
    used_clear();
    private_window(S("https://p.example/"));
    app_enter(app_private());
    Win* w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    ask(w, "copy address");
    CHECK(row(w, 0)->id == CMD_COPY_URL);
    win_edit(w, "insertNewline");
    CHECK(!used_recent(0));
    win_command(w, CMD_BAR);
    CHECK(!has(w, SEEK_RECENT));
    win_command(w, CMD_CLOSE_WINDOW);
    private_end();
}

/**
 * Check that commands are found in the language of the interface and in English.
 * @param w (Win*)
 * @return (void)
 */
static void languages(Win* w) {
    static const struct {
        const char *tag, *typed;
        int first;
    } cases[] = {
        {"de", "tab schließen", CMD_CLOSE_TAB}, {"de", "einstellungen", CMD_SETTINGS},
        {"de", "settings", CMD_SETTINGS},       {"de", "einstellugnen", CMD_SETTINGS},
        {"ja", "設定", CMD_SETTINGS},           {"es", "ajustes", CMD_SETTINGS},
        {"ar", "الإعدادات", CMD_SETTINGS},      {"fr", "incognito", CMD_NEW_PRIVATE},
    };

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        language_choose(cases[i].tag);
        ask(w, cases[i].typed);
        if (row(w, 0)->id != cases[i].first)
            printf("%s: %s\n", cases[i].typed, row(w, 0)->title);
        CHECK(row(w, 0)->id == cases[i].first);
        win_focus(w, FOCUS_PAGE);
    }
    language_choose("en");
}

/**
 * Check that the card keeps its size whatever is typed, that the chosen row is in sight, and that
 * rows can be hit where they are drawn.
 * @param w (Win*)
 * @return (void)
 */
static void sizes(Win* w) {
    static const f32 size[][2]       = {{800, 600}, {1280, 800}, {500, 320}};
    static const char* const typed[] = {"", "s", "close", "zzzz", ">", "@"};
    for (size_t k = 0; k < ARRAY_LEN(size); k++) {
        win_resize(w, size[k][0], size[k][1], 2);
        win_command(w, CMD_BAR);
        settle(w);
        const Rect card = w->g.card;
        CHECK(card.y >= 0 && card.y + card.h <= size[k][1] && card.x >= 0 &&
              card.x + card.w <= size[k][0]);
        for (size_t i = 0; i < ARRAY_LEN(typed); i++) {
            ask(w, typed[i]);
            CHECK(w->g.card.h == card.h && w->g.card.y == card.y);
            for (size_t j = 0; j < w->palette->list.rows.n; j++) {
                const Rect r = palette_rect(w, w->palette->sel);
                CHECK(r.h > 35 && r.y >= w->g.sug.y && r.y + r.h <= w->g.sug.y + w->g.sug.h + 1);
                const HitId h = chrome_hit(w, r.x + 40, r.y + r.h / 2);
                CHECK(h.kind == H_SUG && h.i == w->palette->sel);
                win_edit(w, "moveDown");
            }
        }
        win_focus(w, FOCUS_PAGE);
    }
    win_resize(w, 1200, 800, 2);
    settle(w);
}

/**
 * Check what a screen reader is told: group, title, state and keys.
 * @param w (Win*)
 * @return (void)
 */
static void spoken(Win* w) {
    Buf b = {0};
    ask(w, "close tab");
    ax_name(w, (HitId){H_SUG, 0}, &b);
    CHECK(str_starts(buf_str(&b), S("Commands, Close Tab")));
    if (os_brand.meta_keys)
        CHECK(str_ends(buf_str(&b), S("Command-W")));
    ask(w, "spelling");
    b.n = 0;
    ax_name(w, (HitId){H_SUG, 0}, &b);
    CHECK(str_find(buf_str(&b), app.prof.set.spelling ? S(", On") : S(", Off")) > 0);
    HitIds v = {0};
    access_list(w, H_SUG, &v);
    CHECK(v.n >= 1 && ax_selected(w, (HitId){H_SUG, 0}));
    vec_free(&v);
    buf_free(&b);
    win_focus(w, FOCUS_PAGE);
}

/**
 * Choose the row with a title in the list that is open.
 * @param w (Win*)
 * @param title (const char*)
 * @return (bool) false when there is none
 */
static bool pick(Win* w, const char* title) {
    for (size_t i = 0; palette_on(w) && i < w->palette->list.rows.n; i++)
        if (!strcmp(w->palette->list.rows.p[i].title, title)) {
            palette_run(w, (int)i, false);
            return true;
        }
    printf("no row \"%s\"\n", title);
    return false;
}

/**
 * Open the list, go into a step by its title and choose a row there.
 * @param w (Win*)
 * @param step (const char*)
 * @param title (const char*)
 * @return (bool)
 */
static bool into(Win* w, const char* step, const char* title) {
    ask(w, step);
    return pick(w, step) && palette_on(w) && w->palette->way.n == 1 && pick(w, title);
}

/**
 * Check the ways in and back: Return and Tab, Backspace and Escape, and what was typed before.
 * @param w (Win*)
 * @return (void)
 */
static void ways(Win* w) {
    ask(w, "theme");
    CHECK(row(w, 0)->kind == SEEK_STEP && row(w, 0)->more);
    win_edit(w, "insertTab");
    CHECK(w->palette->way.n == 1 && !w->cmd.text.n && w->palette->list.rows.n == 3);
    CHECK_STR(str_c(w->palette->way.p[0].label), S("Appearance"));
    win_insert_text(w, S("da"));
    CHECK(w->palette->list.rows.n == 1);
    win_edit(w, "deleteBackward");
    win_edit(w, "deleteBackward");
    CHECK(w->palette->way.n == 1);
    win_edit(w, "deleteBackward");
    CHECK(!w->palette->way.n);
    CHECK_STR(buf_str(&w->cmd.text), S("theme"));
    win_edit(w, "insertNewline");
    CHECK(w->palette->way.n == 1);
    win_edit(w, "cancelOperation");
    CHECK(palette_on(w) && !w->palette->way.n);
    win_edit(w, "cancelOperation");
    CHECK(!palette_on(w));
    CHECK(into(w, "Appearance", "Dark") && app.prof.set.theme == THEME_DARK && !palette_on(w));
    CHECK(into(w, "Appearance", "Match System") && app.prof.set.theme == THEME_AUTO);
}

/**
 * Check what the steps do to the tab in front, and that Undo brings back what was removed.
 * @param w (Win*)
 * @return (void)
 */
static void in_steps(Win* w) {
    Buf clip = {0};
    Tab* t   = win_open(w, S("https://steps.example/a?utm_source=x"), true, -1);
    fake_host(t->page)->title(t, S("Steps"));
    CHECK(into(w, "Copy Address As", "Title and Address"));
    plat_clip_read(&clip);
    CHECK(str_starts(buf_str(&clip), S("Steps\nhttps://steps.example/a")));
    buf_free(&clip);
    CHECK(into(w, "Zoom", "150%") && fabsf(page_zoom(t->page) - 1.5f) < .01f);
    ask(w, "Zoom");
    CHECK(pick(w, "Zoom"));
    for (size_t i = 0; i < w->palette->list.rows.n; i++)
        CHECK((row(w, (int)i)->state == SEEK_CHOSEN) == !strcmp(row(w, (int)i)->title, "150%"));
    win_focus(w, FOCUS_PAGE);

    ask(w, "Move Tab to");
    CHECK(pick(w, "Move Tab to"));
    win_insert_text(w, S("Fish"));
    win_edit(w, "insertNewline");
    CHECK(t->folder && !strcmp(t->folder->name, "Fish") && t->pinned);
    CHECK(into(w, "Move Tab to", "Take Out of All Folders") && !t->folder);
    vec_push(&app.prof.set.spaces, ((Space){.name = str_dupz(S("One"))}));
    vec_push(&app.prof.set.spaces, ((Space){.name = str_dupz(S("Two"))}));
    CHECK(into(w, "Move Tab to", "Two") && t->space == 1 && w->space == 0);
    CHECK(into(w, "Space", "Two") && w->space == 1);
    settle(w);
    CHECK(into(w, "Space", "One") && w->space == 0);

    profile_visit(&app.prof, S("https://steps.example/b"), S("B"), false);
    win_select(w, tabs_find(w, t));
    CHECK(profile_title(&app.prof, S("https://steps.example/b")).n);
    CHECK(into(w, "Clear Data of This Site", "Its Pages in the History"));
    CHECK(!profile_title(&app.prof, S("https://steps.example/b")).n && w->toast.call);
    if (w->toast.call)
        w->toast.call(w);
    CHECK(profile_title(&app.prof, S("https://steps.example/b")).n);
    space_select(w, 0);
}

/**
 * Check that settings show their values, change right there, and stay changed.
 * @param w (Win*)
 * @return (void)
 */
static void in_settings(Win* w) {
    const bool clock = app.prof.set.clock;
    ask(w, "clock");
    int i = -1;
    for (size_t k = 0; k < w->palette->list.rows.n; k++)
        i = i < 0 && row(w, (int)k)->kind == SEEK_SETTING ? (int)k : i;
    CHECK(i >= 0 && !strcmp(row(w, i)->says, clock ? "Show" : "Hide"));
    palette_run(w, i, false);
    CHECK(palette_on(w) && app.prof.set.clock == !clock);
    CHECK(!strcmp(row(w, i)->says, clock ? "Hide" : "Show") && w->palette->sel == i);
    palette_run(w, i, false);
    CHECK(app.prof.set.clock == clock);
    const bool follow = app.prof.set.no_follow;
    ask(w, "cross-site");
    for (size_t k = 0; k < w->palette->list.rows.n; k++)
        i = row(w, (int)k)->kind == SEEK_SETTING ? (int)k : i;
    CHECK(!strcmp(row(w, i)->says, follow ? "Prevent" : "Allow"));
    palette_run(w, i, false);
    CHECK(app.prof.set.no_follow == !follow);
    palette_run(w, i, false);
    CHECK(app.prof.set.no_follow == follow);
    CHECK(!app.prof.set.webgpu);
    ask(w, "webgpu");
    for (size_t k = 0; k < w->palette->list.rows.n; k++)
        i = row(w, (int)k)->kind == SEEK_SETTING ? (int)k : i;
    CHECK(!strcmp(row(w, i)->says, "Off") && !g_webgpu_given);
    palette_run(w, i, false);
    CHECK(app.prof.set.webgpu && g_webgpu_given);
    palette_run(w, i, false);
    CHECK(!app.prof.set.webgpu && !g_webgpu_given);
    CHECK(into(w, "Change a Setting", "Put unused tabs to sleep") && w->palette->way.n == 2);
    CHECK(pick(w, "After 2 Hours") && app.prof.set.sleep == 2 && w->palette->way.n == 1);
    win_focus(w, FOCUS_PAGE);
    CHECK(!palette_on(w));
}

/**
 * Check what Command-K again offers for a tab, a page and a command.
 * @param w (Win*)
 * @return (void)
 */
static void actions(Win* w) {
    Tab* t = win_open(w, S("https://pike.example/"), false, -1);
    fake_host(t->page) ? fake_host(t->page)->title(t, S("Pike and perch")) : (void)0;
    set_z(&t->title, S("Pike and perch"));
    ask(w, "pike");
    CHECK(row(w, 0)->kind == SEEK_TAB);
    win_command(w, CMD_BAR);
    CHECK(palette_on(w) && w->palette->way.n == 1 && !strcmp(row(w, 0)->title, "Switch to Tab"));
    win_command(w, CMD_BAR);
    CHECK(palette_on(w) && !w->palette->way.n);
    CHECK_STR(buf_str(&w->cmd.text), S("pike"));
    win_command(w, CMD_BAR);
    CHECK(pick(w, "Pinned") && t->pinned && !palette_on(w));
    ask(w, "pike");
    win_command(w, CMD_BAR);
    CHECK(pick(w, "Move Tab to") && w->palette->way.n == 2 && pick(w, "Two") && t->space == 1);
    ask(w, "@pike");
    win_command(w, CMD_BAR);
    win_edit(w, "insertNewline");
    CHECK(win_tab(w) == t);
    const size_t n = w->tabs.n;
    ask(w, "@pike");
    CHECK(!w->palette->list.rows.n);
    win_command(w, CMD_BAR);
    CHECK(!palette_on(w) && w->tabs.n == n);
    profile_visit(&app.prof, S("https://trout.example/"), S("Trout"), false);
    ask(w, "trout");
    CHECK(row(w, 0)->kind == SEEK_PAGE);
    win_command(w, CMD_BAR);
    CHECK(pick(w, "Remove From History") &&
          !profile_title(&app.prof, S("https://trout.example/")).n);
    ask(w, "print");
    win_command(w, CMD_BAR);
    CHECK(!strcmp(row(w, 0)->title, "Run"));
    win_focus(w, FOCUS_PAGE);
    space_select(w, 0);
}

/**
 * Press keys while the list waits for them.
 * @param w (Win*)
 * @param mods (u8)
 * @param key (u32)
 * @return (bool) whether they were taken
 */
static bool press(Win* w, u8 mods, u32 key) {
    app.front = w;
    return keys_listening(w) &&
           keys_hear(&(KeyPress){.mods = mods, .plain = key < 0x80 ? key : 0, .place = key});
}

/**
 * Open the list on a command and wait for its new keys.
 * @param w (Win*)
 * @param typed (const char*)
 * @param how (const char*) the row to choose
 * @return (void)
 */
static void rebind(Win* w, const char* typed, const char* how) {
    ask(w, typed);
    win_command(w, CMD_BAR);
    CHECK(pick(w, how) && palette_listens(w));
}

/**
 * Check that a shortcut is set, warned about, taken from another command, put back and undone in
 * the list itself.
 * @param w (Win*)
 * @return (void)
 */
static void shortcuts(Win* w) {
    if (!os_brand.meta_keys)
        return;
    rebind(w, "pin or unpin", "Change Shortcut");
    CHECK(press(w, KEY_CTRL | KEY_ALT | KEY_META, 'j'));
    CHECK(palette_on(w) && !w->palette->way.n && !strcmp(command_keys(CMD_PIN), "⌃⌥⌘J"));
    CHECK(strstr(w->toast.text, "is ⌃⌥⌘J now") && w->toast.call);
    w->toast.call(w);
    CHECK(!strcmp(command_keys(CMD_PIN), "⌥⌘P"));

    rebind(w, "duplicate tab", "Add Shortcut");
    CHECK(press(w, 0, 'j') && palette_listens(w) && w->palette->why);
    CHECK(press(w, KEY_META, 'c') && palette_listens(w) && !w->palette->heard.key);
    CHECK(press(w, KEY_META, 'w') && palette_listens(w));
    CHECK(strstr(w->palette->why, "Close Tab") && !strcmp(command_keys(CMD_CLOSE_TAB), "⌘W"));
    CHECK(!strcmp(row(w, 0)->title, "Use It Here") && !strcmp(row(w, 0)->says, "⌘W"));
    const size_t n = w->tabs.n;
    CHECK(!press(w, 0, KEY_RETURN));
    win_edit(w, "insertNewline");
    CHECK(w->tabs.n == n && !strcmp(command_keys(CMD_DUP_TAB), "⌘W"));
    CHECK(!*command_keys(CMD_CLOSE_TAB) && strstr(w->toast.text, "Close Tab"));

    ask(w, "duplicate tab");
    win_command(w, CMD_BAR);
    CHECK(pick(w, "Back to Default Shortcut") && !*command_keys(CMD_DUP_TAB));
    CHECK(!strcmp(command_keys(CMD_CLOSE_TAB), "⌘W"));
    rebind(w, "duplicate tab", "Add Shortcut");
    CHECK(press(w, 0, KEY_ESC) && palette_on(w) && w->palette->way.n == 1 && !w->palette->why);
    win_focus(w, FOCUS_PAGE);
    rebind(w, "pin or unpin", "Change Shortcut");
    CHECK(press(w, 0, KEY_BACK) && !*command_keys(CMD_PIN));
    keys_reset_all();
    rebind(w, "pin or unpin", "Change Shortcut");
    win_focus(w, FOCUS_PAGE);
    CHECK(!keys_listening(w) && !w->palette->why);
    ask(w, "print");
    win_command(w, CMD_BAR);
    CHECK(pick(w, "All Shortcuts") && !palette_on(w));
    CHECK_STR(tab_url(win_tab(w)), S("about:shortcuts"));
}

/**
 * Order numbers for qsort.
 * @param x (const void*)
 * @param y (const void*)
 * @return (int)
 */
static int by_size(const void* x, const void* y) {
    return *(const f64*)x < *(const f64*)y ? -1 : *(const f64*)x > *(const f64*)y;
}

/**
 * Measure how long each letter takes with 10,000 pages in the history and 60 tabs.
 * @param w (Win*)
 * @return (void)
 */
static void quick(Win* w) {
    static const char* const typed[] = {"close tab",     "splt view", "the history of norway",
                                        "example.com/1", "settings",  "weather in berlin"};
    f64 ms[200];
    size_t n = 0;
    for (int i = 0; i < 10000; i++) {
        char url[90], title[90];
        snprintf(url, sizeof url, "https://site%d.example.com/%d/article?id=%d", i % 700, i, i * 7);
        snprintf(title, sizeof title, "The history of place %d in Norway, part %d", i, i % 9);
        profile_visit(&app.prof, str_c(url), str_c(title), false);
    }
    while (w->tabs.n < 60)
        win_open(w, S("https://many.example/"), false, -1);
    for (size_t i = 0; i < ARRAY_LEN(typed); i++) {
        ask(w, "");
        for (const char* p = typed[i]; *p; p++) {
            const f64 t0 = now_ms();
            win_insert_text(w, str_n(p, 1));
            ms[n++] = now_ms() - t0;
        }
    }
    qsort(ms, n, sizeof *ms, by_size);
    printf("a letter with %zu pages: median %.2f ms, 95%% %.2f ms, longest %.2f ms\n",
           app.prof.hist.n, ms[n / 2], ms[n * 95 / 100], ms[n - 1]);
    CHECK(ms[n / 2] < 40);
    win_focus(w, FOCUS_PAGE);
}

/**
 * Test Command-K.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    bool busy;
    if (!scratch_new(dir, "test_palette"))
        return 1;
    fake_with_net = true;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    Win* w = app.wins.p[0];
    win_resize(w, 1200, 800, 2);
    win_navigate(w, S("https://one.example/"));
    win_open(w, S("https://two.example/"), true, -1);
    win_open(w, S("https://three.example/"), true, -1);
    win_focus(w, FOCUS_PAGE);
    empty(w);
    runs(w);
    keys(w);
    learns(w, dir);
    in_private();
    languages(w);
    sizes(w);
    spoken(w);
    ways(w);
    in_steps(w);
    in_settings(w);
    actions(w);
    shortcuts(w);
    quick(w);
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
