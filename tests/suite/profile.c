#include "../../src/shell/shell.h"
#include "kit/kit.h"

static const char* const files[] = {"session", "settings", "history", "bookmarks", "downloads"};

/**
 * Fill a profile with a bit of everything and wait until it is on the disk.
 * @return (void)
 */
static void fill(void) {
    go("~h~/r?body=<title>first</title>1");
    command(CMD_BOOKMARK);
    ask("open ~h~/r?body=<title>second</title>2");
    loaded();
    command(CMD_PIN);
    see_file("profile/session", "second");
    see_file("profile/session", "first");
    see_file("profile/bookmarks", "first");
    see_file("profile/history", "second");
}

/**
 * Check that the browser is up and shows pages.
 * @return (void)
 */
static void works(void) {
    ask("open ~h~/r?body=works");
    loaded();
    expect("document.body.innerText", "works");
}

/**
 * After kill -9 the tabs are back, the pinned one pinned, and none is lost.
 * @return (void)
 */
static void killed(void) {
    spoil();
    fresh();
    fill();
    browser_kill();
    browser_start((Start){0});
    see("title=\"first\"");
    see("title=\"second\"");
    see("pinned=1");
    go("about:bookmarks");
    expect("document.body.innerText.includes('first')", "true");
}

/**
 * Six kills in a row, each at another moment of the start, leave a whole profile.
 * @return (void)
 */
static void killed_often(void) {
    spoil();
    fresh();
    fill();
    for (int i = 0; i < 6; i++) {
        browser_kill();
        browser_start((Start){.dead_end = true});
        rest(i * 25);
    }
    browser_kill();
    browser_start((Start){0});
    see("title=\"first\"");
    see("title=\"second\"");
}

/**
 * The start with addresses given keeps the tabs of last time.
 * @return (void)
 */
static void with_address(void) {
    spoil();
    fresh();
    fill();
    browser_quit();
    browser_start((Start){.arg = "~h~/r?body=<title>given</title>given"});
    loaded();
    expect("document.body.innerText", "given");
    see("title=\"first\"");
}

/**
 * Every file of the profile replaced by something it cannot be: the browser starts all the same.
 * @param bytes (Str)
 * @return (void)
 */
static void with_damage(Str bytes) {
    fresh();
    fill();
    browser_quit();
    for (size_t i = 0; i < ARRAY_LEN(files); i++)
        file_write(text("~dir~/profile/%s", files[i]), bytes);
    browser_start((Start){0});
    works();
    go("about:history");
    go("about:downloads");
    go("about:settings");
    browser_quit();
    browser_start((Start){0});
    works();
}

/**
 * Empty files.
 * @return (void)
 */
static void emptied(void) {
    spoil();
    with_damage(S(""));
}

/**
 * Bytes at random.
 * @return (void)
 */
static void noise(void) {
    spoil();
    char b[20000];
    u32 x = 12345;
    for (size_t i = 0; i < sizeof b; i++) {
        x    = x * 1103515245 + 12345;
        b[i] = (char)(x >> 16);
    }
    with_damage(str_n(b, sizeof b));
}

/**
 * Lines that are almost right: huge numbers, missing fields, endless fields.
 * @return (void)
 */
static void almost_right(void) {
    spoil();
    Buf b = {0};
    buf_puts(&b,
             S("w\t1e99\t-5\tnan\tinf\t99999999999\t-7\nt\nt\t\t\t\t\t\t\nfolder\t\t-1\t9999\t7\n"
               "in\t99999\nspace\t\t99\nspace\tx\t-1\nzoom\tlocalhost\t-100\nside-width\t1e30\n"
               "theme\t99\ntext-size\t-3\nsearch\tnobody\nunknown\tline\n+\n+\t\n"
               "http://x/\t\t99999999999999999999\t-1\t-1\n\t\t\t\t\n\\\n\\x\\\n"));
    for (int i = 0; i < 50; i++)
        buf_puts(&b, S("w\t0\t0\t800\t600\t0\t0\n"));
    buf_puts(&b, S("t\thttp://x/"));
    for (int i = 0; i < 100000; i++)
        buf_putc(&b, 'x');
    with_damage(buf_str(&b));
    buf_free(&b);
}

/**
 * Files cut in the middle of a line keep the lines before it.
 * @return (void)
 */
static void cut_short(void) {
    spoil();
    fresh();
    fill();
    browser_quit();
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        Buf b = {0};
        if (file_read(text("~dir~/profile/%s", files[i]), &b))
            file_write(text("~dir~/profile/%s", files[i]), str_sub(buf_str(&b), 0, b.n - 9));
        buf_free(&b);
    }
    browser_start((Start){0});
    works();
}

/**
 * Folders where files belong, and a profile that cannot be made at all.
 * @return (void)
 */
static void folders_for_files(void) {
    spoil();
    browser_quit();
    host_remove(text("~dir~/profile"));
    for (size_t i = 0; i < ARRAY_LEN(files); i++)
        host_make_dir(text("~dir~/profile/%s", files[i]));
    browser_start((Start){0});
    works();
    command(CMD_BOOKMARK);
    browser_quit();
    host_remove(text("~dir~/profile"));
    file_write(text("~dir~/profile"), S("a file"));
    browser_start((Start){.dead_end = true});
    browser_last();
    host_remove(text("~dir~/profile"));
}

/**
 * A second browser on the same profile says so and ends, without harm to the first.
 * @return (void)
 */
static void two_at_once(void) {
    char* argv[]      = {(char*)(uintptr_t)browser_path(),
                         (char*)(uintptr_t)text("--profile=~dir~/profile"),
                         (char*)(uintptr_t)"--drive=-", NULL};
    const char* env[] = {text("HOME=~dir~/home"), "DRIVE_HIDDEN=1", NULL};
    Child second;
    char how[40];
    fill();
    CHECK(host_spawn(&second, argv, env, text("~dir~/second"), 0));
    CHECK(host_end(&second, false, 15000, how, sizeof how));
    CHECK(!strcmp(how, "exit 1"));
    see_file("second", "another copy is already using the profile");
    works();
    see_file("profile/session", "first");
    spoil();
}

/**
 * A lock that a dead browser left behind does not keep the next one out.
 * @return (void)
 */
static void stale_lock(void) {
    spoil();
    browser_kill();
    see_file("profile/lock", "");
    browser_start((Start){0});
    works();
}

/**
 * Restoring can be turned off; then the start is empty and nothing private is left in the session.
 * @return (void)
 */
static void no_restore(void) {
    spoil();
    fresh();
    fill();
    command(CMD_PIN);
    go("about:settings");
    js("document.querySelector(`a[href*='restore=0']`).scrollIntoView()");
    click("a[href*='restore=0']");
    see_file("profile/settings", "restore\t0");
    browser_quit();
    browser_start((Start){0});
    rest(100);
    CHECK(!has(ask("state"), "title=\"first\""));
}

/**
 * Settings act at once and stay: search engine, theme, layout, size of the text.
 * @return (void)
 */
static void settings(void) {
    spoil();
    static const char* const choices[][2] = {
        {"search=2", "search\t"},    {"theme=2", "theme\t2"},       {"text=2", "text-size\t2"},
        {"compact=1", "compact\t1"}, {"recent=0", "tab-recent\t0"}, {"clock=1", "clock\t1"},
        {"follow=1", "follow\t1"},   {"side=0", "sidebar\t0"}};
    ask("size 1000 900");
    for (size_t i = 0; i < ARRAY_LEN(choices); i++) {
        go("about:settings");
        js(text("document.querySelector(`a[href$='%s']`).scrollIntoView()", choices[i][0]));
        click(text("a[href$='%s']", choices[i][0]));
        see_file("profile/settings", choices[i][1]);
    }
    expect("matchMedia('(prefers-color-scheme:dark)').matches", "true");
    browser_quit();
    browser_start((Start){0});
    command(CMD_BOOKMARKS_BAR);
    for (size_t i = 0; i < ARRAY_LEN(choices); i++)
        see_file("profile/settings", choices[i][1]);
}

/**
 * A web page cannot change a setting, not by a link, a frame, a picture or a guess of the token.
 * @return (void)
 */
static void settings_guarded(void) {
    show("<iframe src='about:settings?block=0'></iframe><img src='about:settings?block=0'><a id=a "
         "href='about:settings?t=00000000000000000000000000000000&block=0'>a</a>");
    click("#a");
    rest(100);
    go("about:settings?t=00000000000000000000000000000000&block=0");
    go("about:settings");
    expect("!!document.querySelector(\"a[href$='block=0']\")", "true");
}

/**
 * Ads and trackers are refused by default, not for the site that is allowed them, and counted.
 * @return (void)
 */
static void blocker(void) {
    spoil();
    serve("/ads", "text/html",
          "<script src='http://doubleclick.net:~port~/ad.js' onerror="
          "\"document.title = 'refused'\"></script><p>page</p>");
    go("~h~/ads");
    expect("document.title", "refused");
    see("doubleclick.net*1");
    command(CMD_BLOCK_SITE);
    see_file("profile/settings", "unblocked\tlocalhost");
    command(CMD_BLOCK_SITE);
    f64 end = now_ms() + 5000;
    Buf b   = {0};
    do {
        b.n = 0;
        file_read(text("~dir~/profile/settings"), &b);
        CHECK(now_ms() < end);
    } while (str_find(buf_str(&b), S("unblocked\tlocalhost")) >= 0);
    buf_free(&b);
}

/**
 * Clearing the history empties the page, the file and the suggestions.
 * @return (void)
 */
static void clear_history(void) {
    spoil();
    go("~h~/r?body=<title>secretpage</title>x");
    see_file("profile/history", "secretpage");
    tell("cmd %d", CMD_CLEAR_HISTORY);
    see("ask confirm");
    ask("button Clear");
    for (int i = 0; i < 3 && has(ask("state"), "ask "); i++)
        ask("button OK");
    go("about:history");
    expect("document.body.innerText.includes('secretpage')", "false");
    browser_quit();
    Buf b = {0};
    file_read(text("~dir~/profile/history"), &b);
    CHECK(str_find(buf_str(&b), S("secretpage")) < 0);
    buf_free(&b);
    browser_start((Start){0});
}

/**
 * The history searches titles and addresses, forgets one page, and brings it back.
 * @return (void)
 */
static void history(void) {
    spoil();
    fresh();
    go("~h~/r?body=<title>Zebra crossing</title>x");
    go("~h~/r?body=<title>Other</title>x");
    go("about:history");
    click("#search");
    type("zebr");
    expect("document.querySelectorAll('.row').length", "1");
    click(".row .cross");
    expect("document.querySelectorAll('.row').length", "0");
    expect("getComputedStyle(document.querySelector('[data-do=undo]')).visibility", "visible");
    click("[data-do=undo]");
    expect("document.querySelectorAll('.row').length", "1");
}

/**
 * Pages with a password, of data: and of about: leave no trace where they should not.
 * @return (void)
 */
static void no_traces(void) {
    spoil();
    fresh();
    go("http://user:geheim@localhost:~port~/r?body=<title>x</title>x");
    ask("nav data:text/html,<title>dataurl</title>x");
    loaded();
    browser_quit();
    for (size_t i = 0; i < ARRAY_LEN(files); i++) {
        Buf b = {0};
        file_read(text("~dir~/profile/%s", files[i]), &b);
        if (str_find(buf_str(&b), S("geheim")) >= 0)
            fail("the password is in the file %s", files[i]);
        buf_free(&b);
    }
}

/**
 * The disk is full from the start: the browser runs, and the old files are still whole.
 * @return (void)
 */
static void full_disk(void) {
    if (in_processes())
        return;
    spoil();
    fresh();
    fill();
    browser_quit();
    browser_start((Start){.file_max = 1});
    works();
    command(CMD_BOOKMARK);
    browser_quit();
    browser_start((Start){0});
    see("title=\"first\"");
    see_file("profile/bookmarks", "first");
}

static const Case cases[] = {
    RUN("kill -9", killed),
    RUN("kill -9 while starting", killed_often),
    RUN("started with an address", with_address),
    RUN("empty files", emptied),
    RUN("noise for files", noise),
    RUN("almost right files", almost_right),
    RUN("files cut short", cut_short),
    RUN("folders for files", folders_for_files),
    RUN("two browsers on one profile", two_at_once),
    RUN("lock left behind", stale_lock),
    RUN("without restoring", no_restore),
    RUN("settings", settings),
    RUN("settings are guarded", settings_guarded),
    RUN("blocker", blocker),
    RUN("clear history", clear_history),
    RUN("history", history),
    RUN("no traces", no_traces),
    RUN("disk full from the start", full_disk),
};

SUITE_MAIN("profile", cases)
