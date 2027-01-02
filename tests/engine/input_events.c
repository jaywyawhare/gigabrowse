#include "../scratch.h"
#include "input_page.h"
#define ALL                                                                                        \
    "'pointerover pointerenter pointerdown pointermove pointerup pointerout pointerleave "         \
    "mouseover mouseenter mousedown mousemove mouseup mouseout mouseleave click dblclick "         \
    "auxclick contextmenu focus blur focusin focusout'"

/**
 * Check the order and targets of pointer, mouse and click events.
 * @return (void)
 */
static void t_mouse(void) {
    load("<div id=a style='width:100px;height:50px'><div id=b "
         "style='width:50px;height:50px'></div></div><div id=c "
         "style='width:100px;height:50px'></div>"
         "<script>for (const i of ['a', 'b', 'c']) for (const t of " ALL
         ".split(' ')) $(i).addEventListener(t, e => { if (e.currentTarget == e.target) log(t + "
         "'@' + i + (e.relatedTarget ? '<' + (e.relatedTarget.id || e.relatedTarget.nodeName) : "
         "'')) })</script>");
    at(25, 25);
    LOGGED("pointerover@b pointerenter@a pointerenter@b mouseover@b mouseenter@a mouseenter@b "
           "pointermove@b mousemove@b");
    at(30, 25);
    LOGGED("pointermove@b mousemove@b");
    at(75, 25);
    LOGGED("pointerout@b<a pointerleave@b<a pointerover@a<b mouseout@b<a mouseleave@b<a "
           "mouseover@a<b pointermove@a mousemove@a");
    press(0, 1);
    lift(0, 1);
    LOGGED("pointerdown@a mousedown@a pointerup@a mouseup@a click@a");
    press(0, 2);
    lift(0, 2);
    LOGGED("pointerdown@a mousedown@a pointerup@a mouseup@a click@a dblclick@a");
    press(1, 1);
    lift(1, 1);
    LOGGED("pointerdown@a mousedown@a pointerup@a mouseup@a auxclick@a");
    press(2, 1);
    lift(2, 1);
    LOGGED("pointerdown@a mousedown@a contextmenu@a pointerup@a mouseup@a auxclick@a");
    CHECK(H.menus == 1);
    press(0, 1);
    press(2, 1);
    lift(2, 1);
    lift(0, 1);
    js("L = L.filter(x => /pointer/.test(x))");
    LOGGED("pointerdown@a pointermove@a pointermove@a pointerup@a");
    at(25, 25);
    js("L.length = 0");
    press(0, 1);
    at(75, 25);
    js("L.length = 0");
    lift(0, 1);
    LOGGED("pointerup@a mouseup@a click@a");
    at(25, 75);
    LOGGED("pointerout@a<c pointerleave@a<c pointerover@c<a pointerenter@c<a mouseout@a<c "
           "mouseleave@a<c mouseover@c<a mouseenter@c<a pointermove@c mousemove@c");
    page_mouse_leave(P);
    LOGGED("pointerout@c pointerleave@c mouseout@c mouseleave@c");
    js("on($('c'), 'mousedown mouseup click dblclick auxclick', e => log(e.type, e.detail, "
       "e.button, e.buttons, e.clientX, e.offsetY, e.isTrusted))");
    at(20, 80);
    js("L.length = 0");
    click_n(2);
    js("L = L.filter(x => !/pointer/.test(x))");
    LOGGED("mousedown@c mousedown 1 0 1 20 30 true mouseup@c mouseup 1 0 0 20 30 true click@c "
           "click 1 0 0 20 30 true mousedown@c mousedown 2 0 1 20 30 true mouseup@c mouseup 2 0 0 "
           "20 30 true click@c click 2 0 0 20 30 true dblclick@c dblclick 2 0 0 20 30 true");
}

/**
 * Check :hover and :active, and hover of what moves under a resting mouse.
 * @return (void)
 */
static void t_moving_layout(void) {
    load("<style>#a:hover { color: rgb(1, 2, 3) } #a:active { color: rgb(4, 5, 6) } #x:hover { "
         "color: red }</style><div id=a>hello</div><div id=b>b</div>"
         "<script>on(document, 'mouseover')</script>");
    over("a");
    CHECK(color("a") == 0x010203);
    JS("$('a').matches(':hover')", "true");
    press(0, 1);
    CHECK(color("a") == 0x040506);
    lift(0, 1);
    JS("$('a').matches(':active')", "false");
    LOGGED("mouseover@a");
    js("$('a').remove()");
    settle();
    LOGGED("mouseover@b");
    JS("$('b').matches(':hover')", "true");
}

/**
 * Check what cancelling mousedown, click, pointerdown, contextmenu and wheel stops.
 * @return (void)
 */
static void t_prevent(void) {
    load("<input id=i value=abc><a id=l href='#x'>link</a><div "
         "style='height:2000px'></div><script>on(document, 'focusin')</script>");
    js("on($('i'), 'mousedown', e => e.preventDefault())");
    click("i");
    CHECK_STR(focused(), S("-"));
    LOGGED("");
    js("on($('l'), 'click', e => e.preventDefault())");
    click("l");
    settle();
    js("L.length = 0");
    JS("location.hash", "");
    js("window.pd = e => e.preventDefault(); $('l').addEventListener('pointerdown', pd); "
       "on($('l'), 'mousedown mouseup click')");
    click("l");
    LOGGED("click@l");
    js("$('l').addEventListener('contextmenu', pd)");
    press(2, 1);
    lift(2, 1);
    CHECK(H.menus == 0);
    js("addEventListener('wheel', pd, {passive: false})");
    wheel(0, 100);
    settle();
    CHECK(top_of_scroll(NULL) == 0);
    js("removeEventListener('wheel', pd)");
    wheel(0, 100);
    settle();
    CHECK(top_of_scroll(NULL) == 100);
    js("document.body.onmousewheel = e => log(e.type, e.wheelDelta < 0, e.cancelable);"
       "addEventListener('mousewheel', pd, {passive: true})");
    wheel(0, 100);
    settle();
    LOGGED("mousewheel true false");
    CHECK(top_of_scroll(NULL) == 200);
    js("$('l').addEventListener('mousewheel', pd)");
    over("l");
    wheel(0, 100);
    settle();
    CHECK(top_of_scroll(NULL) == 200);
}

/**
 * Check pointer capture: its events, the retargeting, and its release.
 * @return (void)
 */
static void t_capture(void) {
    load("<div id=a style='width:100px;height:50px'></div><div id=b "
         "style='width:100px;height:50px'></div>"
         "<script>on($('a'), 'pointerdown', e => $('a').setPointerCapture ? "
         "$('a').setPointerCapture(e.pointerId) : 0); on(document, 'pointermove gotpointercapture "
         "lostpointercapture pointerup click')</script>");
    if (!js("!!Element.prototype.setPointerCapture").n ||
        str_eq(js("'' + !!Element.prototype.setPointerCapture"), S("false"))) {
        over("a");
        js("L.length = 0");
        press(0, 1);
        page_set_pointer_capture(P, el("a"));
    } else {
        over("a");
        js("L.length = 0");
        press(0, 1);
    }
    CHECK(page_button_down(P) && page_pointer_capture(P) == el("a"));
    at(20, 70);
    LOGGED("gotpointercapture@a pointermove@a");
    lift(0, 1);
    LOGGED("pointerup@a lostpointercapture@a click@a");
    CHECK(!page_pointer_capture(P) && !page_button_down(P));
}

/**
 * Check which title belongs to what the mouse is on.
 * @return (void)
 */
static void t_titles(void) {
    load("<div title=' Outer\n line '><b id=a>a</b> <b id=b title>b</b> <b id=c title=C>c</b></div>"
         "<p id=n>n</p><svg id=s width=60 height=60><title>Shape</title><rect id=r width=60 "
         "height=30><title>Part</title></rect></svg><iframe id=f title=Frame width=100 height=50 "
         "srcdoc=\"<style>body{margin:0;height:50px}</style><body title=Inner>x\"></iframe>");
    over("a");
    CHECK_STR(buf_str(&H.tip), S("Outer\n line"));
    over("b");
    CHECK_STR(buf_str(&H.tip), S(""));
    over("c");
    CHECK_STR(buf_str(&H.tip), S("C"));
    over("n");
    CHECK_STR(buf_str(&H.tip), S(""));
    const Rect s = rect("s");
    at(s.x + 10, s.y + 10);
    CHECK_STR(buf_str(&H.tip), S("Part"));
    at(s.x + 10, s.y + 50);
    CHECK_STR(buf_str(&H.tip), S("Shape"));
    over("f");
    CHECK_STR(buf_str(&H.tip), S("Inner"));
    page_mouse_leave(P);
    CHECK_STR(buf_str(&H.tip), S(""));
    load("<p id=a>a");
    js("document.getElementById('a').title = 'x'.repeat(5000)");
    over("a");
    CHECK(H.tip.n == TIP_BYTES);
}

/**
 * Check link clicks with modifiers, targets, downloads, fragments and image maps.
 * @return (void)
 */
static void t_links(void) {
    load("<a id=a href=x>a</a> <a id=t href=y target=_blank>t</a> <a id=d href=z "
         "download=name.txt>d</a> <a id=h href='#q'>h</a> <a id=j href='javascript:log(1)'>j</a> "
         "<a id=m href=in><b id=b>b</b></a>"
         "<img id=i usemap='#mm' width=50 height=50 src='data:image/svg+xml,<svg "
         "xmlns=\"http://www.w3.org/2000/svg\" width=\"50\" height=\"50\"/>'><map name=mm><area "
         "id=ar shape=circle coords='25,25,10' href='#area'></map>");
    over("a");
    CHECK_STR(buf_str(&H.status), S("http://example.test/dir/x"));
    CHECK(H.cursor == CUR_POINTER);
    M.meta = true;
    click_n(1);
    M.meta = false;
    press(1, 1);
    lift(1, 1);
    M.shift = true;
    click_n(1);
    M.shift = false;
    CHECK_STR(buf_str(&H.opened), S("http://example.test/dir/x _blank 0;http://example.test/dir/x "
                                    "_blank 0;http://example.test/dir/x _blank 1;"));
    H.opened.n = 0;
    click("t");
    CHECK_STR(buf_str(&H.opened), S(" _blank 1;"));
    H.opened.n = 0;
    click("d");
    CHECK_STR(buf_str(&H.saved), S("http://example.test/dir/z name.txt;"));
    click("h");
    JS("location.hash", "#q");
    click("j");
    settle();
    LOGGED("1");
    over("b");
    M.meta = true;
    click_n(1);
    M.meta = false;
    CHECK_STR(buf_str(&H.opened), S("http://example.test/dir/in _blank 0;"));
    JS("var r = i.getBoundingClientRect(), x = r.x + 25, y = r.y + 25; "
       "[document.elementFromPoint(x, y).id, document.elementsFromPoint(x, y)[0].id].join()",
       "ar,ar");
    JS("ar.shape = 'rect'; ar.coords = '20a9,20,30,30'; "
       "document.elementFromPoint(r.x + 25, r.y + 25).id",
       "ar");
    JS("ar.shape = 'circle'; ar.coords = '25,25,0'; "
       "document.elementFromPoint(r.x + 25, r.y + 25).id",
       "i");
    js("ar.coords = '25,25,10'");
    click("i");
    JS("location.hash", "#area");
    js("location.hash = ''");
    page_set_focus(P, el("h"), true);
    enter();
    JS("location.hash", "#q");
}

/**
 * Check the order of key, input and click events, and what cancelling them stops.
 * @return (void)
 */
static void t_keys(void) {
    load("<input id=i><button id=b>b</button><input type=checkbox id=c><div id=d "
         "tabindex=0>d</div><script>on(document, 'keydown keypress keyup beforeinput input click "
         "change', e => log(e.type + (e.key ? ':' + e.key : '') + (e.inputType ? ':' + e.inputType "
         "+ ':' + e.data : '')))</script>");
    page_set_focus(P, el("i"), false);
    type("a");
    LOGGED("keydown:a keypress:a beforeinput:insertText:a input:insertText:a keyup:a");
    VAL("i", "a");
    key("Backspace", "Backspace", 8, NULL, "deleteBackward");
    LOGGED("keydown:Backspace beforeinput:deleteContentBackward:null "
           "input:deleteContentBackward:null keyup:Backspace");
    js("window.no = e => e.preventDefault(); addEventListener('keydown', no)");
    type("x");
    VAL("i", "");
    LOGGED("keydown:x keyup:x");
    js("removeEventListener('keydown', no); addEventListener('beforeinput', no)");
    type("x");
    VAL("i", "");
    LOGGED("keydown:x keypress:x beforeinput:insertText:x keyup:x");
    js("removeEventListener('beforeinput', no)");
    page_set_focus(P, el("b"), true);
    enter();
    LOGGED("keydown:Enter keypress:Enter click keyup:Enter");
    space();
    LOGGED("keydown:  keypress:  keyup:  click");
    page_set_focus(P, el("c"), true);
    space();
    LOGGED("keydown:  keypress:  keyup:  click input change");
    CHECK(control_checked(el("c")));
    page_set_focus(P, el("d"), true);
    enter();
    LOGGED("keydown:Enter keypress:Enter keyup:Enter");
}

/**
 * Check Tab order, :focus-visible, focus by click, and loss of the focused element.
 * @return (void)
 */
static void t_focus(void) {
    load("<style>:focus-visible { outline: 3px solid red }</style><input id=a><div "
         "id=n>text</div><button id=b>b</button><a id=l href=x>l</a><a id=m>m</a><input id=dis "
         "disabled><div id=e tabindex=-1>e</div><div id=z tabindex=2>z</div><div id=y "
         "tabindex=1>y</div>"
         "<div id=host></div><input type=radio name=r id=r1><input type=radio name=r id=r2 "
         "checked><div inert><input id=in></div><input id=last>"
         "<script>const s = $('host').attachShadow({mode: 'open'}); s.innerHTML = '<input "
         "id=s1><slot></slot><input id=s2>';"
         "on(document, 'focusin focusout'); on(document, 'x')</script>");
    static const char* const order[] = {"y", "z", "a", "b", "l", "s1", "s2", "r2", "last"};
    for (int i = 0; i < (int)ARRAY_LEN(order); i++) {
        tab(false);
        CHECK_STR(focused(), str_c(order[i]));
    }
    JS("document.activeElement.id", "last");
    for (int i = (int)ARRAY_LEN(order) - 2; i >= 0; i--) {
        tab(true);
        CHECK_STR(focused(), str_c(order[i]));
    }
    JS("$('y').matches(':focus-visible')", "true");
    click("b");
    CHECK_STR(focused(), S("b"));
    JS("$('b').matches(':focus-visible') + ' ' + $('b').matches(':focus')", "false true");
    click("a");
    JS("$('a').matches(':focus-visible')", "true");
    click("e");
    CHECK_STR(focused(), S("e"));
    click("n");
    CHECK_STR(focused(), S("-"));
    tab(false);
    CHECK_STR(focused(), S("b"));
    js("L.length = 0; $('a').focus()");
    LOGGED("focusout@b focusin@a");
    js("$('a').remove()");
    settle();
    CHECK_STR(focused(), S("-"));
    JS("document.activeElement.nodeName", "BODY");
    page_set_focus(P, el("last"), true);
    js("$('last').disabled = true; $('last').setAttribute('disabled', '')");
    settle();
    CHECK_STR(focused(), S("-"));
    static const char field[] = "<input id=a><input id=b autofocus>";
    load(field);
    CHECK_STR(focused(), S("b"));
    load_at(field, S("http://example.test/#map=12/51.5"));
    CHECK_STR(focused(), S("b"));
    load_at(field, S("http://example.test/#a"));
    CHECK_STR(focused(), S("a"));
    load("<label id=l>name <input id=a></label><label id=k for=c>check</label><input type=checkbox "
         "id=c>");
    click("l");
    CHECK_STR(focused(), S("a"));
    click("k");
    CHECK(control_checked(el("c")));
}

#define AT(i, o, page)                                                                             \
    CHECK(top_of_scroll("i") == i && top_of_scroll("o") == o && top_of_scroll(NULL) == page)

/**
 * Check scroll chaining within a gesture, overscroll-behavior and scrolling by key.
 * @return (void)
 */
static void t_scroll(void) {
    load("<div id=o style='width:200px;height:100px;overflow:auto'><div id=i "
         "style='width:150px;height:60px;overflow:auto'><div id=t "
         "style='height:200px'></div></div><div style='height:300px'></div></div><div "
         "style='height:3000px'></div>"
         "<script>document.addEventListener('scroll', e => log(e.target.id || 'doc'), "
         "true)</script>");
    over("i");
    wheel(0, 50);
    settle();
    AT(50, 0, 0);
    LOGGED("i");
    wheel(0, 1000);
    settle();
    AT(140, 0, 0);
    os_sleep(600);
    wheel(0, 30);
    settle();
    AT(140, 30, 0);
    el_set(el("i"), A_style,
           S("width:150px;height:60px;overflow:auto;overscroll-behavior:contain"));
    over("i");
    os_sleep(600);
    wheel(0, 30);
    settle();
    AT(140, 30, 0);
    at(400, 300);
    click_n(1);
    cmd("scrollPageDown");
    page_run(P, 1500);
    CHECK(top_of_scroll(NULL) > 400 && top_of_scroll(NULL) <= 600);
    cmd("moveToEndOfDocument");
    page_run(P, 1500);
    CHECK(top_of_scroll(NULL) == 2500);
    cmd("moveToBeginningOfDocument");
    page_run(P, 1500);
    CHECK(top_of_scroll(NULL) == 0);
    cmd("moveDown");
    page_run(P, 1500);
    CHECK(top_of_scroll(NULL) > 0);
    space();
    page_run(P, 1500);
    CHECK(top_of_scroll(NULL) > 400);
    page_scroll_to(P, 0, 0, false);
    settle();
    Rect r = rect("o");
    page_scroll_element(P, el("o"), 0, 0, false);
    settle();
    at(r.x + r.w - 5, r.y + 10);
    press(0, 1);
    at(r.x + r.w - 5, r.y + 40);
    lift(0, 1);
    settle();
    CHECK(top_of_scroll("o") == 0);
    wheel(0, 1);
    settle();
    at(r.x + r.w - 5, r.y + 10);
    press(0, 1);
    at(r.x + r.w - 5, r.y + 40);
    lift(0, 1);
    settle();
    CHECK(top_of_scroll("o") > 50);
}

/**
 * Check details, implicit submission, disabled buttons and file choosers.
 * @return (void)
 */
static void t_details_forms(void) {
    load("<details id=d><summary id=s>sum</summary>body</details><form id=f action=/go><input id=i "
         "name=q><input type=submit id=sub name=b value=1></form><form id=g><input "
         "id=one></form><form id=h><input id=x><input id=y></form><input type=file id=file><button "
         "id=off disabled>off</button>"
         "<script>on(document, 'submit', e => { log('submit@' + e.target.id); e.preventDefault() "
         "}); on(document, 'click')</script>");
    click("s");
    JS("$('d').hasAttribute('open')", "true");
    page_set_focus(P, el("s"), true);
    space();
    JS("$('d').hasAttribute('open')", "false");
    js("L.length = 0");
    click("i");
    js("L.length = 0");
    enter();
    JS("L.includes('click@sub')", "true");
    js("L.length = 0");
    click("off");
    LOGGED("");
    click("file");
    CHECK(H.chooser == el("file"));
    ScratchPath dir, path;
    CHECK(scratch_new(dir, "input_events"));
    snprintf(path, sizeof path, "%s/file", dir);
    CHECK(file_write(path, S("hello")));
    js("on($('file'), 'input change'); L.length = 0");
    page_set_files(P, el("file"), (Str[]){str_c(path)}, 1);
    LOGGED("input@file change@file");
    CHECK(control_of(el("file"))->files.n == 1 && control_of(el("file"))->files.p[0].size == 5);
    CHECK(scratch_free(dir));
}

/**
 * Check that mouse, keys, caret and wheel reach a frame in a zoomed page.
 * @return (void)
 */
static void t_zoom_frames(void) {
    load("<iframe id=f style='margin:10px;border:0;width:300px;height:200px' srcdoc='<body "
         "style=\"margin:0\"><input id=in style=\"margin:20px\"><div "
         "style=\"height:900px\"></div>'></iframe>"
         "<script>on($('f'), 'load')</script>");
    page_run(P, 1000);
    Page* k = page_frame(P, 0);
    CHECK(k != NULL);
    if (!k)
        return;
    page_set_zoom(P, 2);
    settle();
    at(2 * (10 + 30), 2 * (10 + 30));
    click_n(1);
    Element* in = doc_by_id(page_document(k), ATOM("in"));
    CHECK(page_focused(k) == in);
    type("hey");
    CHECK_STR(control_value(in), S("hey"));
    JS("document.activeElement.id", "f");
    Rect c;
    CHECK(page_caret_rect(P, &c) && c.x > 60 && c.x < 240 && c.y > 40 && c.y < 100);
    at(100, 300);
    wheel(0, 40);
    settle();
    f32 x, y;
    page_scroll_pos(k, &x, &y);
    CHECK(y == 20);
}

/**
 * Check that what is outside a modal dialog takes neither focus nor clicks.
 * @return (void)
 */
static void t_modal(void) {
    load("<input id=a><button id=out>out</button><dialog id=d open><input id=x><button "
         "id=y>y</button></dialog><script>on(document, 'mousedown click')</script>");
    el_set_state(el("d"), EL_MODAL, true);
    settle();
    CHECK(!page_is_focusable(P, el("a"), false) && page_is_focusable(P, el("x"), false));
    click("a");
    CHECK_STR(focused(), S("-"));
    JS("L.some(x => /@a/.test(x))", "false");
    js("L.length = 0");
    click("out");
    JS("L.some(x => /@out/.test(x))", "false");
    tab(false);
    CHECK_STR(focused(), S("x"));
    tab(false);
    CHECK_STR(focused(), S("y"));
    tab(false);
    CHECK_STR(focused(), S("x"));
    page_set_focus(P, el("a"), false);
    CHECK_STR(focused(), S("x"));
    el_set_state(el("d"), EL_MODAL, false);
    settle();
    click("a");
    CHECK_STR(focused(), S("a"));
}

/**
 * Check that links for other programs go to the host, once for a click, and the page stays.
 * @return (void)
 */
static void t_outside(void) {
    load("<style>iframe { width: 300px; height: 80px }</style><a id=a href='mailto:a@b.c?subject=x "
         "y'>mail</a> <a id=b target=_blank href='tel:123'>call</a> <a id=c "
         "href='smb://host/x'>share</a> <button id=d onclick=\"location='zoommtg://j/1'; "
         "location='zoommtg://j/2'\">join</button> <a id=e href='x-man-page://ls'>e</a> <a id=f "
         "href='x-apple.systempreferences:a'>f</a> <a id=g href='ssh://h'>g</a><br><iframe id=i "
         "srcdoc=\"<script>location='zoommtg://ad'</script>\"></iframe><iframe id=k "
         "sandbox='allow-scripts allow-popups' srcdoc=\"<script>onclick = () => { "
         "location='vscode://k' }</script>\"></iframe>");
    js("location = 'zoommtg://first'; open('zoommtg://second'); $('d').click()");
    CHECK(!H.outside.n);
    static const char* const ids[] = {"a", "b", "c", "d", "e", "f", "g", "k"};
    for (size_t i = 0; i < ARRAY_LEN(ids); i++)
        click(ids[i]);
    CHECK_STR(buf_str(&H.outside),
              S("http://example.test mailto:a@b.c?subject=x%20y;http://example.test tel:123;"
                "http://example.test zoommtg://j/1;null vscode://k;"));
    CHECK_STR(buf_str(&H.opened), S(""));
    H.outside.n = 0;
    page_navigate(P, S("tel:5"));
    CHECK_STR(buf_str(&H.outside), S(" tel:5;"));
    JS("document.links.length", "6");
}

/**
 * Check TouchEvent lists, preventDefault, and that a page without listeners is left alone.
 * @return (void)
 */
static void t_touch(void) {
    load("<div id=a style='width:120px;height:80px'></div>"
         "<script>on($('a'), 'touchstart touchmove touchend touchcancel', e => {"
         "log(e.type, e.touches.length, e.changedTouches.length, e.changedTouches[0].identifier,"
         "e.changedTouches.item(0).clientX, e.targetTouches.length);"
         "if (e.type == 'touchmove') e.preventDefault(); })</script>");
    TouchInfo t = {.phase = TOUCH_START, .n = 1, .changed = 3, .p[0] = {.id = 3, .x = 20, .y = 20}};
    CHECK(!page_touch(P, &t));
    LOGGED("touchstart 1 1 3 20 1");
    t.phase  = TOUCH_MOVE;
    t.p[0].x = 40;
    CHECK(page_touch(P, &t));
    LOGGED("touchmove 1 1 3 40 1");
    t.phase = TOUCH_END;
    CHECK(!page_touch(P, &t));
    LOGGED("touchend 0 1 3 40 0");
    t.phase = TOUCH_START;
    CHECK(!page_touch(P, &t));
    LOGGED("touchstart 1 1 3 40 1");
    t.n       = 2;
    t.changed = 4;
    t.p[1]    = (TouchPoint){.id = 4, .x = 60, .y = 20};
    CHECK(!page_touch(P, &t));
    LOGGED("touchstart 2 1 4 60 2");
    t.phase = TOUCH_CANCEL;
    CHECK(!page_touch(P, &t));
    LOGGED("touchcancel 0 2 3 40 0");
    JS("typeof Touch + typeof TouchEvent + typeof TouchList", "functionfunctionfunction");
    JS("new Touch({identifier: 7, target: $('a'), clientX: 3, clientY: 4}).identifier", "7");
    JS("new TouchEvent('touchstart', {touches: [new Touch({identifier: 1, target: $('a')})]}) "
       ".touches.length",
       "1");
    JS("new TouchEvent('touchstart', {ctrlKey: true}).getModifierState('Control')", "true");
    load("<iframe id=f style='margin:0;border:0;width:120px;height:80px' srcdoc=\""
         "<body style='margin:0'><div id=a style='width:120px;height:80px'></div>\"></iframe>"
         "<script>on($('f'), 'load')</script>");
    page_run(P, 1000);
    JS("on($('f').contentDocument.getElementById('a'), 'touchstart touchmove', e => {"
       "log(e.type + ' ' + e.touches.length + ' ' + Math.round(e.changedTouches[0].clientX));"
       "if (e.type == 'touchmove') e.preventDefault(); })",
       "undefined");
    t = (TouchInfo){
        .phase = TOUCH_START, .n = 1, .changed = 5, .p[0] = {.id = 5, .x = 20, .y = 20}};
    CHECK(!page_touch(P, &t));
    LOGGED("touchstart 1 20");
    t.phase  = TOUCH_MOVE;
    t.p[0].x = 36;
    CHECK(page_touch(P, &t));
    LOGGED("touchmove 1 36");
    t.phase = TOUCH_END;
    CHECK(!page_touch(P, &t));
    load("<div id=a style='width:120px;height:80px'></div>");
    t = (TouchInfo){
        .phase = TOUCH_START, .n = 1, .changed = 1, .p[0] = {.id = 1, .x = 10, .y = 10}};
    CHECK(!page_touch(P, &t));
    CHECK(!page_touch(NULL, &t));
    load("<p id=t>hello world</p>");
    at(8, 8);
    press(0, 2);
    lift(0, 2);
    Rect a, f;
    CHECK(page_selection_ends(P, &a, &f));
    CHECK(a.h > 0 && f.h > 0);
    DomPoint p;
    CHECK(page_point_at(P, f.x, f.y, &p));
    CHECK(page_select_to(P, 2, f.x + 20, f.y));
    CHECK(page_text_chosen(P));
    CHECK(page_selection_ends(P, &a, &f));
    load("<p id=t>hello world</p>");
    CHECK(!page_selection_ends(P, &a, &f));
}

/**
 * Test mouse, keyboard, focus and scrolling as page scripts see them.
 * @return (int)
 */
int main(void) {
    setup();
    t_mouse();
    t_touch();
    t_moving_layout();
    t_prevent();
    t_capture();
    t_titles();
    t_links();
    t_keys();
    t_focus();
    t_scroll();
    t_details_forms();
    t_zoom_frames();
    t_modal();
    t_outside();
    teardown();
    TEST_DONE();
}
