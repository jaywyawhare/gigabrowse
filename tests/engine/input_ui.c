#include "os.h"
#include "input_page.h"
#include "image.h"

/**
 * Return the painted 800x600 page, owned by the caller; also saves a PNG when SHOTS names a dir.
 * @param w (int*)
 * @param h (int*)
 * @return (u32*)
 */
static u32* shot(int* w, int* h) {
    static int n;
    Surface* s = surface_new(800, 600);
    page_update_rendering(P);
    page_paint(P, s);
    const char* dir = getenv("SHOTS");
    if (dir) {
        Buf b = {0}, name = {0};
        png_encode(s, &b);
        buf_printf(&name, "%s/%02d.png", dir, n++);
        buf_putc(&name, 0);
        file_write(name.p, buf_str(&b));
        buf_free(&b);
        buf_free(&name);
    }
    u32* px = xmalloc(800 * 600 * 4);
    for (int y = 0; y < 600; y++)
        memcpy(px + y * 800, s->px + (size_t)y * (size_t)s->stride, 800 * 4);
    surface_free(s);
    if (w)
        *w = 800;
    if (h)
        *h = 600;
    return px;
}

/**
 * Count the pixels that differ between two screenshots inside r.
 * @param a (const u32*)
 * @param b (const u32*)
 * @param r (Rect)
 * @return (int)
 */
static int changed(const u32* a, const u32* b, Rect r) {
    int n = 0;
    for (int y = MAX(0, (int)r.y); y < MIN(600, (int)(r.y + r.h)); y++)
        for (int x = MAX(0, (int)r.x); x < MIN(800, (int)(r.x + r.w)); x++)
            n += a[y * 800 + x] != b[y * 800 + x];
    return n;
}

/**
 * Check selecting by drag, double and triple click, and the text that is copied.
 * @return (void)
 */
static void t_select_text(void) {
    load("<p id=a style='margin:10px'>alpha beta gamma</p><p id=b style='margin:10px'>second "
         "<b>bold</b> text</p><p id=n style='user-select:none'>not me</p><p "
         "id=c>last</p><table><tr><td>r1</td><td>r2</td></tr></table>");
    Rect a = rect("a"), b = rect("b");
    at(a.x + 1, a.y + 10);
    u32* before = shot(NULL, NULL);
    press(0, 1);
    at(b.x + 65, b.y + 10);
    lift(0, 1);
    settle();
    u32* after = shot(NULL, NULL);
    CHECK(changed(before, after, a) > 500);
    free(before);
    free(after);
    cmd("copy");
    CHECK_STR(buf_str(&H.clip), S("alpha beta gamma\n\nsecond b"));
    at(a.x + 50, a.y + 10);
    click_n(2);
    JS("getSelection().toString()", "beta");
    click_n(3);
    JS("getSelection().toString()", "alpha beta gamma");
    M.shift = true;
    at(b.x + 2, b.y + 10);
    click_n(1);
    M.shift = false;
    JS("getSelection().toString().includes('gamma')", "true");
    at(a.x + 2, a.y + 10);
    click_n(1);
    JS("getSelection().isCollapsed", "true");
    cmd("selectAll");
    cmd("copy");
    CHECK(str_find(buf_str(&H.clip), S("not me")) < 0);
    CHECK(str_find(buf_str(&H.clip), S("r1\tr2")) > 0);
    at(400, 400);
    click_n(1);
    at(b.x + 60, b.y + 10);
    press(0, 1);
    at(a.x + 45, a.y + 10);
    lift(0, 1);
    settle();
    JS("getSelection().toString().slice(0, 9)", "beta gamm");
    type("x");
    JS("$('b').textContent", "second bold text");
    js("getSelection().removeAllRanges(); document.addEventListener('selectstart', e => "
       "e.preventDefault())");
    at(400, 400);
    click_n(1);
    at(a.x + 50, a.y + 10);
    click_n(2);
    JS("getSelection().isCollapsed", "true");
}

/**
 * Check find in page: order, wrap-around, frames, case, scrolling and highlights.
 * @return (void)
 */
static void t_find(void) {
    load("<p>one needle, two Need<b>le</b>s</p><div style='height:3000px'></div><p id=far>third "
         "needle</p><p style='display:none'>needle</p><iframe srcdoc='a needle in a "
         "frame'></iframe>");
    page_run(P, 500);
    int i = 0;
    CHECK(page_find(P, S("needle"), true, false, &i) == 4 && i == 1);
    u32* a = shot(NULL, NULL);
    CHECK(page_find(P, S("needle"), true, false, &i) == 4 && i == 2);
    CHECK(page_find(P, S("needle"), true, false, &i) == 4 && i == 3);
    CHECK(top_of_scroll(NULL) > 1000);
    CHECK(page_find(P, S("needle"), true, false, &i) == 4 && i == 4);
    CHECK(page_find(P, S("needle"), true, false, &i) == 4 && i == 1);
    CHECK(top_of_scroll(NULL) < 100);
    CHECK(page_find(P, S("needle"), false, false, &i) == 4 && i == 4);
    CHECK(page_find(P, S("Needle"), true, true, &i) == 1 && i == 1);
    CHECK(page_find(P, S("nothing"), true, false, &i) == 0 && i == 0);
    page_scroll_to(P, 0, 0, false);
    page_find_clear(P);
    u32* b = shot(NULL, NULL);
    CHECK(changed(a, b, (Rect){0, 0, 800, 60}) > 300);
    free(a);
    free(b);
    js("document.body.innerHTML = 'needle'");
    CHECK(page_find(P, S("needle"), true, false, &i) == 1);
}

/**
 * Paint the marks of a search after a script has moved the text that was found to a frame and has
 * taken the frame away.
 * @return (void)
 */
static void t_find_moved(void) {
    load("<p id=a>one needle<p>two needle<iframe id=f srcdoc='<p>frame'></iframe>");
    page_run(P, 300);
    int i = 0;
    CHECK(page_find(P, S("needle"), true, false, &i) == 2 && i == 1);
    js("$('f').contentDocument.body.append($('a')); $('f').remove()");
    js_gc(browser_runtime(B));
    page_run(P, 50);
    js_gc(browser_runtime(B));
    free(shot(NULL, NULL));
    CHECK(page_find(P, S("needle"), true, false, &i) == 1 && i == 1);
}

/**
 * Press Tab after a listener has moved the text that was clicked to a frame, which goes then.
 * @return (void)
 */
static void t_click_moved(void) {
    load("<input id=i><p id=a>text</p><p><input id=j><iframe id=f srcdoc='<p>frame'></iframe>");
    click("i");
    js("$('i').addEventListener('blur', () => $('f').contentDocument.body.append($('a')))");
    click("a");
    JS("$('a')", "null");
    js("$('f').remove()");
    js_gc(browser_runtime(B));
    page_run(P, 50);
    tab(false);
    JS("document.activeElement.id", "j");
}

/**
 * Select text that a listener moves to a frame as the selection starts; then the frame goes.
 * @return (void)
 */
static void t_select_moved(void) {
    for (int all = 0; all < 2; all++) {
        load("<div id=a>text</div><p>more<iframe id=f srcdoc='<p>frame'></iframe>");
        js("addEventListener('selectstart', () => $('f').contentDocument.body.append("
           "document.querySelector('body > div') || document.body))");
        if (all) {
            js("$('a').remove()");
            cmd("selectAll");
        } else
            click("a");
        js("$('f') && $('f').remove()");
        js_gc(browser_runtime(B));
        page_run(P, 50);
        free(shot(NULL, NULL));
        cmd("moveRight");
        JS("getSelection().toString()", "");
    }
}

/**
 * Check a select's popup by mouse, keys and type-ahead, and list boxes.
 * @return (void)
 */
static void t_dropdown(void) {
    load("<select id=s><option>One<option value=2>Two<option disabled>Three<optgroup "
         "label=G><option>Four</optgroup><option>Five</select><select id=l multiple "
         "size=4><option>a<option>b<option>c<option>d<option>e<option>f</select><input id=x>"
         "<script>on(document, 'input change')</script>");
    u32* a = shot(NULL, NULL);
    click("s");
    settle();
    u32* b = shot(NULL, NULL);
    Rect r = rect("s");
    CHECK(changed(a, b, (Rect){r.x, r.y + r.h, r.w, 80}) > 500);
    free(a);
    free(b);
    cmd("moveDown");
    cmd("moveDown");
    VAL("s", "One");
    enter();
    VAL("s", "Four");
    LOGGED("input@s change@s");
    click("s");
    key("Escape", "Escape", 27, NULL, "cancelOperation");
    VAL("s", "Four");
    LOGGED("");
    type("f");
    VAL("s", "Five");
    LOGGED("input@s change@s");
    click("s");
    settle();
    for (f32 y = r.y + r.h + 4; y < 590; y += 4) {
        at(r.x + 10, y);
    }
    at(r.x + 10, r.y + r.h + 20);
    click_n(1);
    JS("L.length", "2");
    js("L.length = 0");
    CHECK(!str_eq(val("s"), S("Five")));
    click("s");
    at(700, 500);
    click_n(1);
    LOGGED("");
    js("$('s').addEventListener('mousedown', e => e.preventDefault())");
    a = shot(NULL, NULL);
    click("s");
    b = shot(NULL, NULL);
    CHECK(changed(a, b, (Rect){r.x, r.y + r.h + 10, r.w, 80}) == 0);
    free(a);
    free(b);
    Rect l  = rect("l");
    f32 row = (l.h - 2) / 4;
    at(l.x + 8, l.y + row / 2);
    click_n(1);
    CHECK(select_index(el("l")) == 0);
    LOGGED("input@l change@l");
    M.shift = true;
    at(l.x + 8, l.y + row * 2.5f);
    click_n(1);
    M.shift = false;
    VAL("l", "a");
    int n = 0;
    for (Element* o = select_next(el("l"), NULL); o; o = select_next(el("l"), o))
        n += option_selected(o);
    CHECK(n == 3);
    M.meta = true;
    at(l.x + 8, l.y + row * 1.5f);
    click_n(1);
    M.meta = false;
    n      = 0;
    for (Element* o = select_next(el("l"), NULL); o; o = select_next(el("l"), o))
        n += option_selected(o);
    CHECK(n == 2);
    cmd("moveToEndOfDocument");
    n = select_index(el("l"));
    cmd("moveDown");
    cmd("moveDown");
    cmd("moveDown");
    cmd("moveDown");
    cmd("moveDown");
    CHECK(select_index(el("l")) == 5);
    settle();
    CHECK(top_of_scroll("l") > 10);
}

/**
 * Check a select popup larger than its frame, in a zoomed page.
 * @return (void)
 */
static void t_dropdown_in_frame(void) {
    load("<iframe style='margin:20px;border:0;width:200px;height:40px' srcdoc='<body "
         "style=\"margin:0\"><select id=s><option>One<option>Two<option>Three</select>'></iframe>");
    page_run(P, 500);
    page_set_zoom(P, 1.5f);
    settle();
    Page* k    = page_frame(P, 0);
    Element* s = doc_by_id(page_document(k), ATOM("s"));
    u32* a     = shot(NULL, NULL);
    at(1.5f * 40, 1.5f * 28);
    click_n(1);
    settle();
    u32* b = shot(NULL, NULL);
    CHECK(changed(a, b, (Rect){30, 100, 100, 60}) > 300);
    free(a);
    free(b);
    at(1.5f * 50, 1.5f * (20 + 18 + 6 + 30));
    click_n(1);
    CHECK(select_index(s) == 1);
}

/**
 * Check a slider whose knob and track the page draws: where it is, dragging it, :active, moving it.
 * @return (void)
 */
static void t_styled_slider(void) {
    load("<style>input{appearance:none;width:220px;height:10px;margin:0;display:block}"
         "#r::-webkit-slider-runnable-track{padding:0 10px;height:10px}"
         "#r::-webkit-slider-thumb{appearance:none;width:40px;height:20px;background:red}"
         "#r::-webkit-slider-thumb:active{width:60px}</style>"
         "<input type=range id=r min=0 max=10 value=5><script>on(document, 'input "
         "change')</script>");
    const Element* e = doc_by_id(page_document(P), ATOM("r"));
#define KNOB() (((Element*)(uintptr_t)e)->n.box ? ((Box*)e->n.box)->first->first : NULL)
    CHECK(KNOB() && KNOB()->x == 90 && KNOB()->w == 40);
    at(110, 5);
    press(0, 1);
    page_update_rendering(P);
    CHECK(KNOB()->w == 60);
    at(110 + 70, 5);
    VAL("r", "10");
    lift(0, 1);
    LOGGED("input@r change@r");
    page_update_rendering(P);
    CHECK(KNOB()->w == 40 && KNOB()->x == 170);
    js("$('r').value = 0");
    page_update_rendering(P);
    CHECK(KNOB()->x == 10);
    js("$('r').setAttribute('max', 20); $('r').value = 10");
    page_update_rendering(P);
    CHECK(KNOB()->x == 90);
    js("const more = document.createElement('style'); more.textContent = "
       "'#r::-webkit-slider-thumb{display:none}'; document.head.append(more)");
    page_update_rendering(P);
    CHECK(!KNOB());
    at(110, 5);
    press(0, 1);
    at(60, 5);
    lift(0, 1);
    VAL("r", "5");
    js("more.textContent = '#r::-webkit-slider-runnable-track{display:none}'");
    page_update_rendering(P);
    at(60, 5);
    press(0, 1);
    lift(0, 1);
#undef KNOB
}

/**
 * Check range, datalist, color, radio and number inputs by mouse and keys.
 * @return (void)
 */
static void t_values(void) {
    load("<input type=range id=r min=0 max=10 step=1 value=5 style='width:216px;margin:0'><input "
         "id=d list=dl><datalist id=dl><option>apple<option>apricot<option>banana</datalist><input "
         "type=color id=c value='#ff0000'><input type=radio name=q id=q1 checked><input type=radio "
         "name=q id=q2><input type=number id=n value=1 style='width:80px'>"
         "<script>on(document, 'input change')</script>");
    Rect r = rect("r");
    at(r.x + r.w / 2, r.y + r.h / 2);
    press(0, 1);
    at(r.x + r.w / 2 + 41, r.y + r.h / 2);
    VAL("r", "7");
    lift(0, 1);
    LOGGED("input@r change@r");
    at(r.x + 8, r.y + r.h / 2);
    click_n(1);
    VAL("r", "0");
    js("L.length = 0");
    cmd("moveRight");
    VAL("r", "1");
    cmd("moveToEndOfDocument");
    VAL("r", "10");
    LOGGED("input@r change@r input@r change@r");
    click("d");
    type("ap");
    js("L.length = 0");
    cmd("moveDown");
    cmd("moveDown");
    enter();
    VAL("d", "apricot");
    LOGGED("input@d change@d");
    click("c");
    settle();
    u32* a = shot(NULL, NULL);
    free(a);
    Rect c = rect("c");
    at(c.x + 20, c.y + c.h + 20);
    click_n(1);
    CHECK(!str_eq(val("c"), S("#ff0000")));
    enter();
    click("q1");
    js("L.length = 0");
    cmd("moveRight");
    CHECK(control_checked(el("q2")) && !control_checked(el("q1")));
    CHECK_STR(focused(), S("q2"));
    JS("L.join(' ')", "input@q2 change@q2");
    Rect n = rect("n");
    over("n");
    at(n.x + n.w - 9, n.y + 6);
    press(0, 1);
    VAL("n", "2");
    for (f64 t = now_ms() + 700; now_ms() < t;) {
        page_step(P, 5);
        os_sleep(5);
    }
    lift(0, 1);
    CHECK(strtol(val("n").p, NULL, 10) > 3);
}

/**
 * A stand-in for src/web's DataTransfer: {type: data}.
 * @param p (Page*)
 * @param it (const DataItem*)
 * @param n (int)
 * @param writable (bool)
 * @return (JSValue)
 */
static JSValue x_new(Page* p, const DataItem* it, int n, bool writable) {
    UNUSED(writable);
    JSContext* cx = web_context(page_web(p));
    JSValue o     = js_object(cx);
    for (int i = 0; i < n; i++)
        js_set(cx, o, it[i].type, js_string(cx, it[i].file ? it[i].file->name : it[i].data));
    return o;
}

/**
 * Read item i of a fake DataTransfer (control_hooks.transfer_get).
 * @param t (JSValue)
 * @param i (int)
 * @param out (DataItem*)
 * @return (bool)
 */
static bool x_get(JSValue t, int i, DataItem* out) {
    static char s[64];
    if (i)
        return false;
    Arena a = {0};
    snprintf(s, sizeof s, STR_FMT,
             STR_ARG(js_to_str(web_context(page_web(P)),
                               js_get(web_context(page_web(P)), t, S("text/plain")), &a)));
    arena_free(&a);
    *out = (DataItem){S("text/plain"), str_c(s), NULL};
    return true;
}

/**
 * Check which links the browser can open at the edge of a page where they are dragged to: a picture
 * in a link stands for it; own pages, files and scripts are not for a page of the web to open.
 * @return (void)
 */
static void t_drag_link(void) {
    static const struct {
        const char *href, *opens;
    } links[] = {{"https://other.example/", "https://other.example/"},
                 {"javascript:alert(1)", ""},
                 {"file:///etc/passwd", ""},
                 {"about:settings", ""},
                 {"", ""}};

    for (size_t i = 0; i < 2 * ARRAY_LEN(links); i++) {
        char html[400];
        snprintf(html, sizeof html,
                 "<a href='%s'>%s</a>"
                 "<div style='height:200px'></div>",
                 links[i / 2].href,
                 i % 2 ? "<img id=a style='display:block;width:90px;height:40px'>"
                       : "<b id=a style='display:block;width:90px;height:40px'>link</b>");
        load(html);
        over("a");
        press(0, 1);
        at(60, 45);
        at(300, 150);
        Buf u = {0}, text = {0};
        bool is = page_dragged_link(P, &u);
        if (*links[i / 2].href)
            CHECK_STR(buf_str(&u), str_c(links[i / 2].opens));
        CHECK(is == (u.n > 0));
        if (u.n)
            CHECK(page_dragged_text(P, &text) && text.n);
        buf_free(&text);
        page_drag_stop(P);
        CHECK(!page_dragged_link(P, &u));
        CHECK(!page_dragged_text(P, &u));
        lift(0, 1);
        buf_free(&u);
    }
}

/**
 * Check drag and drop inside a page, a drop on nothing, and text dropped from outside.
 * @return (void)
 */
static void t_dnd(void) {
    if (!control_hooks.transfer_new) {
        control_hooks.transfer_new = x_new;
        control_hooks.transfer_get = x_get;
    }
    load("<div id=a draggable=true style='width:100px;height:50px'>drag</div><div id=b "
         "style='width:100px;height:50px'></div><textarea id=t></textarea>"
         "<script>on(document, 'dragstart dragenter dragleave drop dragend'); "
         "$('b').addEventListener('dragover', e => e.preventDefault()); "
         "$('b').addEventListener('drop', e => e.preventDefault())</script>");
    over("a");
    press(0, 1);
    at(60, 30);
    at(60, 40);
    at(60, 70);
    at(62, 75);
    lift(0, 1);
    JS("L.filter(x => !/enter|leave/.test(x)).join(' ')", "dragstart@a drop@b dragend@a");
    js("L.length = 0");
    over("a");
    press(0, 1);
    at(60, 45);
    at(700, 500);
    lift(0, 1);
    JS("L.filter(x => !/enter|leave/.test(x)).join(' ')", "dragstart@a dragend@a");
    Rect t      = rect("t");
    MouseInfo m = {.x = t.x + 10, .y = t.y + 10};
    page_drag(P, &m, 0, NULL, 0, S("dropped"));
    page_drag(P, &m, 2, NULL, 0, S("dropped"));
    VAL("t", "dropped");
}

/**
 * Paint controls of each kind and style; the picture is for looking at.
 * @return (void)
 */
static void t_looks(void) {
    load("<style>input, select, textarea, button { margin: 6px }</style><input "
         "type=checkbox><input type=checkbox checked><input type=checkbox disabled checked><input "
         "type=radio><input type=radio checked><input type=range><progress "
         "value=.4></progress><progress></progress><meter value=.9></meter><meter value=.2 low=.4 "
         "optimum=1></meter><br>"
         "<input placeholder=placeholder><input value=text><input type=password "
         "value=secret><input type=search value=find><input type=number value=12 id=n><input "
         "type=color value='#336699'><br><button>Button</button><input type=submit><input "
         "type=reset disabled><input type=file><select><option>Drop-down</select><select multiple "
         "size=3><option selected>x<option>y<option>z</select><textarea "
         "rows=3>text\narea</textarea><br>"
         "<input type=date><input type=date value=2024-02-03><input type=time value=12:30><input "
         "style='border:2px solid green;border-radius:9px;padding:6px' value=styled><button "
         "style='background:gold;border:0'>gold</button><select style='border:1px solid "
         "red;background:#eee'><option>styled</select><fieldset "
         "style='color-scheme:dark;background:#222;color:#fff'><input type=checkbox><input "
         "type=checkbox checked><input "
         "value=dark><button>dark</button><select><option>dark</select><input "
         "type=range></fieldset>");
    page_set_focus(P, el("n"), true);
    over("n");
    settle();
    free(shot(NULL, NULL));
}

/**
 * Check that Tab leaves the page after its last stop and before its first, that a page can keep the
 * key, and that it comes in at the right end.
 * @return (void)
 */
static void t_tab_ends(void) {
    load("<p>text<a id=a href=x>a</a><iframe srcdoc='<input>' width=90 height=30></iframe><input "
         "id=b><script>on(document, 'blur', null); $('b').onblur = () => log('blur')</script>");
    settle();
    CHECK(!page_tab_out(P, true));
    page_tab_in(P, true);
    CHECK_STR(focused(), S("a"));
    CHECK(!page_tab_out(P, true));
    page_tab_in(P, false);
    CHECK_STR(focused(), S("a"));
    tab(false);
    CHECK(!page_tab_out(P, true) && !page_tab_out(P, false));
    tab(false);
    CHECK_STR(focused(), S("b"));
    CHECK(!page_tab_out(P, false) && page_tab_out(P, true));
    CHECK_STR(js("document.activeElement.nodeName + L.length"), S("BODY1"));
    page_tab_in(P, false);
    CHECK_STR(focused(), S("b"));
    js("onkeydown = e => e.preventDefault()");
    tab(false);
    CHECK(!page_tab_out(P, true));
    js("onkeydown = null");
    tab(true);
    tab(true);
    CHECK_STR(focused(), S("a"));
    CHECK(page_tab_out(P, false));
    load("<p>nothing to stop at");
    CHECK(page_tab_out(P, true) && page_tab_out(P, false));
}

/**
 * Check that open and new pages, and their frames, see what the user has asked the system for.
 * @return (void)
 */
static void t_comfort(void) {
    static const char* const page =
        "<iframe id=f srcdoc=x></iframe><script>var M = q => matchMedia('(prefers-' + q + ')'); "
        "var both = w => [M('reduced-motion').matches, M('contrast: more').matches, "
        "$('f').contentWindow.matchMedia('(prefers-reduced-motion: reduce)').matches].join(); var "
        "m = M('reduced-motion'); m.onchange = () => log('change')</script>";
    load(page);
    CHECK_STR(js("both()"), S("false,false,false"));
    browser_set_comfort(B, true, true);
    page_update_rendering(P);
    settle();
    CHECK_STR(js("both()"), S("true,true,true"));
    CHECK_STR(js("L.join()"), S("change"));
    load(page);
    CHECK_STR(js("both()"), S("true,true,true"));
    browser_set_comfort(B, false, false);
    CHECK_STR(js("both()"), S("false,false,false"));
    browser_set_comfort(NULL, true, true);
}

static Sheet* mine;

/**
 * PageHost.user_sheets with one sheet.
 * @param ud (void*)
 * @param url (Str)
 * @param main (bool)
 * @param out (Sheet**)
 * @param max (int)
 * @return (int)
 */
static int h_mine(void* ud, Str url, bool main, Sheet** out, int max) {
    out[0] = mine;
    return max > 0;
}

/**
 * Check that the sheets of the user apply to a page that has none of its own.
 * @return (void)
 */
static void t_no_sheet(void) {
    mine    = sheet_parse(S(".ad { display: none }"), S(""), ORIGIN_AUTHOR);
    Page* p = page_new(B, &(PageHost){.user_sheets = h_mine}, 800, 600, 1);
    page_load_html(p, S("<p id=a class=ad>x<p id=b>y"), S("http://example.test/"));
    page_run(p, 500);
    page_update_rendering(p);
    CHECK(!box_of(&doc_by_id(page_document(p), ATOM("a"))->n));
    CHECK(box_of(&doc_by_id(page_document(p), ATOM("b"))->n));
    page_free(p);
    sheet_unref(mine);
}

/**
 * Tell where a finger may scroll at the middle of an element.
 * @param id (const char*)
 * @return (int)
 */
static int pans(const char* id) {
    const Rect r = rect(id);
    return page_pans(P, r.x + r.w / 2, r.y + r.h / 2);
}

/**
 * Check what a finger is for: `touch-action` of an element and all it is in, and sliders.
 * @return (void)
 */
static void t_fingers(void) {
    load("<p id=a>text</p><input id=r type=range><div style='touch-action:pan-y'><b id=y>y</b>"
         "<b id=n style='touch-action:pan-x'>n</b></div><div id=o style='touch-action:none'>o</div>"
         "<div id=m style='touch-action:manipulation'>m</div>"
         "<div id=z style='touch-action:pinch-zoom'>z</div>"
         "<div style='touch-action:none'><div id=s style='overflow:auto;height:20px'>"
         "<p style='height:90px'>s</div></div>");
    CHECK(pans("z") == 0);
    CHECK(pans("s") == 3);
    CHECK(pans("a") == 3 && pans("m") == 3);
    CHECK(pans("r") == 2 && pans("y") == 2);
    CHECK(pans("n") == 0 && pans("o") == 0);
    CHECK(page_pans(P, -5, 1e9f) == 3 && page_pans(P, NAN, NAN) == 3);
    CHECK(page_pans(NULL, 0, 0) == 3);
    load("<select id=s><option>One<option>Two</select>");
    CHECK(!page_drop_popup(P));
    click("s");
    CHECK(page_drop_popup(P) && !page_drop_popup(P));
}

/**
 * Test selection, find, popups, value pickers and drag and drop.
 * @return (int)
 */
int main(void) {
    setup();
    t_select_text();
    t_find();
    t_find_moved();
    t_click_moved();
    t_select_moved();
    t_dropdown();
    t_dropdown_in_frame();
    t_styled_slider();
    t_values();
    t_dnd();
    t_drag_link();
    t_looks();
    t_tab_ends();
    t_comfort();
    t_no_sheet();
    t_fingers();
    teardown();
    TEST_DONE();
}
