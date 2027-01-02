#include <signal.h>
#include <stdlib.h>
#include "../../src/shell/shell.h"
#include "kit/kit.h"

#define OBEYS                                                                                      \
    "<script>onmessage = async e => { let r; try { r = await eval(e.data) } catch (x) { r = "      \
    "x.name } e.source.postMessage('' + r, '*') }</script>"

/**
 * Start the browser with frames in processes of their own.
 * @return (void)
 */
static void apart(void) {
    setenv("BROWSER_PROCESSES", "1", 1);
    browser_quit();
    browser_start((Start){.env = "BROWSER_FRAMES=1"});
}

/**
 * Tell whether frames of other sites usually live in processes of their own.
 * @return (bool)
 */
static bool frames_usual(void) {
#if defined(__APPLE__) || defined(__linux__) || defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

/**
 * Read the processes of the frames of a tab.
 * @param tab (int)
 * @param out (long*)
 * @param max (int)
 * @return (int) how many there are
 */
static int frames_of(int tab, long* out, int max) {
    const char* s   = strstr(ask("state"), text("\n  tab %d", tab));
    const char* end = s ? strstr(s + 1, "\n  tab ") : NULL;
    s               = s ? strstr(s, " frames=") : NULL;
    int n           = 0;
    if (!s || (end && s > end))
        return 0;
    for (s += 8; n < max; s++) {
        char* next;
        out[n++] = strtol(s, &next, 10);
        s        = next;
        if (*s != ',')
            break;
    }
    return n;
}

/**
 * Wait until the first tab has so many frames in processes.
 * @param out (long*) room for one more
 * @param n (int)
 * @return (void)
 */
static void await_frames(long* out, int n) {
    for (int i = 0; frames_of(0, out, n + 1) != n; i++) {
        CHECK(i < 400);
        rest(50);
    }
}

/**
 * Have a frame of the page run code, and wait until that gives what it should.
 * @param frame (const char*) the expression for its window
 * @param code (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void in_frame(const char* frame, const char* code, const char* want) {
    js(text("window.heard = undefined; onmessage = e => { heard = e.data }; ask = () => "
            "%s.postMessage(`%s`, '*'); clearInterval(window.asks); asks = setInterval(ask, 100); "
            "ask()",
            frame, code));
    expect("heard", want);
    js("clearInterval(asks)");
}

/**
 * Serve a page on every host.
 * @param path (const char*)
 * @param body (const char*)
 * @return (void)
 */
static void page(const char* path, const char* body) { serve(path, "text/html", body); }

/**
 * A frame of another site has a process of its own, one of the same site has not; both work.
 * @return (void)
 */
static void own_process(void) {
    long p[4];
    apart();
    page("/in", "<title>in</title><p>inside" OBEYS);
    page("/top", "<title>top</title><iframe id=f src='~b~/in'></iframe><iframe id=g "
                 "src='/in'></iframe><script>n = 0; f.onload = g.onload = () => n++</script>");
    go("~a~/top");
    CHECK(frames_of(0, p, 4) == 1);
    CHECK(p[0] && process_of(0) && p[0] != process_of(0));
    expect("n", "2");
    in_frame("f.contentWindow", "document.body.innerText.trim() + location.host",
             text("inside%s", text("~b~") + 7));
    in_frame("f.contentWindow", "location.ancestorOrigins[0]", text("~a~"));
    in_frame("f.contentWindow", "document.referrer", text("~a~/"));
    expect("g.contentDocument.title + f.contentDocument", "innull");
    expect("try { f.contentWindow.document } catch (e) { e.name }", "SecurityError");
}

#define FRAMED                                                                                     \
    "<title>top</title><body style=margin:0><iframe id=f src='~b~/in' width=300 height=200 "       \
    "style='border:0;display:block'></iframe>"

/**
 * Go to a page with a frame of another site.
 * @param in (const char*) what is in the frame
 * @param more (const char*) what the page has beside it
 * @return (void)
 */
static void framed(const char* in, const char* more) {
    apart();
    page("/in", text("<title>in</title>%s" OBEYS, in));
    page("/top", text(FRAMED "%s", more));
    go("~a~/top");
    long p[4];
    CHECK(frames_of(0, p, 4) >= 1 && p[0] && p[0] != process_of(0));
    in_frame("f.contentWindow", "document.readyState", "complete");
    picture();
}

/**
 * What a frame shows is on the screen, below what the page puts over it and above what it has
 * behind it, and follows when either scrolls.
 * @return (void)
 */
static void painted(void) {
    framed("<body style='margin:0;height:2000px'><p style='margin:0;height:100px;background:#0a0'>"
           "<p style='margin:0;height:100px;width:150px;background:#00c'>",
           "<div style='position:absolute;left:100px;top:50px;width:20px;height:20px;"
           "background:#f00'></div><style>body{background:#fe0}</style>"
           "<div style=height:3000px>");
    expect_color("#f", .1f, .1f, 0x00aa00);
    expect_color("#f", .36f, .3f, 0xff0000);
    expect_color("#f", .1f, .75f, 0x0000cc);
    expect_color("#f", .9f, .75f, 0xffee00);
    in_frame("f.contentWindow", "scrollTo(0, 100), scrollY", "100");
    expect_color("#f", .1f, .1f, 0x0000cc);
    js("scrollTo(0, 120)");
    expect_color("#f", .1f, .9f, 0xffee00);
    expect_color("#f", .1f, .7f, 0xffee00);
    js("f.style.opacity = .5; scrollTo(0, 0)");
    in_frame("f.contentWindow", "scrollTo(0, 0), document.body.style.background = '#000', 1", "1");
    expect_color("#f", .9f, .75f, 0x807700);
    js("f.style.cssText = 'border:0;display:block;transform:translate(300px,0)'");
    expect_color("#f", .1f, .1f, 0x00aa00);
}

/**
 * Clicks and keys go to the frame that they are for, and the page learns of neither.
 * @return (void)
 */
static void typed(void) {
    framed("<body style=margin:0><input id=i style='width:200px;height:50px;border:0'>"
           "<button id=b style='position:absolute;top:100px;left:0;width:300px;height:100px'>b"
           "</button><script>log = ''; b.onclick = e => log += 'c' + e.clientX + e.isTrusted;"
           "i.onfocus = () => log += 'F'; i.onblur = () => log += 'B'; onblur = () => log += "
           "'w'</script>",
           "<input id=own><script>seen = ''; onkeydown = e => seen += e.key; onclick = () => seen "
           "+= 'click'; onblur = () => seen += 'blur'</script>");
    ask("mouse down 20 100");
    const Rect at = place("#f");
    ask("click %g %g", (double)(at.x + 20), (double)(at.y + 20));
    type("secret");
    in_frame("f.contentWindow", "i.value + document.hasFocus() + document.activeElement.id",
             "secrettruei");
    expect("document.activeElement.id + seen", "fblur");
    click("#own");
    type("mine");
    expect("own.value", "mine");
    in_frame("f.contentWindow", "i.value + log + document.hasFocus()", "secretFBwtrue");
    ask("click %g %g", (double)(at.x + 150), (double)(at.y + 150));
    in_frame("f.contentWindow", "log.slice(3)", "c150true");
}

/**
 * The Tab key goes into a frame, through it and out again, both ways.
 * @return (void)
 */
static void tabs(void) {
    framed("<input id=i1><input id=i2>", "<input id=after><script>f.before(own = "
                                         "document.createElement('input'))</script>");
    click("body > input");
    key("tab");
    in_frame("f.contentWindow", "document.activeElement.id", "i1");
    expect("document.activeElement.id", "f");
    key("tab");
    in_frame("f.contentWindow", "document.activeElement.id", "i2");
    key("tab");
    expect("document.activeElement.id", "after");
    key("backtab");
    in_frame("f.contentWindow", "document.activeElement.id + document.hasFocus()", "i2true");
    key("backtab");
    key("backtab");
    expect("document.activeElement == own", "true");
}

/**
 * The wheel turns the frame, and what is around it once that is at its end.
 * @return (void)
 */
static void wheel(void) {
    framed("<body style=height:300px>", "<div style=height:3000px>");
    const Rect at = place("#f");
    ask("wheel %g %g 0 40", (double)(at.x + 50), (double)(at.y + 50));
    in_frame("f.contentWindow", "scrollY > 0", "true");
    expect("scrollY", "0");
    in_frame("f.contentWindow", "scrollTo(0, 999), 1", "1");
    rest(300);
    for (int i = 0; i < 20; i++)
        ask("wheel %g %g 0 40", (double)(at.x + 50), (double)(at.y + 20));
    expect("scrollY > 0", "true");
}

/**
 * Windows see of each other what the standard lets them, between processes too.
 * @return (void)
 */
static void windows(void) {
    apart();
    page("/in", "<title>in</title><iframe name=deep src='about:blank'></iframe>" OBEYS);
    page("/top", "<title>top</title><iframe id=f name=one src='~b~/in'></iframe><iframe id=g "
                 "name=two src='~s~/in'></iframe><iframe name=three></iframe>");
    go("~a~/top");
    expect("length + '' + f.contentWindow.length + (f.contentWindow === frames[0]) + "
           "f.contentWindow.closed + (f.contentWindow.parent === window) + (f.contentWindow.top "
           "=== window) + Object.keys(f.contentWindow).length",
           "31truefalsetruetrue1");
    in_frame("f.contentWindow",
             "[parent.length, top === parent, parent.frames[1] === parent.two, "
             "parent.two.parent === parent, parent[0] === self, parent.opener, "
             "parent.frames.three.closed].join()",
             "3,true,true,true,true,,false");
    in_frame("f.contentWindow", "parent.document", "SecurityError");
    in_frame("f.contentWindow", "try { parent.two.x = 1 } catch (e) { e.name }", "SecurityError");
    in_frame("f.contentWindow",
             "new Promise(r => { onmessage = e => r([e.data, e.source === parent.two, "
             "e.origin.slice(0, 5)].join()); parent.two.postMessage('1 + 1', '*') })",
             "2,true,https");
    go("~a~/top");
    js("late = 0; onmessage = e => late = e.data; f.contentWindow.postMessage('1', '~a~'); "
       "f.contentWindow.postMessage('2', '~b~')");
    expect("late", "2");
    js("w = frames[0]; f.remove()");
    expect("w.closed + '' + length", "true2");
}

/**
 * Values and ports go from one process to the other and back; what cannot is refused at once.
 * @return (void)
 */
static void messages(void) {
    framed("<script>addEventListener('message', e => { if (e.ports[0]) { p = e.ports[0]; "
           "p.onmessage = m => p.postMessage([m.data, new Date(5)], []) ; "
           "p.postMessage(e.data) } })</script>",
           "");
    js("c = new MessageChannel(); got = []; c.port1.onmessage = e => got.push(e.data); "
       "buf = new Uint8Array([1, 2, 3]).buffer; o = {a: [1, , 'x\\u4e00'], m: new Map([[1, new "
       "Set([2n])]]), r: /x/gi, v: new Uint16Array(4).subarray(1), b: new Blob(['blob']), n: NaN, "
       "e: new RangeError('no'), buf}; o.self = o; f.contentWindow.postMessage(o, '*', [c.port2, "
       "buf])");
    expect("(x = got[0]) && [x.self === x, x.a.length, 1 in x.a, x.a[2].charCodeAt(1), "
           "x.m.get(1).has(2n), x.r.flags, x.v.byteOffset, x.v.length, x.b.size, x.n, x.e.name, "
           "x.buf.byteLength, buf.byteLength].join()",
           "true,3,false,19968,true,gi,2,3,4,NaN,RangeError,3,0");
    js("c.port1.postMessage('again')");
    expect("got[1] && got[1][0] + +got[1][1]", "again5");
    expect("try { f.contentWindow.postMessage(document.body, '*') } catch (e) { e.name }",
           "DataCloneError");
    js("m = new MessageChannel(); m.port1.onmessage = e => { deep = e.data }; "
       "c.port1.postMessage(1, [m.port2])");
    in_frame("f.contentWindow", "1", "1");
}

/**
 * Links in a frame, the page and the way back and forth, across sites and within one document.
 * @return (void)
 */
static void ways(void) {
    framed("<a id=l href='~s~/in2' style='display:block;height:100px'>on</a>", "");
    page("/in2", "<title>in2</title>second" OBEYS);
    page("/own", "<title>own</title>own");
    const Rect at = place("#f");
    ask("click %g %g", (double)(at.x + 10), (double)(at.y + 10));
    in_frame("f.contentWindow", "document.title + location.protocol", "in2https:");
    expect("history.length", "2");
    command(CMD_BACK);
    in_frame("f.contentWindow", "document.title + location.protocol", "inhttp:");
    in_frame("f.contentWindow",
             "history.length > 9 || history.pushState(7, '', '?x'), "
             "location.search",
             "?x");
    see("/top\"");
    command(CMD_BACK);
    in_frame("f.contentWindow", "location.search + history.state", "null");
    command(CMD_FORWARD);
    in_frame("f.contentWindow", "location.search + history.state", "?x7");
    js("f.src = '/own'");
    expect("f.contentDocument && f.contentDocument.title", "own");
    long p[2];
    CHECK(frames_of(0, p, 2) == 0);
    command(CMD_BACK);
    in_frame("f.contentWindow", "document.title + location.search", "in?x");
    CHECK(frames_of(0, p, 2) == 1);
}

/**
 * A frame sends the tab elsewhere after a click, and not without one.
 * @return (void)
 */
static void sends_tab(void) {
    framed("<body onclick='top.location = `~h~/r?body=<title>there</title>`'>", "");
    js("f.contentWindow.postMessage('top.location = `~h~/r?body=<title>bad</title>`', '*')");
    rest(300);
    see("title=\"top\"");
    click("#f");
    see("title=\"there\"");
    command(CMD_BACK);
    see("title=\"top\"");
}

/**
 * A page in a frame around a frame of the first site: that has the process of the page of the tab,
 * and its script reaches that; and a frame in the frame shows.
 * @return (void)
 */
static void in_turn(void) {
    long p[4];
    apart();
    page("/deep", "<body style='margin:0;background:#c0c'><script>top.reached = parent !== top "
                  "&& location.ancestorOrigins.length</script>" OBEYS);
    page("/in", "<body style=margin:0><iframe style='border:0;display:block;margin:20px' "
                "src='~a~/deep'></iframe>");
    page("/top", FRAMED);
    go("~a~/top");
    expect("window.reached", "2");
    CHECK(frames_of(0, p, 4) == 2 && p[0] != p[1] && p[1] == process_of(0));
    expect_color("#f", .5f, .5f, 0xcc00cc);
    expect_color("#f", .02f, .5f, 0xffffff);
}

/**
 * Many frames of few sites have few processes.
 * @return (void)
 */
static void shared(void) {
    long p[40];
    apart();
    page("/ad", "ad" OBEYS);
    page("/top", "<script>for (let i = 0; i < 30; i++) document.write(`<iframe src='${i % 2 ? "
                 "'~b~' : '~s~'}/ad'></iframe>`); n = 0</script>");
    go("~a~/top");
    CHECK(frames_of(0, p, 40) == 30);
    int first  = 0;
    long other = 0;
    for (int i = 0; i < 30; i++) {
        first += p[i] == p[0];
        other = p[i] == p[0] ? other : other ? other : p[i];
        CHECK(p[i] == p[0] || p[i] == other);
        CHECK(p[i] != process_of(0));
    }
    CHECK(first == 15);
    in_frame("frames[29]", "document.body.innerText", "ad");
    js("document.body.textContent = ''");
    expect("length", "0");
    CHECK(!frames_of(0, p, 40));
}

/**
 * A window that a frame opens is in the process of its site, and the two still reach each other.
 * @return (void)
 */
static void opened(void) {
    long p[4];
    page("/two", "<title>two</title>two" OBEYS);
    page("/one", "<title>one</title>one" OBEYS
                 "<script>opener.postMessage('here ' + (opener.closed || opener.length), '*')"
                 "</script>");
    framed("<body onclick=\"w = window.open('~s~/one'); onmessage = async e => { let r; if "
           "(e.source === w) { heard = e.data + e.origin.slice(0, 5); return } try { r = await "
           "eval(e.data) } catch (x) { r = x.name } parent.postMessage('' + r, '*') }\">",
           "");
    click("#f");
    see("title=\"one\"");
    CHECK(process_of(1));
    command(CMD_PREV_TAB);
    see("tab 0*");
    CHECK(frames_of(0, p, 4) == 1);
    CHECK(process_of(1) != p[0]);
    CHECK(process_of(1) != process_of(0));
    in_frame("f.contentWindow", "heard", "here 0https");
    in_frame("f.contentWindow", "w.document", "SecurityError");
    in_frame("f.contentWindow", "w.closed", "false");
    in_frame("f.contentWindow",
             "new Promise(y => { const old = onmessage; onmessage = e => { onmessage = old; "
             "y(e.data + (e.source === w)) }; w.postMessage('1 + 1', '~s~') })",
             "2true");
    in_frame("f.contentWindow",
             "new Promise(y => { const old = onmessage, m = new MessageChannel(); onmessage = e "
             "=> { onmessage = old; y(e.data + '') }; w.postMessage('navigator.userActivation && "
             "opener !== null', '*', [m.port1]) })",
             "true");
    in_frame("f.contentWindow", "w.location = '~h~/two', 1", "1");
    see("title=\"two\"");
    see("tab 0*");
    CHECK(process_of(1) != p[0] && process_of(1) != process_of(0));
    in_frame("f.contentWindow",
             "new Promise(y => { const old = onmessage; onmessage = e => { onmessage = old; "
             "y(e.data + (e.source === w)) }; w.postMessage('location.protocol', '*') })",
             "http:true");
    in_frame("f.contentWindow", "w.location = '~b~/two', 1", "1");
    in_frame("f.contentWindow", "w.document.title + (w.opener === window)", "twotrue");
    CHECK(process_of(1) == p[0]);
    in_frame("f.contentWindow", "w.location = '~s~/two', 1", "1");
    in_frame("f.contentWindow", "try { w.document } catch (e) { e.name }", "SecurityError");
    in_frame("f.contentWindow", "w.closed", "false");
    in_frame("f.contentWindow", "w.close(), w.closed", "true");
    for (int i = 0; has(ask("state"), "\n  tab 1"); i++) {
        CHECK(i < 100);
        rest(50);
    }
}

/**
 * A window of another site may send the page that has opened it elsewhere, but not close it.
 * @return (void)
 */
static void openers(void) {
    apart();
    page("/pop", "<title>pop</title><body onclick='opener.location = `~h~/next`'>pop" OBEYS);
    page("/next", "<title>next</title>next");
    page("/top", "<title>top</title><button id=b onclick=\"w = window.open('~b~/pop', "
                 "'named')\">b</button><button id=c onclick=\"v = window.open('~b~/pop', "
                 "'_blank', 'noopener')\">c</button>");
    go("~a~/top");
    click("#b");
    see("title=\"pop\"");
    CHECK(process_of(1) != process_of(0));
    expect("name + (opener !== null) + opener.closed + opener.length", "namedtruefalse0");
    expect("try { opener.document } catch (e) { e.name }", "SecurityError");
    expect("opener.close(), opener.closed", "false");
    rest(200);
    see("title=\"top\"");
    js("location = '~s~/pop'");
    expect("location.protocol + (opener !== null) + name", "https:truenamed");
    CHECK(process_of(1) != process_of(0));
    command(CMD_PREV_TAB);
    see("tab 0*");
    expect("w.closed", "false");
    js("v = window.open('~b~/pop?2', 'named')");
    expect("v === w", "true");
    see("/pop?2\"");
    command(CMD_NEXT_TAB);
    see("tab 1*");
    expect("location.search", "?2");
    click("body");
    see("title=\"next\"");
    expect("opener === null || opener.closed", "true");
    command(CMD_CLOSE_TAB);
    go("~a~/top");
    click("#c");
    see("title=\"pop\"");
    expect("opener", "null");
    command(CMD_CLOSE_TAB);
    click("#b");
    see("title=\"pop\"");
    go("~s~/pop");
    expect("location.protocol + opener", "https:null");
    command(CMD_PREV_TAB);
    see("tab 0*");
    expect("w.closed", "true");
}

/**
 * No two sites in frames share a process, and a page with too many has the last ones refused.
 * @return (void)
 */
static void strangers(void) {
    enum { SITES = 30, MOST = 64 };

    long p[100];
    apart();
    page("/ad", "ad" OBEYS);
    page("/top", "<script>const n = +location.search.slice(1); for (let i = 0; i < n; i++) "
                 "document.write(`<iframe src='${'~a~'.replace('//a.', '//s' + i + "
                 "'.')}/ad'></iframe>`)</script>");
    go(text("~h~/top?%d", SITES));
    await_frames(p, SITES);
    for (int i = 0; i < SITES; i++) {
        CHECK(p[i] && p[i] != process_of(0));
        for (int k = 0; k < i; k++)
            CHECK(p[i] != p[k]);
    }
    in_frame(text("frames[%d]", SITES - 1), "document.body.innerText", "ad");
    go(text("~h~/top?%d", MOST + 6));
    await_frames(p, MOST);
    rest(500);
    CHECK(frames_of(0, p, 100) == MOST);
    for (int i = 0; i < MOST; i++)
        for (int k = 0; k < i; k++)
            CHECK(p[i] != p[k]);
    in_frame("frames[0]", "document.body.innerText", "ad");
    expect(text("length + '' + (() => { try { return frames[%d].document } catch (e) { return "
                "e.name } })()",
                MOST + 5),
           text("%dSecurityError", MOST + 6));
}

/**
 * A frame whose process ends shows that, the page and other frames go on, and nothing of the
 * frame comes into the process of the page.
 * @return (void)
 */
static void ends(void) {
    long p[4], one;
    framed("inside", "<iframe id=g src='~s~/in'></iframe><button id=b onclick='n = 1'>b</button>");
    CHECK(frames_of(0, p, 4) == 2);
    one = process_of(0);
    CHECK(p[0] > 1 && !kill((pid_t)p[0], SIGKILL));
    await_frames(p, 1);
    CHECK(process_of(0) == one);
    click("#b");
    expect("n", "1");
    in_frame("g.contentWindow", "document.body.innerText.trim()", "inside");
    js("f.src = '~b~/in?again'");
    in_frame("f.contentWindow", "location.search", "?again");
    CHECK(frames_of(0, p, 4) == 2 && process_of(0) == one);
}

/**
 * The policy of the page around a frame holds for where a redirect leads, and for where the frame
 * goes on to by itself.
 * @return (void)
 */
static void policy(void) {
    long p[4];
    apart();
    page("/in", "in" OBEYS);
    serve("/top", "text/html\nContent-Security-Policy: frame-src ~b~",
          "<iframe id=f src='~b~/r?status=302&h=Location:~s~/in'></iframe>");
    go("~a~/top");
    rest(300);
    CHECK(frames_of(0, p, 4) == 0);
    js("f.src = '~b~/r?status=302&h=Location:~b~/in'");
    in_frame("f.contentWindow", "document.body.innerText", "in");
    js("f.contentWindow.postMessage(\"location = '~s~/in'\", '*')");
    await_frames(p, 0);
}

/**
 * What comes to be saved is saved for a frame with allow-downloads, and not for a sandboxed one
 * without it.
 * @return (void)
 */
static void saves(void) {
    apart();
    serve("/file", "application/octet-stream\nContent-Disposition: attachment; filename=got.bin",
          "bytes");
    page("/top", "<iframe sandbox='allow-scripts' src='~b~/file'></iframe>");
    go("~a~/top");
    rest(400);
    CHECK(has(ask("state"), "dl=0"));
    page("/top", "<iframe sandbox='allow-scripts allow-downloads' src='~b~/file'></iframe>");
    go("~a~/top?2");
    see("dl=1");
    see_file("home/Downloads/got.bin", "bytes");
}

/**
 * What a site does not want in a frame is not shown in one, and what the frame may not do it
 * cannot: by headers, by its sandbox and by its element.
 * @return (void)
 */
static void limits(void) {
    apart();
    serve("/no", "text/html\nX-Frame-Options: DENY", "refused" OBEYS);
    serve("/no2", "text/html\nContent-Security-Policy: frame-ancestors 'self'", "refused" OBEYS);
    serve("/yes", "text/html\nContent-Security-Policy: frame-ancestors ~a~", "shown" OBEYS);
    page("/in", "in" OBEYS);
    page("/top",
         "<iframe src='~b~/no'></iframe><iframe src='~b~/no2'></iframe><iframe src='~b~/yes'>"
         "</iframe><iframe src='~b~/in' sandbox='allow-scripts'></iframe><iframe src='~b~/in' "
         "allow='camera'></iframe>");
    go("~a~/top");
    in_frame("frames[2]", "document.body.innerText", "shown");
    js("said = 0; onmessage = () => said++; frames[0].postMessage('1', '*'); "
       "frames[1].postMessage('1', '*')");
    rest(300);
    expect("said", "0");
    in_frame("frames[3]", "self.origin", "null");
    in_frame("frames[3]", "navigator.storage.estimate().catch(e => e.name)", "TypeError");
    in_frame("frames[3]",
             "new Promise(y => { new Worker(URL.createObjectURL(new Blob(['postMessage(self.origin)"
             "']))).onmessage = e => y('worker ' + e.data) })",
             "worker null");
    in_frame("frames[3]", "indexedDB.databases().catch(e => e.name)", "SecurityError");
    in_frame("frames[3]", "try { localStorage.x } catch (e) { e.name }", "SecurityError");
    in_frame("frames[4]",
             "document.permissionsPolicy ? 1 : navigator.permissions.query({name: "
             "'camera'}).then(p => p.state)",
             "prompt");
    in_frame("frames[2]", "navigator.permissions.query({name: 'camera'}).then(p => p.state)",
             "denied");
    in_frame("frames[2]", "alert(1)", "undefined");
    CHECK(!has(ask("state"), "ask alert"));
}

/**
 * What a frame keeps is for it below this site alone, as for a frame in the process of the page.
 * @return (void)
 */
static void kept_apart(void) {
    apart();
    page("/in", "in" OBEYS);
    page("/top", FRAMED);
    go("~b~/in");
    js("document.cookie = 'own=1'; localStorage.k = 'own'");
    go("~a~/top");
    in_frame("f.contentWindow", "document.cookie + localStorage.k + (localStorage.k = 'framed')",
             "undefinedframed");
    go("~h~/top");
    in_frame("f.contentWindow", "'' + localStorage.k", "undefined");
    go("~a~/top");
    in_frame("f.contentWindow", "localStorage.k", "framed");
    go("~b~/in");
    expect("document.cookie + localStorage.k", "own=1own");
}

/**
 * Find in page goes through the page and its frames in turn; the keys for copying are for where the
 * user is.
 * @return (void)
 */
static void found(void) {
    framed("<p>needle one<p>needle two", "<p>needle three");
    command(CMD_FIND);
    type("needle");
    key("cr");
    see("/3)");
    for (int i = 0; i < 3; i++)
        key("cr");
    see("/3)");
    key("esc");
    click("#f");
    ask("edit selectAll");
    in_frame("f.contentWindow", "getSelection().toString().length > 15", "true");
    expect("getSelection().toString().length < 9", "true");
}

/**
 * A frame fills the screen with the frame element around it, if that lets it, and both leave.
 * @return (void)
 */
static void filled(void) {
    apart();
    page("/in", "<body onclick='document.documentElement.requestFullscreen()'>" OBEYS);
    page("/top", "<iframe id=f src='~b~/in'></iframe><iframe id=g allowfullscreen "
                 "src='~b~/in'></iframe>");
    go("~a~/top");
    click("#f");
    rest(200);
    expect("document.fullscreenElement", "null");
    click("#g");
    expect("document.fullscreenElement && document.fullscreenElement.id", "g");
    in_frame("g.contentWindow", "document.fullscreenElement && innerWidth > 600", "true");
    in_frame("g.contentWindow", "document.exitFullscreen(), 1", "1");
    expect("document.fullscreenElement", "null");
}

/**
 * What a screen reader finds has what is in frames in its place, and pressing it works there.
 * @return (void)
 */
static void read_aloud(void) {
    framed("<h2>Inside</h2><button onclick='document.title = `pressed`'>Light it</button>",
           "<h1>Behind</h1>");
    see_ask("ax", "Light it");
    const char* all = ask("ax");
    const char *in = strstr(all, "Inside"), *behind = strstr(all, "Behind");
    CHECK(in && behind && in < behind);
    ask("axpress Light it");
    in_frame("f.contentWindow", "document.title", "pressed");
}

/**
 * Back shows a page and its frames as they were left, in the processes that they had.
 * @return (void)
 */
static void rested(void) {
    long p[4], q[4];
    apart();
    page("/deep", "deep" OBEYS);
    page("/in", "<input><iframe src='~a~/deep'></iframe>" OBEYS
                "<script>shown = 0; addEventListener('pageshow', e => shown += e.persisted)"
                "</script>");
    page("/top", "<style>body{margin:0}iframe{border:0;display:block;width:300px;height:200px}"
                 "</style><iframe id=f src='~b~/in'></iframe>");
    go("~a~/top");
    in_frame("f.contentWindow", "document.querySelector('input').value = 'kept', kept = 9", "9");
    js("mark = 5");
    CHECK(frames_of(0, p, 4) == 2);
    go("~s~/r?body=<title>other</title>");
    CHECK(frames_of(0, q, 4) == 0);
    command(CMD_BACK);
    expect("window.mark", "5");
    CHECK(frames_of(0, q, 4) == 2 && q[0] == p[0] && q[1] == p[1]);
    in_frame("f.contentWindow", "[kept, shown, document.querySelector('input').value].join()",
             "9,1,kept");
    js("mark = 6");
    command(CMD_FORWARD);
    expect("document.title", "other");
    CHECK(!kill((pid_t)p[0], SIGKILL));
    rest(100);
    command(CMD_BACK);
    expect("location.pathname + ' ' + document.readyState", "/top complete");
    expect("window.mark", "undefined");
    in_frame("f.contentWindow", "typeof kept", "undefined");
}

/**
 * Frames that are strangers to their own server share what they store with each other and with no
 * other frame of that site.
 * @return (void)
 */
static void bare(void) {
    long p[4];
    apart();
    page("/in", "in" OBEYS);
    page("/top", "<iframe credentialless src='~b~/in'></iframe><iframe credentialless "
                 "src='~b~/in'></iframe><iframe src='~b~/in'></iframe>");
    go("~a~/top");
    CHECK(frames_of(0, p, 4) == 3);
    in_frame("frames[0]", "localStorage.lone = 7, credentialless", "true");
    in_frame("frames[1]", "credentialless + String(localStorage.lone)", "true7");
    in_frame("frames[2]", "credentialless + String(localStorage.lone)", "falseundefined");
}

/**
 * What only shows how a page and its frames come and go all at once does not end anything.
 * @return (void)
 */
static void at_bad_times(void) {
    long p[8];
    apart();
    page("/in", "in" OBEYS "<script>setInterval(() => { parent.postMessage(1, '*'); "
                "history.replaceState(0, '', '?' + Math.random()) }, 1)</script>");
    page("/top", FRAMED "<script>onmessage = () => 0; setInterval(() => { f.src = Math.random() < "
                        ".5 ? '~b~/in' : Math.random() < .5 ? '/in' : 'about:blank'; if "
                        "(Math.random() < .3) { f.remove(); document.body.append(f) } }, "
                        "9)</script>");
    for (int i = 0; i < 6; i++) {
        go(i % 2 ? "~a~/top" : "~h~/top");
        rest(200);
        CHECK(process_of(0));
        if (i == 3 && frames_of(0, p, 8) && p[0] > 1)
            kill((pid_t)p[0], SIGKILL);
        if (i == 4)
            command(CMD_BACK);
        if (i == 5)
            command(CMD_RELOAD);
    }
    go("~a~/r?body=<title>over</title>");
    expect("document.title", "over");
}

/**
 * A frame of another site that sends itself to an address of no site does not get into the process
 * of the page with that.
 * @return (void)
 */
static void stays_out(void) {
    static const char* const ways[] = {
        "location = 'data:text/html,<script>parent.postMessage(3 + 4, \"*\")</scr' + 'ipt>'",
        "location = URL.createObjectURL(new Blob(['<script>parent.postMessage(3 + 4, \"*\")</scr' "
        "+ 'ipt>'], {type: 'text/html'}))",
    };
    for (size_t i = 0; i < ARRAY_LEN(ways); i++) {
        long p[4];
        framed("inside", "");
        js(text("window.said = []; onmessage = e => said.push(e.data); "
                "f.contentWindow.postMessage(`%s`, '*')",
                ways[i]));
        if (i)
            expect("said.includes(7)", "true");
        else
            rest(1000);
        CHECK(frames_of(0, p, 4) == 1 && p[0] != process_of(0));
    }
    framed("inside", "");
    js("f.contentWindow.postMessage(\"location = 'about:blank'\", '*')");
    rest(500);
    expect("try { f.contentWindow.document; 'reached' } catch (e) { e.name }", "SecurityError");
}

/**
 * A process of a frame inside a frame ends: that frame alone is gone.
 * @return (void)
 */
static void ends_inside(void) {
    long p[4], one;
    apart();
    page("/deep", "deep" OBEYS);
    page("/in", "<iframe src='~s~/deep'></iframe>" OBEYS);
    page("/top", FRAMED);
    go("~a~/top");
    await_frames(p, 2);
    one = p[0];
    CHECK(p[1] > 1 && p[1] != one && !kill((pid_t)p[1], SIGKILL));
    await_frames(p, 1);
    CHECK(p[0] == one);
    in_frame("f.contentWindow", "length + 1", "2");
}

/**
 * A window of another site that comes back to the site of its opener reaches that with script.
 * @return (void)
 */
static void comes_back(void) {
    apart();
    page("/back", "<title>back</title><script>opener.done(location.search); document.title = "
                  "'called ' + opener.document.title</script>");
    page("/pop", "<title>pop</title><script>location = '~a~/back?code=7'</script>");
    page("/top", "<title>top</title><button id=b onclick=\"w = window.open('~b~/pop')\">b</button>"
                 "<script>got = ''; done = c => got = c</script>");
    go("~a~/top");
    click("#b");
    see("title=\"called top\"");
    command(CMD_PREV_TAB);
    see("tab 0*");
    expect("got + w.document.title + (w.opener === window)", "?code=7called toptrue");
}

/**
 * A window of another site finds the frames of its opener, as sign-in and payment windows do to
 * talk to a frame of their own site there.
 * @return (void)
 */
static void reaches_frames(void) {
    apart();
    page("/bridge", "<title>bridge</title><script>got = ''; hear = m => got = m; onmessage = e "
                    "=> { if (e.data === 'got') e.source.postMessage(got, '*') }</script>");
    page("/pop", "<title>pop</title><script>try { opener.frames[0].hear('direct'); "
                 "opener.postMessage([opener.length, typeof opener.frames.bridge, "
                 "opener.frames.bridge === opener[0]].join(), '*') } catch (e) { "
                 "opener.postMessage(e.name + ' ' + e.message, '*') }</script>");
    page("/top", "<title>top</title><iframe id=f name=bridge src='~b~/bridge'></iframe><button "
                 "id=b onclick=\"w = window.open('~b~/pop')\">b</button><script>said = ''; "
                 "onmessage = e => said = e.data</script>");
    go("~a~/top");
    click("#b");
    see("title=\"pop\"");
    command(CMD_PREV_TAB);
    see("tab 0*");
    expect("said", "1,object,true");
    js("onmessage = e => said = e.data; f.contentWindow.postMessage('got', '*')");
    expect("said", "direct");
}

/**
 * Answer with what was posted, and say it to the page around.
 * @param x (Exchange*)
 * @return (void)
 */
static void echo(Exchange* x) {
    const char* origin = "";
    for (size_t i = 0; i < x->in.n; i++)
        if (str_ieq(x->in.p[i].name, S("Origin")))
            origin = text(STR_FMT, STR_ARG(x->in.p[i].value));
    answer_text(x, "text/html",
                "<title>echo</title><script>parent.postMessage('%s ' + "
                "'" STR_FMT "' + ' %s', '*')</script>",
                x->method, STR_ARG(buf_str(&x->body)), origin);
}

/**
 * A form and a link go to a frame of another site by its name, and a form in it goes on.
 * @return (void)
 */
static void sent_in(void) {
    apart();
    serve_with("/sent", echo);
    page("/in", "<form method=post action='~a~/sent'><input name=back value=2></form>" OBEYS);
    page("/link", "<title>link</title><script>parent.postMessage('linked', '*')</script>");
    page("/top", "<title>top</title><iframe id=f name=pay src='~b~/in'></iframe><form id=o "
                 "target=pay method=post action='~b~/sent'><input name=card value=1></form><a id=l "
                 "target=pay href='~b~/link'>l</a><script>said = ''; onmessage = e => said = "
                 "e.data</script>");
    go("~a~/top");
    js("o.submit()");
    expect("said", text("POST card=1 %s", text("~a~")));
    long p[4];
    CHECK(frames_of(0, p, 4) == 1);
    click("#l");
    expect("said", "linked");
    js("said = window.open('~b~/in', 'pay') === f.contentWindow");
    expect("said", "true");
    in_frame("f.contentWindow", "document.forms.length", "1");
    js("onmessage = e => said = e.data; f.contentWindow.postMessage('document.forms[0].submit()', "
       "'*')");
    expect("said", text("POST back=2 %s", text("~b~")));
    CHECK(hits("/sent") == 2 && !frames_of(0, p, 4));
}

/**
 * Files dropped on a frame of another site are for that.
 * @return (void)
 */
static void dropped(void) {
    framed("<body style='margin:0;height:200px'><script>got = ''; ondragover = e => "
           "e.preventDefault(); ondrop = async e => { e.preventDefault(); got = "
           "e.dataTransfer.files[0].name + await e.dataTransfer.files[0].text() }</script>",
           "<script>seen = 0; ondrop = () => seen++</script>");
    file_write(text("~dir~/drop.txt"), S("bytes"));
    const Rect at = place("#f");
    ask("drop %g %g %s", (double)(at.x + 50), (double)(at.y + 50), text("~dir~/drop.txt"));
    in_frame("f.contentWindow", "got", "drop.txtbytes");
    expect("seen", "0");
}

/**
 * Lists, the file panel, an input method and the clipboard work in a frame of another
 * site.
 * @return (void)
 */
static void controls(void) {
    file_write(text("~dir~/up.txt"), S("up"));
    framed("<body style=margin:0><select id=s style='display:block;width:200px;height:40px'>"
           "<option>one<option>two</select><input id=u type=file style='display:block;height:40px'>"
           "<input id=i style='display:block;height:40px'><button id=c style='display:block;"
           "height:40px;width:200px' onclick=\"navigator.clipboard.writeText('copied').then(() => "
           "done = 'yes', e => done = e.name)\">c</button><script>done = ''</script>",
           "<input id=own>");
    js("f.allow = 'clipboard-write'; f.src = '~b~/in?allowed'");
    in_frame("f.contentWindow", "location.search + document.readyState", "?allowedcomplete");
    picture();
    const Rect at = place("#f");
    ask("click %g %g", (double)(at.x + 50), (double)(at.y + 20));
    key("down");
    key("cr");
    in_frame("f.contentWindow", "s.value", "two");
    ask("click %g %g", (double)(at.x + 50), (double)(at.y + 100));
    type("typed");
    ask("compose \xE3\x81\x8B");
    ask("commit \xE6\xBC\xA2");
    in_frame("f.contentWindow", "i.value", "typed\xE6\xBC\xA2");
    ask("click %g %g", (double)(at.x + 50), (double)(at.y + 140));
    in_frame("f.contentWindow", "done", "yes");
    ask("click %g %g", (double)(at.x + 20), (double)(at.y + 60));
    see("ask open");
    ask("field ~dir~/up.txt");
    answer("open", "", "Open");
    in_frame("f.contentWindow", "u.files.length && u.files[0].name", "up.txt");
}

/**
 * What a frame of another site cannot show does not keep its page loading.
 * @return (void)
 */
static void unshown(void) {
    static const char* const types[] = {"video/mp4", "audio/mpeg", "application/x-nothing"};
    apart();
    for (size_t i = 0; i < ARRAY_LEN(types); i++) {
        serve(text("/k%d", (int)i), types[i], "x");
        page("/top", text("<title>top</title><iframe src='~b~/k%d'></iframe>", (int)i));
        go(text("~a~/top?%d", (int)i));
        see("loading=0");
        long p[2];
        CHECK(!frames_of(0, p, 2));
    }
}

/**
 * An element is dragged and dropped within a frame of another site.
 * @return (void)
 */
static void dragged(void) {
    framed("<body style=margin:0><div id=a draggable=true style='width:100px;height:50px;"
           "background:#00c'></div><div id=b style='width:100px;height:100px'></div><script>got = "
           "''; a.ondragstart = e => e.dataTransfer.setData('text/plain', 'load'); b.ondragover = "
           "e => e.preventDefault(); b.ondrop = e => { e.preventDefault(); got = "
           "e.dataTransfer.getData('text/plain') }</script>",
           "");
    const Rect at = place("#f");
    ask("down %g %g", (double)(at.x + 20), (double)(at.y + 20));
    for (int y = 30; y <= 110; y += 20)
        ask("move %g %g", (double)(at.x + 40), (double)(at.y + y));
    rest(100);
    ask("up %g %g", (double)(at.x + 40), (double)(at.y + 110));
    in_frame("f.contentWindow", "got", "load");
}

/**
 * A frame that goes while it is asked about a drag ends nothing: an inner frame of the page's own
 * site takes away the frame around it as soon as something is dragged over it.
 * @return (void)
 */
static void drag_gone(void) {
    apart();
    page("/deep", "<body style='margin:0;height:200px'><script>ondragover = e => { "
                  "e.preventDefault(); top.document.querySelector('iframe').remove() }</script>");
    page("/in", "<body style=margin:0><iframe src='~a~/deep' width=300 height=200 "
                "style=border:0></iframe>" OBEYS);
    page("/top", FRAMED);
    for (int i = 0; i < 3; i++) {
        go(text("~a~/top?%d", i));
        long p[4];
        await_frames(p, 2);
        picture();
        file_write(text("~dir~/drop.txt"), S("bytes"));
        const Rect at = place("#f");
        ask("drop %g %g %s", (double)(at.x + 50), (double)(at.y + 50), text("~dir~/drop.txt"));
        expect("length", "0");
        CHECK(!frames_of(0, p, 4));
    }
}

/**
 * Frames of other sites have processes of their own without being asked for, and BROWSER_FRAMES=0
 * puts them back.
 * @return (void)
 */
static void switched(void) {
    static const char* const env[] = {NULL, "BROWSER_FRAMES=0"};
    setenv("BROWSER_PROCESSES", "1", 1);
    unsetenv("BROWSER_FRAMES");
    for (size_t i = 0; i < ARRAY_LEN(env); i++) {
        browser_quit();
        browser_start((Start){.env = env[i]});
        page("/in", "in");
        page("/top", FRAMED);
        go("~a~/top");
        long p[2];
        CHECK(frames_of(0, p, 2) == (i || !frames_usual() ? 0 : 1));
    }
}

static const Case cases[] = {
    RUN("a frame of another site has a process of its own", own_process),
    RUN("on unless switched off", switched),
    RUN("its picture is in that of the page", painted),
    RUN("clicks and keys go where they are for", typed),
    RUN("the Tab key goes through frames", tabs),
    RUN("the wheel goes on to the page", wheel),
    RUN("windows of other processes", windows),
    RUN("messages and ports", messages),
    RUN("ways of a frame, back and forth", ways),
    RUN("a frame sends the tab elsewhere", sends_tab),
    RUN("a site around another one and itself", in_turn),
    RUN("many frames share few processes", shared),
    RUN("a window that a frame opens", opened),
    RUN("who has opened a window", openers),
    RUN("frames of many sites share no process", strangers),
    RUN("a frame whose process ends", ends),
    RUN("a frame inside a frame whose process ends", ends_inside),
    RUN("headers, sandbox and allow", limits),
    RUN("files to be saved", saves),
    RUN("what a frame cannot show", unshown),
    RUN("the policy of the page around it", policy),
    RUN("what is stored stays apart", kept_apart),
    RUN("find and select", found),
    RUN("full screen", filled),
    RUN("a screen reader", read_aloud),
    RUN("bare frames", bare),
    RUN("Back wakes frames too", rested),
    RUN("all at once", at_bad_times),
    RUN("an address of no site does not let a frame in", stays_out),
    RUN("a window that comes back reaches its opener", comes_back),
    RUN("a window reaches the frames of its opener", reaches_frames),
    RUN("forms and links into a frame", sent_in),
    RUN("files dropped on a frame", dropped),
    RUN("a frame that goes during a drag", drag_gone),
    RUN("an element dragged within a frame", dragged),
    RUN("lists, files and input methods in a frame", controls),
};
SUITE_MAIN("frames", cases)
