#include "../../src/shell/inspect.h"
#include "../../src/shell/inspect_style.h"
#include "../scratch.h"
#include "../test.h"
#include <stdio.h>
#include <stdlib.h>

static const char markup[] =
    "<!doctype html><title>t</title><style>\n/* first */\n:root { --line: #123456 }\n"
    ".big { color: red; /* keep me */\n  margin: 4px;\n  /* padding: 1px; */\n}\n"
    "@media (min-width: 1px) {\n  p { border: 2px solid var(--line); a:hover { color: gold } "
    "top: 1px }\n}\n.big:hover { color: rgb(0, 0, 9) }\n</style>"
    "<h1 id=h class='big one'>Hello</h1><p id=p title=x>text</p>"
    "<div id=g style='display:grid;grid-template-columns:50px 70px;gap:10px;width:200px'><i>a</i>"
    "<i>b</i></div><button id=b>Buy</button><a href=/x>go</a>"
    "<script>\nfunction work(n) {\n  let k = n * 2;\n  return k + 1;\n}</script>";

static Win* front;

/**
 * Load markup as a page of the web and open the tools.
 * @return (Inspect*)
 */
static Inspect* begin(void) {
    Page* p = win_tab(front)->page;
    page_load_html(p, str_c(markup), S("https://site.example/dir/page.html"));
    page_run(p, 2000);
    win_frame(front, now_ms());
    if (!inspect_of(front))
        win_command(front, CMD_INSPECT);
    win_frame(front, now_ms());
    return inspect_of(front);
}

/**
 * Check what an expression gives in the page.
 * @param js (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void gives(const char* js, const char* want) {
    Buf b = {0};
    page_eval(win_tab(front)->page, str_c(js), &b);
    CHECK_STR(buf_str(&b), str_c(want));
    buf_free(&b);
}

/**
 * Find a line with a text in it.
 * @param l (const IList*)
 * @param part (const char*)
 * @return (int) -1: none
 */
static int find(const IList* l, const char* part) {
    for (size_t i = 0; i < l->rows.n; i++) {
        Buf b = {0};
        for (int k = 0; k < l->rows.p[i].nruns; k++)
            buf_puts(&b, l->rows.p[i].run[k].s);
        const bool is = str_find(buf_str(&b), str_c(part)) >= 0;
        buf_free(&b);
        if (is)
            return (int)i;
    }
    return -1;
}

/**
 * Press a part of a line that has a text in it.
 * @param v (Inspect*)
 * @param l (IList*)
 * @param part (const char*)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void press(Inspect* v, IList* l, const char* part, IPart on, int clicks) {
    const int i = find(l, part);
    if (i < 0)
        fprintf(stderr, "no line: %s\n", part);
    CHECK(i >= 0);
    if (i < 0)
        return;
    inspect_panel(v->pane)->row(front, v, l->rows.p[i], on, clicks);
    win_frame(front, now_ms());
}

/**
 * Type into the edit field and enter it.
 * @param text (const char*)
 * @return (void)
 */
static void type(const char* text) {
    win_edit(front, "selectAll");
    win_insert_text(front, str_c(text));
    win_edit(front, "insertNewline");
    win_frame(front, now_ms());
}

/**
 * Choose an element by a selector.
 * @param v (Inspect*)
 * @param selector (const char*)
 * @return (void)
 */
static void choose(Inspect* v, const char* selector) {
    const Json* r  = inspect_ask(v, "DOM.getDocument", "{'depth':0}");
    const int root = (int)json_num(json_get(r, "root"), "nodeId", 0);
    r = inspect_ask(v, "DOM.querySelector", "{'nodeId':%d,'selector':%z}", root, selector);
    inspect_reveal(v, (int)json_num(r, "nodeId", 0));
    win_frame(front, now_ms());
}

/**
 * Return the text of the first sheet of the page.
 * @param v (Inspect*)
 * @param out (Buf*)
 * @return (void)
 */
static void sheet_text(Inspect* v, Buf* out) {
    out->n = 0;
    for (size_t i = 0; i < v->scripts.n; i++)
        if (v->scripts.p[i]->sheet && !out->n) {
            const Json* r = inspect_ask(v, "CSS.getStyleSheetText", "{'styleSheetId':%z}",
                                        v->scripts.p[i]->id + 3);
            buf_puts(out, json_text(r, "text"));
        }
}

/**
 * A sheet is shown as it was written, a change is put into its text, and can be taken back.
 * @return (void)
 */
static void styles(void) {
    Inspect* v = begin();
    Buf b      = {0};
    choose(v, "#h");
    sheet_text(v, &b);
    CHECK(str_find(buf_str(&b), S("/* first */")) > 0 && str_find(buf_str(&b), S("keep me")) > 0);
    const int at = find(&v->right, ".big");
    CHECK(at >= 0 && str_eq(v->right.rows.p[at].end, S("<style>:4")) && v->right.rows.p[at].link);
    press(v, &v->right, "margin: 4px", ION_TEXT, 1);
    CHECK_STR(buf_str(&v->edit.text), S("margin: 4px"));
    type("margin: 9px");
    gives("getComputedStyle(h).marginLeft", "9px");
    sheet_text(v, &b);
    CHECK(str_find(buf_str(&b),
                   S("color: red; /* keep me */\n  margin: 9px;\n  /* padding: 1px; */")) > 0);
    press(v, &v->right, "padding: 1px", ION_BOX, 1);
    gives("getComputedStyle(h).paddingLeft", "1px");
    press(v, &v->right, ".big", ION_TEXT, 1);
    type("width: 88px");
    gives("getComputedStyle(h).width", "88px");
    win_edit(front, "undo");
    win_edit(front, "undo");
    win_edit(front, "undo");
    win_frame(front, now_ms());
    gives("getComputedStyle(h).marginLeft+getComputedStyle(h).paddingLeft", "4px0px");
    sheet_text(v, &b);
    CHECK(str_find(str_c(markup), str_trim(buf_str(&b))) > 0);
    win_edit(front, "redo");
    gives("getComputedStyle(h).marginLeft", "9px");
    gives("document.styleSheets[0].cssRules[1].style.color='green'", "green");
    sheet_text(v, &b);
    CHECK(str_find(buf_str(&b), S("color: green")) > 0 && str_find(buf_str(&b), S("first")) > 0);
    gives("document.styleSheets[0].insertRule('q{top:1px}',0)", "0");
    sheet_text(v, &b);
    CHECK(str_find(buf_str(&b), S("q {")) >= 0 && str_find(buf_str(&b), S("first")) < 0);
    buf_free(&b);
}

/**
 * Variables have their values beside them, colors a mark; states are forced and classes switched.
 * @return (void)
 */
static void switches(void) {
    Inspect* v = begin();
    choose(v, "#p");
    const int at = find(&v->right, "border: 2px solid var(--line)");
    CHECK(at >= 0 && str_eq(v->right.rows.p[at].end, S("2px solid #123456")));
    CHECK(at >= 0 && v->right.rows.p[at].colored);
    choose(v, "#h");
    v->states = v->classes = v->stale = true;
    win_frame(front, now_ms());
    press(v, &v->right, ":hover", ION_BOX, 1);
    gives("getComputedStyle(h).color", "rgb(0, 0, 9)");
    win_mouse_move(front, front->g.page.x + 20, front->g.page.y + 20, (Mods){0}, 0, 0);
    page_run(win_tab(front)->page, 20);
    win_mouse_move(front, 2, 2, (Mods){0}, 0, 0);
    page_run(win_tab(front)->page, 20);
    gives("getComputedStyle(h).color", "rgb(0, 0, 9)");
    press(v, &v->right, ":hover", ION_BOX, 1);
    gives("getComputedStyle(h).color", "rgb(255, 0, 0)");
    press(v, &v->right, ":focus", ION_BOX, 1);
    gives("[h.matches(':focus'), document.activeElement == h].join()", "true,false");
    press(v, &v->right, ":focus", ION_BOX, 1);
    gives("h.matches(':focus')", "false");
    press(v, &v->right, "one", ION_BOX, 1);
    gives("h.className", "big");
    press(v, &v->right, "one", ION_BOX, 1);
    gives("h.className", "big one");
    press(v, &v->right, "New class", ION_TEXT, 1);
    type("two");
    gives("h.className", "big one two");
    v->states = v->classes = false;
}

/**
 * Nodes that were removed or changed come back.
 * @return (void)
 */
static void undoing(void) {
    Inspect* v = begin();
    choose(v, "#p");
    win_edit(front, "deleteBackward");
    gives("document.querySelector('#p')===null", "true");
    win_edit(front, "undo");
    gives("document.querySelector('#h').nextSibling.id", "p");
    win_edit(front, "redo");
    gives("document.querySelector('#p')===null", "true");
    win_edit(front, "undo");
    choose(v, "#p");
    inspect_ask(v, "DOM.setAttributesAsText", "{'nodeId':%d,'text':'id=p lang=de','all':true}",
                v->chosen->id);
    gives("p.lang+p.hasAttribute('title')", "defalse");
    win_edit(front, "undo");
    gives("p.lang+p.title", "x");
    inspect_ask(v, "DOM.setOuterHTML", "{'nodeId':%d,'outerHTML':'<b>1</b><b>2</b>'}",
                v->chosen->id);
    gives("document.querySelectorAll('b').length+h.nextSibling.outerHTML", "2<b>1</b>");
    win_edit(front, "undo");
    gives("document.querySelectorAll('b').length+h.nextSibling.id", "0p");
    win_frame(front, now_ms());
    Buf b = {0};
    choose(v, "#g i:nth-child(2)");
    imenu_selector(v->chosen, &b);
    CHECK_STR(buf_str(&b), S("#g > i:nth-child(2)"));
    gives("h.id='a\\nrm\\x1b[201~\\x9b;x';1", "1");
    win_frame(front, now_ms());
    choose(v, "h1");
    b.n = 0;
    imenu_selector(v->chosen, &b);
    CHECK_STR(buf_str(&b), S("#a\\a rm\\1b \\[201\\~\\9b \\;x"));
    b.n = 0;
    imenu_clean(S("a\x1b[201~\nb\xC2\x9B\xE2\x80\xAEz\r\tq"), &b);
    CHECK_STR(buf_str(&b), S("a[201~\nbz\tq"));
    buf_free(&b);
}

/**
 * The other views: the box, listeners, what assistive technology hears, the stops of Tab.
 * @return (void)
 */
static void views(void) {
    Inspect* v = begin();
    gives("h.addEventListener('click',function pressed(){});1", "1");
    choose(v, "#h");
    v->sub[INSPECT_ELEMENTS] = IVIEW_LISTENERS;
    v->restyle               = true;
    win_frame(front, now_ms());
    CHECK(find(&v->right, "click") >= 0);
    win_press(front, (HitId){H_INSPECT, IN_TOOL + IVIEW_BOX});
    CHECK(v->sub[INSPECT_ELEMENTS] == IVIEW_BOX);
    choose(v, "#g");
    CHECK(find(&v->right, "grid-template-columns: 50px 70px") >= 0);
    DevMark m[20];
    const int n = dev_marks(win_tab(front), dev_node(v->chosen->id), false, m, 20);
    CHECK(n == 4 && m[0].kind == MARK_TRACK && m[0].r.w == 50 && m[1].kind == MARK_GAP &&
          m[1].r.w == 10 && m[2].r.w == 70 && m[2].r.x == m[0].r.x + 60);
    v->sub[INSPECT_ELEMENTS] = IVIEW_ACCESS;
    choose(v, "#b");
    CHECK(find(&v->right, "Role: button") >= 0 && find(&v->right, "Name: Buy") >= 0);
    CHECK(find(&v->right, " : 1") >= 0);
    CHECK(dev_marks(win_tab(front), NULL, true, m, 20) == 2);
    const Json* r = inspect_ask(v, "Accessibility.getTabOrder", "{}");
    const Json* l = json_get(r, "stops");
    CHECK(l && l->child && str_eq(json_text(l->child, "name"), S("Buy")) && l->child->next);
    v->sub[INSPECT_ELEMENTS] = IVIEW_STYLES;
}

/**
 * Breakpoints that write do so without the console of the page, and nothing stops.
 * @return (void)
 */
static void sources(void) {
    Inspect* v = begin();
    inspect_pane(v, INSPECT_SOURCES);
    begin();
    CHECK(v->debugs);
    IScript* s = NULL;
    for (size_t i = 0; i < v->scripts.n; i++)
        s = v->scripts.p[i]->sheet ? s : v->scripts.p[i];
    CHECK(s != NULL);
    if (!s)
        return;
    inspect_show_script(v, s, -1);
    win_frame(front, now_ms());
    CHECK(itext_count(&s->plain) >= 4);
    v->asked_line = 3;
    set_z(&v->editing, S("log"));
    inspect_panel(v->pane)->done(front, v, S("'k is', k"));
    CHECK(v->breaks.n == 1 && v->breaks.p[0].log);
    gives("var said=0;console.log=()=>said++;work(4)+','+said", "9,0");
    bool heard = false;
    for (size_t i = 0; i < v->logs.n; i++)
        heard |= v->logs.p[i]->parts.n == 2 && !strcmp(v->logs.p[i]->parts.p[1]->text, "8");
    CHECK(heard);
    set_z(&v->editing, S("watch"));
    inspect_panel(v->pane)->done(front, v, S("6*7"));
    win_frame(front, now_ms());
    CHECK(find(&v->right, "6*7: 42") >= 0);
    inspect_panel(v->pane)->act(front, v, 8);
    field_set(&v->filter, S("RETURN k"), false);
    inspect_panel(v->pane)->seek(v, true);
    CHECK(v->found.n == 1 && v->found.p[0].in_ == s);
    v->searches = false;
    inspect_map_came(v, s,
                     S("{\"version\":3,\"sources\":[\"a.ts\"],\"sourcesContent\":[\"one\\ntwo\"],"
                       "\"mappings\":\";AAAA;AACA\"}"));
    CHECK(s->maps && v->scripts.p[v->scripts.n - 1]->of == s);
    win_frame(front, now_ms());
    inspect_pane(v, INSPECT_ELEMENTS);
}

/**
 * The tools go into a window of their own and back, and end with it or with the tab.
 * @return (void)
 */
static void apart(void) {
    Inspect* v     = begin();
    const size_t n = app.wins.n;
    const f32 low  = front->g.page.h;
    inspect_move_out(front, v, true);
    win_frame(front, now_ms());
    CHECK(app.wins.n == n + 1 && !inspect_of(front) && front->g.page.h > low);
    Win* own = NULL;
    for (size_t i = 0; i < app.wins.n; i++)
        own = inspect_of(app.wins.p[i]) == v ? app.wins.p[i] : own;
    CHECK(own && own != front);
    if (!own)
        return;
    win_frame(own, now_ms());
    CHECK(own->focus == FOCUS_INSPECT && v->box.w == own->w && v->box.h == own->h);
    inspect_move_out(own, v, false);
    win_frame(front, now_ms());
    CHECK(inspect_of(front) == v && fabsf(front->g.page.h - low) < 1);
    inspect_move_out(front, v, true);
    win_command(front, CMD_INSPECT);
    CHECK(!dev.on);
    dev_pump(now_ms());
}

/**
 * The page has the size of a device, and all of it can be seen.
 * @return (void)
 */
static void device(void) {
    Inspect* v = begin();
    inspect_pane(v, INSPECT_DEVICE);
    win_frame(front, now_ms());
    press(v, &v->left, "iPhone SE", ION_TEXT, 1);
    gives("innerWidth+'x'+innerHeight+'@'+devicePixelRatio", "375x667@2");
    const Rect r = front->g.page;
    CHECK(r.h < 667 && fabsf(r.w / r.h - 375.f / 667) < .02f && dev_scale(win_tab(front)) < 1);
    press(v, &v->right, "Dark", ION_BOX, 1);
    gives("matchMedia('(prefers-color-scheme: dark)').matches", "true");
    inspect_close(front);
    dev_pump(now_ms());
    win_frame(front, now_ms());
    gives("innerWidth>375&&devicePixelRatio==2", "true");
    gives("matchMedia('(prefers-color-scheme: dark)').matches", front->dark ? "true" : "false");
}

/**
 * Squeezed scripts and sheets get lines, and each line knows where it is from.
 * @return (void)
 */
static void layout(void) {
    static const struct {
        const char *from, *to;
        bool css;
    } some[] = {
        {"function a(b){if(b>1){return b*2}else{c()}}",
         "function a(b) {\n  if (b > 1) {\n    "
         "return b * 2\n  } else {\n    c()\n  }\n}\n",
         false},
        {"for(var i=0;i<3;i++)x=/a;{/.test(y)?`q${{a:1}}{`:'{;'",
         "for (var i = 0; i < 3; i++) x = /a;{/.test(y) ? `q${{a:1}}{` : '{;'\n", false},
        {"a=b++/c;d={};e=()=>{}", "a = b++ / c;\nd = {};\ne = () => {}\n", false},
        {".a,.b{color:red;top:1px}@media print{p>i{left:0}}",
         ".a, .b {\n  color: red;\n  top: 1px\n}\n@media print {\n  p>i {\n    left: 0\n  }\n}\n",
         true},
        {"", "\n", false}};

    for (size_t i = 0; i < ARRAY_LEN(some); i++) {
        IText t = {0};
        itext_nice(&t, str_c(some[i].from), some[i].css);
        CHECK_STR(str_c(t.text), str_c(some[i].to));
        itext_free(&t);
    }
    IText t = {0};
    itext_nice(&t, S("a();b();\nc()"), false);
    CHECK(itext_count(&t) == 3 && itext_place(&t, 1).col == 4 && itext_place(&t, 2).line == 1);
    CHECK(itext_line_of(&t, (IPlace){0, 6}) == 1 && itext_line_of(&t, (IPlace){1, 0}) == 2);
    itext_free(&t);
}

/**
 * Source maps lead from a script to what was written and back; damaged ones do no harm.
 * @return (void)
 */
static void maps(void) {
    const Str good = S("{\"version\":3,\"sourceRoot\":\"r\",\"sources\":[\"a\",\"b\"],"
                       "\"sourcesContent\":[\"x\",null],\"mappings\":\"AAAA,IAAC;ACEA,CAAC\"}");
    IMap* m        = imap_parse(good);
    int file       = -1;
    IPlace p       = {0};
    CHECK(m && imap_files(m) == 2);
    if (!m)
        return;
    CHECK_STR(imap_name(m, 1), S("r/b"));
    CHECK(imap_to(m, (IPlace){0, 5}, &file, &p) && file == 0 && p.line == 0 && p.col == 1);
    CHECK(imap_to(m, (IPlace){1, 0}, &file, &p) && file == 1 && p.line == 2);
    CHECK(imap_from(m, 1, 0, &p) && p.line == 1 && p.col == 0 && !imap_from(m, 1, 9, &p));
    imap_free(m);
    CHECK(!imap_parse(S("[]")) && !imap_parse(S("{\"version\":2,\"sources\":[\"a\"]}")));
    srand(3);
    const f64 end = now_ms() + 3000;
    for (int i = 0; i < 40000 && now_ms() < end; i++) {
        char z[200];
        const int n = snprintf(z, sizeof z, STR_FMT, STR_ARG(good));
        for (int k = 1 + rand() % 5; k > 0; k--)
            z[rand() % n] =
                rand() % 2 ? (char)("AZaz09+/;,{}\"[]"[rand() % 15]) : (char)(1 + rand() % 126);
        IText t = {0};
        itext_nice(&t, str_c(z), rand() % 2);
        for (int k = 0; k < itext_count(&t); k++)
            CHECK(itext_place(&t, k).line >= 0);
        itext_free(&t);
        m = imap_parse(str_c(z));
        if (m && imap_to(m, (IPlace){rand() % 3, rand() % 9}, &file, &p))
            CHECK(file >= 0 && file < imap_files(m));
        imap_free(m);
    }
}

/**
 * Damaged sheets are read without harm, and blocks lie within their text.
 * @return (void)
 */
static void odd_sheets(void) {
    static const char good[] =
        "/*a*/.x{a:b;c:url(d;e)}@media print{.y,.z{f:'}'}}.u{g:h;.w{i:j}k:l}}";
    const f64 end = now_ms() + 3000;
    for (int i = 0; i < 40000 && now_ms() < end; i++) {
        char z[120];
        const int n = snprintf(z, sizeof z, "%s", good);
        for (int k = i ? rand() % 6 : 0; k > 0; k--)
            z[rand() % n] = "{};:/*'\"()\\.@ a"[rand() % 15];
        DevSheet s       = {.s = sheet_parse(str_c(z), S(""), ORIGIN_AUTHOR)};
        const bool whole = dev_source_read(&s);
        CHECK(i || whole);
        for (size_t k = 0; k < s.blocks.n; k++) {
            const DevBlock b = s.blocks.p[k];
            CHECK(b.sel <= b.sel_to && b.sel_to <= b.from && b.from <= b.to && b.to <= s.text.n);
        }
        if (s.blocks.n) {
            const DevBlock b = s.blocks.p[(size_t)rand() % s.blocks.n];
            dev_source_splice(&s, b.from, b.to, S("m: n"));
            for (size_t k = 0; k < s.blocks.n; k++)
                CHECK(s.blocks.p[k].from <= s.blocks.p[k].to && s.blocks.p[k].to <= s.text.n);
        }
        vec_free(&s.blocks);
        buf_free(&s.text);
        sheet_unref(s.s);
    }
}

/**
 * A WebTransport session is among the requests, also one that never opened.
 * @return (void)
 */
static void sessions(void) {
    Inspect* v = begin();
    inspect_pane(v, INSPECT_NETWORK);
    gives("new WebTransport('https://localhost:9/x').ready.catch(() => 0); 1", "1");
    const IReq* r = NULL;
    for (const f64 end = now_ms() + 15000; (!r || !r->ended) && now_ms() < end;) {
        app_pump(20);
        os_sleep(5);
        win_frame(front, now_ms());
        for (size_t i = 0; i < v->reqs.n; i++)
            r = !strcmp(v->reqs.p[i]->type, "webtransport") ? v->reqs.p[i] : r;
    }
    CHECK(r && r->ended && r->error && !strcmp(r->url, "https://localhost:9/x"));
}

/**
 * Test the parts of the developer tools.
 * @return (int)
 */
int main(void) {
    ScratchPath dir;
    bool busy;
    layout();
    maps();
    odd_sheets();
    if (!scratch_new(dir, "inspect"))
        return 1;
    CHECK(app_init(dir, false, &busy));
    app_open_initial(NULL, 0);
    front = app.wins.p[0];
    win_resize(front, 1200, 800, 2);
    win_set_key(front, true);
    win_open(front, S("about:blank"), true, -1);
    win_frame(front, now_ms());
    styles();
    switches();
    undoing();
    views();
    sources();
    sessions();
    apart();
    device();
    app_free();
    CHECK(scratch_free(dir));
    TEST_DONE();
}
