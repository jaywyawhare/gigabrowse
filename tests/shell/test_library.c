#include "../scratch.h"
#include "../../src/shell/pages_priv.h"
#include "../../src/shell/import.h"
#include "../../src/shell/keeps.h"
#include "../../src/shell/keep_ui.h"
#include "../../src/shell/window_priv.h"
#include "../test.h"

static Page* page;

/**
 * Build one of our own pages (PageHost.build_page).
 * @param ud (void*)
 * @param p (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (bool)
 */
static bool build(void* ud, Page* p, Document* d, Str url, Str err) {
    return pages_build(&app.prof, p, d, url);
}

/**
 * Check the result of a script as text.
 * @param js (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void eval(const char* js, const char* want) {
    Buf b = {0};
    page_eval(page, str_c(js), &b);
    CHECK_STR(buf_str(&b), str_c(want));
    buf_free(&b);
}

/**
 * Open a page of ours.
 * @param url (const char*)
 * @return (void)
 */
static void open_page(const char* url) {
    page_navigate(page, str_c(url));
    page_run(page, 3000);
}

/**
 * Click the first element that a selector finds.
 * @param sel (const char*)
 * @return (void)
 */
static void click(const char* sel) {
    Buf b = {0};
    buf_printf(&b, "void document.querySelector('%s').click()%c", sel, 0);
    eval(b.p, "undefined");
    buf_free(&b);
    page_run(page, 1000);
}

/**
 * Type a text where the focus is.
 * @param s (const char*)
 * @return (void)
 */
static void type(const char* s) {
    KeyInfo k = {.key = str_c("a"), .code = str_c("KeyA")};
    page_key(page, &k, true);
    page_insert_text(page, str_c(s), false);
    page_key(page, &k, false);
    page_run(page, 1000);
}

/**
 * Type a text into the search field.
 * @param text (const char*)
 * @return (void)
 */
static void search(const char* text) {
    eval("search.value='';void search.focus()", "undefined");
    type(text);
}

/**
 * Press a key and let it go.
 * @param name (const char*)
 * @param alt (bool)
 * @return (void)
 */
static void press(const char* name, bool alt) {
    KeyInfo k = {.key = str_c(name), .code = str_c(name), .alt = alt};
    page_key(page, &k, true);
    page_key(page, &k, false);
    page_run(page, 1000);
}

/**
 * Move, press or release the mouse at a point.
 * @param what (char) 'm', 'd' or 'u'
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void mouse(char what, f32 x, f32 y) {
    MouseInfo m = {.x = x, .y = y, .buttons = what == 'u' ? 0 : 1, .detail = 1};
    if (what == 'm')
        page_mouse_move(page, &m);
    else
        page_mouse_button(page, &m, what == 'd');
    page_run(page, 1000);
}

#define TITLES "[...document.querySelectorAll('.row .name')].map(e=>e.textContent).join('|')"
#define ROWS "document.querySelectorAll('.row').length"

/**
 * Put a page into the history with a time of its own.
 * @param url (const char*)
 * @param title (const char*)
 * @param minutes (f64) ago
 * @return (HistEnt*)
 */
static HistEnt* visited(const char* url, const char* title, f64 minutes) {
    profile_visit(&app.prof, str_c(url), str_c(title), false);
    HistEnt* h = map_get(&app.prof.hist_ix, str_c(url));
    h->last    = wall_ms() - minutes * 6e4;
    return h;
}

/**
 * Rate a page for a text.
 * @param typed (const char*)
 * @param title (const char*)
 * @param url (const char*)
 * @return (f32)
 */
static f32 score(const char* typed, const char* title, const char* url) {
    Words w;
    words_parse(&w, str_c(typed));
    f32 s = words_score(&w, str_c(title), str_c(url));
    words_free(&w);
    return s;
}

/**
 * Check which words find which pages.
 * @return (void)
 */
static void test_words(void) {
    const char *title = "How to prune an Apple tree",
               *url   = "https://www.garden.example/tips/42?q=x";
    CHECK(score("apple prune", title, url) > 0 && score("TREE garden tips", title, url) > 0);
    CHECK(score("apple pear", title, url) == 0 && score("", title, url) > 0);
    CHECK(score("apple", title, url) > score("app", title, url));
    CHECK(score("app", title, url) > score("ppl", title, url) && score("ppl", title, url) > 0);
    CHECK(score("garden", title, url) > score("tips", title, url));
    CHECK(score("https", title, url) == 0);
    CHECK(score("site:garden.example", title, url) > 0 && score("site:example", title, url) > 0);
    CHECK(score("site:www.garden.example apple", title, url) > 0);
    CHECK(score("site:arden.example", title, url) == 0);
    CHECK(score("site:garden.example pear", title, url) == 0);
    CHECK(score("ubung",
                "\xC3\x9C"
                "bung macht",
                "https://a.example/") > 0);
    CHECK(score("\xC3\xBC"
                "bung",
                "U\xCC\x88"
                "BUNG",
                "https://a.example/") > 0);
    CHECK(score("\xD0\xBC\xD0\xB8\xD1\x80", "\xD0\x9C\xD0\x98\xD0\xA0", "https://a.example/") > 0);
    CHECK(score("\xED\x95\x98", "\xED\x95\x9C", "https://a.example/") == 0);
    CHECK(score("m\xC3\xBCller", "", "https://a.example/M%C3%BCller") > 0);
    CHECK(score("\xFF\xC3", "\xE2\x82", "https://a.example/%") == 0);
    Words w;
    size_t a, b;
    words_parse(&w, S("tree app"));
    CHECK(words_next(&w, S("An Apple tree"), 0, &a, &b) && a == 3 && b == 6);
    CHECK(words_next(&w, S("An Apple tree"), 6, &a, &b) && a == 9 && b == 13);
    CHECK(!words_next(&w, S("An Apple tree"), 13, &a, &b));
    words_free(&w);
    words_parse(&w, S("ubu gross"));
    CHECK(words_next(&w, S("a \xC3\x9C\x62u\xCC\x81ng"), 0, &a, &b) && a == 2 && b == 8);
    CHECK(words_next(&w, S("\xC3\x84 U\xCC\x88\x62\x75"), 0, &a, &b) && a == 3 && b == 8);
    CHECK(!words_next(&w, S("\xC3\x9C\x62"), 0, &a, &b));
    CHECK(!words_next(&w, S("\xCC\x88\xC3"), 0, &a, &b));
    words_free(&w);
}

/**
 * Check that the command bar lists the page that fits best first.
 * @return (void)
 */
static void test_bar(void) {
    Profile p;
    Omnibox o = {0};
    Buf c     = {0};
    profile_open(&p, NULL, NULL);
    profile_visit(&p, S("https://a.example/1"), S("Compiler notes"), false);
    profile_visit(&p, S("https://a.example/2"), S("Notes on a pile of books"), false);
    profile_visit(&p, S("https://pile.example/3"), S("Something about notes"), false);
    omni_update(&o, &p, S("else pile"), true, &c);
    CHECK(o.n == 1);
    profile_set_title(&p, S("https://pile.example/3"), S("Something \xC3\x89lse about notes"));
    omni_update(&o, &p, S("notes pile"), true, &c);
    CHECK(o.n == 4 && o.s[0].kind == SUG_SEARCH);
    CHECK_STR(str_c(o.s[3].url), S("https://a.example/1"));
    omni_update(&o, &p, S("else pile"), true, &c);
    CHECK(o.n == 2);
    CHECK_STR(str_c(o.s[1].url), S("https://pile.example/3"));
    omni_clear(&o);
    buf_free(&c);
    profile_close(&p);
}

/**
 * Tell whether a file of the profile contains a text.
 * @param dir (const char*)
 * @param name (const char*)
 * @param what (const char*)
 * @return (bool)
 */
static bool on_disk(const char* dir, const char* name, const char* what) {
    char path[600];
    Buf b = {0};
    snprintf(path, sizeof path, "%s/%s", dir, name);
    file_read(path, &b);
    bool found = str_find(buf_str(&b), str_c(what)) >= 0;
    buf_free(&b);
    return found;
}

/**
 * Check searching, removing and bringing back pages of the history.
 * @param dir (const char*)
 * @return (void)
 */
static void test_history(const char* dir) {
    char url[80], title[80];
    for (int i = 0; i < 500; i++) {
        snprintf(url, sizeof url, "https://%s.example/p/%d", i % 5 ? "many" : "few", i);
        snprintf(title, sizeof title, "Page <i>%d</i> of a long list", i);
        visited(url, title, 60.0 * 24 * 40 + i);
    }
    visited("https://news.example/bread", "A bread that needs no kneading", 1);
    visited("https://other.example/deep/bread/address", "Untitled matter", 2);
    visited("https://news.example/bare", "", 3);
    open_page("about:history");
    eval(ROWS, "120");
    eval("document.querySelector('.name').textContent+'|'+document.querySelector('.u').textContent+"
         "'|'+document.querySelector('i')+document.activeElement.id",
         "A bread that needs no kneading|news.example|nullsearch");
    eval("document.querySelectorAll('.name')[2].textContent", "news.example/bare");
    eval("void scrollTo(0,1e6)", "undefined");
    page_run(page, 1000);
    eval(ROWS, "240");
    search("BREAD");
    eval(ROWS "+found.textContent+document.querySelectorAll('.where').length+scrollY",
         "22 pagesRemove All of Them10");
    eval("document.querySelector('mark').textContent+document.querySelector('.where').textContent",
         "breadother.example/deep/bread/address");
    search("kneading bread");
    eval(ROWS, "1");
    eval("void addEventListener('click',e=>e.preventDefault(),{once:true})", "undefined");
    click(".row .name");
    eval("location.href", "about:history?q=kneading%20bread");
    CHECK(on_disk(dir, "history", "news.example/bread"));
    click(".row [data-do=del]");
    CHECK(app.prof.hist.n == 502 && !on_disk(dir, "history", "news.example/bread"));
    eval(ROWS "+toast.textContent+list.textContent",
         "0Removed \xE2\x80\x9C"
         "A bread that needs no kneading\xE2\x80\x9DUndoNothing in your history matches.");
    click("#toast button");
    CHECK(app.prof.hist.n == 503 && on_disk(dir, "history", "news.example/bread"));
    eval(ROWS "+toast.className", "1toast");
    search("");
    eval("search.value='';void search.dispatchEvent(new Event('input',{bubbles:true}))",
         "undefined");
    click(".row .u");
    eval("search.value+found.textContent", "site:news.example2 pages on news.exampleRemove All of "
                                           "Them");
    click("[data-do=these]");
    CHECK(app.prof.hist.n == 501);
    click("#toast button");
    CHECK(app.prof.hist.n == 503);
    search("untitled OR");
    search("matter");
    press("ArrowDown", false);
    eval("document.activeElement.textContent", "Untitled matter");
    press("ArrowUp", false);
    eval("document.activeElement.id", "search");
    open_page("about:history");
    press("ArrowDown", false);
    press("Backspace", false);
    eval("document.activeElement.textContent", "Untitled matter");
    CHECK(app.prof.hist.n == 502);
    press("Backspace", false);
    CHECK(app.prof.hist.n == 501);
    eval("toast.textContent", "Removed 2 pagesUndo");
    click("#toast button");
    CHECK(app.prof.hist.n == 503);
    press("ArrowDown", false);
    click("section:nth-of-type(2) [data-do=day]");
    CHECK(app.prof.hist.n < 503 && app.prof.hist.n >= 3);
    click("#toast button");
    CHECK(app.prof.hist.n == 503);
    click("[data-do=menu]");
    eval("getComputedStyle(document.querySelector('.menu')).display", "block");
    click("[data-do=hour]");
    CHECK(app.prof.hist.n == 500);
    eval("getComputedStyle(document.querySelector('.menu')).display+toast.textContent",
         "noneRemoved 3 pagesUndo");
    visited("https://late.example/", "Late", 0);
    page_focus(page, false);
    page_focus(page, true);
    page_run(page, 1000);
    eval("document.querySelector('.name').textContent", "Late");
    pages_history_erased();
    page_focus(page, false);
    visited("https://later.example/", "Later", 0);
    page_focus(page, true);
    page_run(page, 1000);
    eval("toast.className", "toast");
}

/**
 * Check changing, moving and removing bookmarks.
 * @param dir (const char*)
 * @return (void)
 */
static void test_bookmarks(const char* dir) {
    static const char* const names[] = {"One", "Two", "Three", "Four"};
    for (int i = 0; i < 4; i++) {
        char url[60];
        snprintf(url, sizeof url, "https://%d.example/", i + 1);
        profile_mark_add(&app.prof, str_c(url), str_c(names[i]), -1);
    }
    open_page("about:bookmarks");
    eval(TITLES, "One|Two|Three|Four");
    click(".row:nth-child(2) [data-do=edit]");
    eval("document.activeElement.value+document.querySelector('.address').value",
         "Twohttps://2.example/");
    type("Zwei <2>");
    eval("void(document.querySelector('.address').value='no address')", "undefined");
    click("[data-do=save]");
    eval("document.querySelector('.bad').textContent", "This is not an address.");
    CHECK_STR(str_c(app.prof.marks.p[1].title), S("Two"));
    eval("void(document.querySelector('.address').value='two.example/x')", "undefined");
    click("[data-do=save]");
    eval(TITLES "+document.activeElement.textContent", "One|Zwei <2>|Three|FourZwei <2>");
    CHECK(on_disk(dir, "bookmarks", "https://two.example/x\tZwei <2>"));
    press("ArrowDown", true);
    eval(TITLES "+document.activeElement.textContent", "One|Three|Zwei <2>|FourZwei <2>");
    press("Backspace", false);
    eval(TITLES "+document.activeElement.textContent", "One|Three|FourFour");
    click("#toast button");
    eval(TITLES, "One|Three|Zwei <2>|Four");
    Buf at = {0};
    page_eval(page,
              S("(()=>{let r=e=>e.getBoundingClientRect(),g=r(document.querySelector('.grip'))"
                ",t=r(document.querySelectorAll('.row')[2]);return [g.x+5,g.y+5,t.bottom-3]"
                ".join(' ')})()"),
              &at);
    buf_putc(&at, 0);
    f32 x = 0, y = 0, to = 0;
    CHECK(sscanf(at.p, "%f %f %f", &x, &y, &to) == 3);
    buf_free(&at);
    mouse('m', x, y);
    mouse('d', x, y);
    mouse('m', x, y + 20);
    mouse('m', x, to);
    press("Escape", false);
    mouse('u', x, to);
    eval(TITLES, "One|Three|Zwei <2>|Four");
    mouse('m', x, y);
    mouse('d', x, y);
    mouse('m', x, to);
    mouse('u', x, to);
    eval(TITLES, "Three|Zwei <2>|One|Four");
    CHECK_STR(str_c(app.prof.marks.p[2].title), S("One"));
    search("example thr");
    eval(ROWS "+''+document.querySelectorAll('.grip').length", "10");
    click(".row [data-do=del]");
    CHECK(app.prof.marks.n == 3 && profile_mark_find(&app.prof, S("https://3.example/")) < 0);
}

/**
 * Check that what is entered in a bookmark goes to that bookmark whatever else happens meanwhile.
 * @return (void)
 */
static void test_editing(void) {
    while (app.prof.marks.n)
        profile_mark_del(&app.prof, 0);
    profile_mark_add(&app.prof, S("https://1.example/"), S("One"), -1);
    profile_mark_add(&app.prof, S("javascript:go()"), S("Two"), -1);
    profile_mark_add(&app.prof, S("https://3.example/"), S("Three"), -1);
    open_page("about:bookmarks");
    click(".row:nth-child(2) [data-do=edit]");
    type("Zwei");
    page_edit_command(page, "insertNewline");
    page_run(page, 1000);
    eval(TITLES, "One|Zwei|Three");
    CHECK_STR(str_c(app.prof.marks.p[1].url), S("javascript:go()"));
    click(".row:nth-child(2) [data-do=edit]");
    type("Deux");
    profile_mark_del(&app.prof, 0);
    bookmarks_refresh(page);
    click("[data-do=save]");
    eval(TITLES, "Deux|Three");
    click(".row:nth-child(1) [data-do=edit]");
    type("Lost");
    profile_mark_del(&app.prof, 0);
    click("[data-do=save]");
    eval(TITLES "+document.activeElement.id", "Threesearch");
    CHECK_STR(str_c(app.prof.marks.p[0].title), S("Three"));
    profile_mark_add(&app.prof, S("https://4.example/"), S("Four"), -1);
    bookmarks_refresh(page);
    click(".row:nth-child(1) [data-do=edit]");
    type("Drei");
    click(".row:nth-child(2) [data-do=del]");
    eval(TITLES, "Drei");
    KeyInfo z = {.key = S("z"), .code = S("KeyZ"), .meta = true};
    page_key(page, &z, true);
    page_key(page, &z, false);
    page_run(page, 1000);
    eval(TITLES "+toast.className", "Drei|Fourtoast");
    click(".row:nth-child(1) [data-do=del]");
    click(".row:nth-child(1) [data-do=del]");
    eval(ROWS "+toast.textContent", "0Removed 2 bookmarksUndo");
    click("#toast button");
    eval(TITLES, "Drei|Four");
    press("ArrowDown", false);
    eval("void document.querySelectorAll('.name')[1].focus()", "undefined");
    profile_mark_add(&app.prof, S("https://0.example/"), S("Zero"), 0);
    bookmarks_refresh(page);
    eval(TITLES "+document.activeElement.textContent", "Zero|Drei|FourFour");
}

/**
 * Check that the keyboard keeps its place when a bookmark leaves a folder for a place so far down
 * that it is not shown there yet.
 * @return (void)
 */
static void test_far(void) {
    enum { IN = 600 };

    Profile* p = &app.prof;
    while (p->marks.n)
        profile_mark_del(p, 0);
    vec_push(&p->marks, (Bookmark){str_dupz(S("")), str_dupz(S("Big")), 0, false});
    for (int i = 0; i < IN; i++) {
        char url[60];
        snprintf(url, sizeof url, "https://s%d.example/", i);
        vec_push(&p->marks, (Bookmark){str_dupz(str_c(url)), str_dupz(str_c(url + 8)), 1, false});
    }
    open_page("about:bookmarks");
    press("ArrowDown", false);
    press("ArrowDown", false);
    eval("document.activeElement.textContent", "s0.example/");
    press("ArrowLeft", true);
    CHECK_STR(str_c(p->marks.p[IN].title), S("s0.example/"));
    CHECK(!p->marks.p[IN].level);
    eval("document.activeElement.textContent", "s1.example/");
    while (p->marks.n)
        profile_mark_del(p, 0);
}

/**
 * Check that only our own pages are filled: a tab may be on its way to one while it still shows a
 * document that would like to know the history.
 * @param dir (const char*)
 * @return (void)
 */
static void test_trap(const char* dir) {
    char path[600], url[620];
    snprintf(path, sizeof path, "%s/trap.html", dir);
    snprintf(url, sizeof url, "file://%s", path);
    file_write(path, S("<p id=tools><p id=search><p id=found><p id=list><p id=toast>"));
    open_page(url);
    char ours[] = "about:history";
    Tab t       = {.page = page, .url = ours};
    Win w       = {0};
    vec_push(&w.tabs, &t);
    vec_push(&app.wins, &w);
    pages_touch(LIB_HISTORY);
    pages_refresh();
    eval("list.innerHTML", "");
    open_page("about:history");
    visited("https://new.example/", "New", 0);
    pages_touch(LIB_HISTORY);
    pages_refresh();
    eval("document.querySelector('.name').textContent", "New");
    vec_free(&w.tabs);
    vec_free(&app.wins);
    os_remove(path);
}

/**
 * Check that files with nonsense in them give lists that can be shown.
 * @param dir (const char*)
 * @return (void)
 */
static void test_damage(const char* dir) {
    static const char* const times[] = {"nan", "inf", "-inf", "1e300", "-1e18", "0", "x"};
    char path[600];
    Buf b = {0};
    Profile p;
    bool busy;
    for (size_t i = 0; i < ARRAY_LEN(times); i++)
        buf_printf(&b, "e\thttps://%zu.example/\tT\t%s\t-3\tnan\n", i, times[i]);
    buf_puts(&b, S("e\n\t\t\ne\thttps://cut"));
    snprintf(path, sizeof path, "%s/history", dir);
    file_write(path, buf_str(&b));
    b.n = 0;
    for (size_t i = 0; i < ARRAY_LEN(times); i++)
        buf_printf(&b, "https://a.example/\t/nowhere/%zu\t9\t%s\t%s\n", i, times[i], times[i]);
    buf_puts(&b, S("https://a.example/\t\t1\t1\t1\n\t/nowhere/x\t1\t1\t1\n"));
    snprintf(path, sizeof path, "%s/downloads", dir);
    file_write(path, buf_str(&b));
    buf_free(&b);
    CHECK(profile_open(&p, dir, &busy) && p.hist.n == ARRAY_LEN(times));
    CHECK(p.dls.n == ARRAY_LEN(times));
    for (size_t i = 0; i < p.hist.n; i++)
        CHECK(p.hist.p[i]->last >= 0 && p.hist.p[i]->last < 1e15);
    for (size_t i = 0; i < p.dls.n; i++)
        CHECK(p.dls.p[i]->when >= 0 && p.dls.p[i]->when < 1e15 && p.dls.p[i]->got >= 0);
    app.prof = p;
    open_page("about:history");
    eval(ROWS "+' '+document.querySelectorAll('section').length", "7 2");
    open_page("about:downloads");
    eval(ROWS, "7");
    profile_close(&app.prof);
}

/**
 * Add a download that has ended.
 * @param path (const char*)
 * @param state (DlState)
 * @param when (f64)
 * @return (Download*)
 */
static Download* downloaded(const char* path, DlState state, f64 when) {
    Download* d = xcalloc(1, sizeof *d);
    d->url      = str_dupz(S("https://files.example/x"));
    d->path     = str_dupz(str_c(path));
    d->state    = (u8)state;
    d->got      = 1500000;
    d->total    = 6000000;
    d->t0       = now_ms() - 1000;
    d->when     = when;
    d->fd       = -1;
    vec_push(&app.prof.dls, d);
    return d;
}

/**
 * Check the rows of downloads that wait for an answer.
 * @param dir (const char*)
 * @return (void)
 */
static void test_held(const char* dir) {
    char path[600], part[620];
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/Tool%d.dmg", dir, i);
        snprintf(part, sizeof part, "%s.download", path);
        file_write(part, S("x"));
        Download* d = downloaded(path, DL_HELD, wall_ms() + i);
        d->part     = str_dupz(str_c(part));
        d->verdict  = (FileVerdict){.kind = FK_DISK};
    }
    size_t n = app.prof.dls.n;
    open_page("about:downloads");
    eval("[...document.querySelector('.row').querySelectorAll('.sub,.flat,.cross')]"
         ".map(e=>e.textContent.replace(/ .*? \xC2\xB7.*/,'')).join('|')",
         "Disk|What is in it can be an app or an installer.|Delete|Keep");
    eval("(()=>{const e=document.querySelector('.name span'),t=e.firstChild,r=new Range(),"
         "x=i=>{r.setStart(t,i);r.setEnd(t,i+1);return r.getBoundingClientRect().x};"
         "t.data='\\u0641\\u0627 2.command';return x(11)>x(4)&&x(4)>x(3)&&x(4)>x(0)})()",
         "true");
    click("[data-do=clear]");
    CHECK(app.prof.dls.n == 2);
    click("#toast button");
    CHECK(app.prof.dls.n == n);
    click(".row [data-do=trash]");
    CHECK(app.prof.dls.n == n - 1 && !os_exists(part));
    click(".row [data-do=keep]");
    const Download* d = vec_last(&app.prof.dls);
    CHECK(d->state == DL_DONE && os_exists(d->path));
    eval("document.querySelector('.row .flat').textContent", os_brand.show_file);
    os_remove(d->path);
}

/**
 * Check what the page says about downloads, following one, and clearing the list.
 * @param dir (const char*)
 * @return (void)
 */
static void test_downloads(const char* dir) {
    char here[600];
    f64 now = wall_ms();
    snprintf(here, sizeof here, "%s/here.pdf", dir);
    file_write(here, S("x"));
    downloaded(here, DL_DONE, now - 4000);
    downloaded("/nowhere/gone.tar.gz", DL_DONE, now - 3000);
    downloaded("/nowhere/bad<b>.zip", DL_FAILED, now - 2000)->err = str_dupz(S("server error 500"));
    Download* d = downloaded("/nowhere/now.iso", DL_ACTIVE, now - 1000);
    open_page("about:downloads");
    eval(TITLES, "now.iso|bad<b>.zip|gone.tar.gz|here.pdf");
    eval("[...document.querySelectorAll('.kind')].map(e=>e.textContent).join()", "ISO,ZIP,GZ,PDF");
    eval("[...document.querySelectorAll('.sub')].map(e=>e.textContent.split(' \xC2\xB7 "
         "')[0]).join()",
         "1.5 MB of 6.0 MB,Failed: server error 500,Moved or deleted,1.5 MB");
    char want[128];
    snprintf(want, sizeof want, "Clear List,Cancel,Try Again,Download Again,%s",
             os_brand.show_file);
    eval("[...document.querySelectorAll('.flat')].map(e=>e.textContent).join()", want);
    eval("document.querySelector('.track').getAttribute('aria-valuenow')+"
         "document.querySelector('.track>div').style.width",
         "2525%");
    eval("const t=document.querySelector('.track');String(t.firstChild.getBoundingClientRect()"
         ".left===t.getBoundingClientRect().left)",
         "true");
    d->got = 3000000;
    eval("void(window.row=document.querySelector('.row'))", "undefined");
    downloads_refresh(page);
    eval("document.querySelector('.track>div').style.width+"
         "(row===document.querySelector('.row'))",
         "50%true");
    eval("void document.querySelector('.name').focus()", "undefined");
    d->state = DL_DONE;
    downloads_refresh(page);
    eval("document.querySelectorAll('.track').length+document.activeElement.textContent",
         "0now.iso");
    d->state = DL_ACTIVE;
    downloads_refresh(page);
    click("[data-do=clear]");
    CHECK(app.prof.dls.n == 1 && app.prof.dls.p[0] == d);
    eval(TITLES "+tools.className", "now.isotools idle");
    click("#toast button");
    CHECK(app.prof.dls.n == 4 && app.prof.dls.p[3] == d);
    eval(TITLES, "now.iso|bad<b>.zip|gone.tar.gz|here.pdf");
    search("tar gone");
    eval(TITLES, "gone.tar.gz");
    click(".row [data-do=del]");
    CHECK(app.prof.dls.n == 3 && os_exists(here));
    d->state = DL_CANCELED;
    os_remove(here);
    test_held(dir);
}

/**
 * Check that what comes from another browser shows in lists that are open, and is found by words.
 * @param dir (const char*)
 * @return (void)
 */
static void test_import(const char* dir) {
    char path[600];
    snprintf(path, sizeof path, "%s/export.html", dir);
    FILE* f = fopen(path, "w");
    CHECK(f != NULL);
    if (!f)
        return;
    fputs("<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p><DT><A HREF=\"https://brought.example/\">"
          "Brought <along></A></DL>",
          f);
    fclose(f);
    open_page("about:bookmarks");
    eval("document.querySelector('#tools a').href", "about:import");
    ImportReport r = import_file(&app.prof, str_c(path));
    os_remove(path);
    CHECK(r.state == IMPORT_DONE && r.marks.added == 1);
    bookmarks_refresh(page);
    search("brought");
    eval(ROWS, "1");
    open_page("about:history");
    search("moonlit");
    eval(ROWS, "0");
    size_t known = 0;
    char url[] = "https://lake.example/", title[] = "Moonlit lake";
    const HistEnt it = {.url = url, .title = title, .last = wall_ms(), .visits = 2};
    CHECK(profile_add_history(&app.prof, &it, 1, &known) == 1);
    history_refresh(page);
    eval(TITLES, title);
    click(".row [data-do=del]");
    CHECK(!on_disk(dir, "history", "lake.example"));
    click("#toast button");
    CHECK(on_disk(dir, "history", "lake.example"));
}

/**
 * Check the sides of a note, a quoted line and the margins of rows, read left to right.
 * @return (void)
 */
static void unturned(void) {
    open_page("about:bookmarks");
    eval("const a=document.getElementById('aside').getBoundingClientRect();"
         "String(document.documentElement.dir+' '+(a.left<innerWidth/2))",
         " true");
    eval("const s=getComputedStyle(document.querySelector('.t .name'));"
         "s.marginLeft+' '+s.marginRight",
         "0px 8px");
    eval("const o=getComputedStyle(document.querySelector('.own'));"
         "o.borderLeftWidth+' '+o.borderRightWidth+' '+o.paddingLeft+' '+o.paddingRight",
         "3px 0px 9px 0px");
    open_page("about:history");
    eval("getComputedStyle(document.querySelector('.day .flat')).marginRight+' '+"
         "getComputedStyle(document.querySelector('.cross')).marginRight",
         "-8px -3px");
    Buf url = {0};
    keep_copy_url(keeps_find(keeps_all(), S("https://1.example/")), &url);
    open_page(buf_str(&url).p);
    buf_free(&url);
    eval("const q=getComputedStyle(document.querySelector('.text blockquote'));"
         "q.borderLeftWidth+' '+q.borderRightWidth+' '+q.paddingLeft+' '+q.paddingRight",
         "3px 0px 18px 0px");
}

/**
 * Check that the pages of the library are turned around in a language written from right to left.
 * @return (void)
 */
static void turned(void) {
    words_use(S("ar"));
    open_page("about:bookmarks");
    eval("const a=document.getElementById('aside').getBoundingClientRect();"
         "String(document.documentElement.dir+' '+(a.left>innerWidth/2))",
         "rtl true");
    eval("const s=getComputedStyle(document.querySelector('.t .name'));"
         "s.marginLeft+' '+s.marginRight",
         "8px 0px");
    eval("String(document.querySelector('.t bdi')!==null)", "true");
}

/**
 * Check our pages in both directions with a marked page that has a note and a copy.
 * @return (void)
 */
static void test_turned(void) {
    profile_mark_add(&app.prof, S("https://1.example/"), S("One"), -1);
    int mark = (int)app.prof.marks.n - 1;
    Keep* x  = keeps_get(keeps_all(), S("https://1.example/"));
    CHECK(x != NULL);
    if (x) {
        set_z(&x->note, S("a note"));
        CHECK(keep_copy_write(keeps_all(), x, &(KeepCopy){.title = S("One"), .text = S("> said")}));
        unturned();
        turned();
    }
    words_use(S("en"));
    keeps_drop(keeps_all(), S("https://1.example/"));
    profile_mark_del(&app.prof, mark);
}

/**
 * Test the lists against a profile in a directory of its own.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    bool busy;
    CHECK(scratch_new(dir, "browser-test"));
    test_words();
    test_bar();
    app = (App){0};
    CHECK(profile_open(&app.prof, dir, &busy));
    app.b = browser_new(&(BrowserConfig){0});
    page  = page_new(app.b, &(PageHost){.build_page = build}, 900, 700, 1);
    test_history(dir);
    test_bookmarks(dir);
    test_editing();
    test_far();
    test_turned();
    test_import(dir);
    test_downloads(dir);
    test_trap(dir);
    profile_close(&app.prof);
    test_damage(dir);
    page_free(page);
    browser_free(app.b);
    app.b = NULL;
    scratch_free(dir);
    TEST_DONE();
}
