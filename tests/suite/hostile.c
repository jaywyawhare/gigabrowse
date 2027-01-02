#include "kit/kit.h"
#include "../../src/shell/shell.h"

/**
 * Serve a text repeated many times between two others, and go there.
 * @param before (const char*)
 * @param part (const char*)
 * @param n (int)
 * @param after (const char*)
 * @return (void)
 */
static void flood(const char* before, const char* part, int n, const char* after) {
    Buf b = {0};
    buf_puts(&b, str_c(before));
    for (int i = 0; i < n; i++)
        buf_puts(&b, str_c(part));
    buf_puts(&b, str_c(after));
    serve_bytes("/flood", "text/html", buf_str(&b));
    buf_free(&b);
    go("~h~/flood");
}

/**
 * After a hostile page the browser shows an honest one, and draws.
 * @return (void)
 */
static void alive(void) {
    ask("shot ~dir~/x.png");
    go("~h~/r?body=alive");
    expect("document.body.innerText", "alive");
}

/**
 * Thirty thousand tags that never close, of different kinds.
 * @return (void)
 */
static void unclosed(void) {
    static const char* const tags[] = {"<div>",         "<b>",      "<table>",    "<svg><g>",
                                       "<a href=x><i>", "<select>", "<ruby><rt>", "<template>"};
    for (size_t i = 0; i < ARRAY_LEN(tags); i++) {
        flood("<!DOCTYPE html>", tags[i], 30000, "end");
        expect("document.readyState", "complete");
    }
    alive();
}

/**
 * Selectors, rules and values in masses, and brackets that never close.
 * @return (void)
 */
static void much_css(void) {
    flood("<style>", "a b > c ~ d + e:not(:is(f, g)):nth-child(2n+1),", 20000, "x{}</style><p>x");
    expect("document.styleSheets.length", "1");
    flood("<style>p{width:", "calc(1px + ", 50000, "</style><p>x");
    flood("<style>", "@media all{", 20000, "p{color:red}</style><p>x");
    flood("<style>", "(", 200000, "</style><p id=p>x");
    alive();
}

/**
 * Variables that double each other, or go round in circles.
 * @return (void)
 */
static void variables(void) {
    Buf b = {0};
    buf_puts(&b, S("<style>p{--a0:xxxxxxxxxx;"));
    for (int i = 1; i < 40; i++)
        buf_printf(&b, "--a%d:var(--a%d)var(--a%d);", i, i - 1, i - 1);
    buf_puts(&b, S("--c:var(--d);--d:var(--c);content:var(--a39);color:var(--c,red)}</style>"
                   "<p id=p>x"));
    buf_putc(&b, 0);
    show(b.p);
    buf_free(&b);
    expect("getComputedStyle(p).getPropertyValue('--c')", "");
    alive();
}

/**
 * Numbers beyond all bounds in every place that takes one.
 * @return (void)
 */
static void numbers(void) {
    show("<style>div{width:1e38px;height:1e38px;margin:-1e38px;padding:1e30px;border:1e9px solid;"
         "font-size:1e9px;line-height:1e30;letter-spacing:1e9px;transform:scale(1e30);z-index:"
         "99999999999;opacity:1e9;border-radius:1e30px;box-shadow:0 0 1e9px 1e9px red;text-indent:"
         "-1e30px;columns:1e9;gap:1e30px;grid-template-columns:repeat(1000000000,1px);order:1e99;"
         "animation:x 1e-30s infinite;tab-size:1e9}@keyframes x{to{left:1e30px}}</style><div>x"
         "</div><div style='display:grid'>y<p>\t</p></div><div style='display:flex'>z</div>"
         "<table><td colspan=99999999999 rowspan=-1>x</table><ol start=99999999999><li></ol>"
         "<textarea rows=1000000000 cols=1000000000></textarea><hr size=1000000000>"
         "<input size=1000000000><canvas width=100000 height=100000></canvas>");
    expect("document.readyState", "complete");
    alive();
}

/**
 * Bytes that are no text: zeros, broken UTF-8, and other encodings by name.
 * @return (void)
 */
static void encodings(void) {
    serve_bytes("/nul", "text/html; charset=utf-8", S("<p id=p>a\0b\xff\xfe\xc3(\xed\xa0\x80</p>"));
    go("~h~/nul");
    expect("p.textContent.includes('\\ufffd') && p.textContent[0]", "a");
    serve_bytes("/sjis", "text/html; charset=shift_jis", S("<p id=p>\x93\xfa\x96\x7b</p>"));
    go("~h~/sjis");
    expect("p.textContent", "\xE6\x97\xA5\xE6\x9C\xAC");
    serve_bytes("/meta", "text/html", S("<meta charset=windows-1251><p id=p>\xcf\xf0\xe8</p>"));
    go("~h~/meta");
    expect("p.textContent", "\xD0\x9F\xD1\x80\xD0\xB8");
    serve_bytes("/bom", "text/html; charset=latin1", S("\xEF\xBB\xBF<p id=p>\xC3\xA9</p>"));
    go("~h~/bom");
    expect("p.textContent", "\xC3\xA9");
}

/**
 * Compressed responses that are damaged or of a kind nobody knows.
 * @return (void)
 */
static void bad_packing(void) {
    serve_bytes("/gz", "text/html\nContent-Encoding: gzip",
                S("\x1f\x8b\x08\0\0\0\0\0\0\xff\xff\xff\xff\xff damaged"));
    go("~h~/gz");
    ask("state");
    serve_bytes("/br", "text/html\nContent-Encoding: br", S("\xff\xff\xff\xff\xff\xff"));
    go("~h~/br");
    serve_bytes("/what", "text/html\nContent-Encoding: x-unknown", S("plain"));
    go("~h~/what");
    alive();
}

/**
 * A title of a megabyte, with line feeds and direction marks, stays one short line in the tab.
 * @return (void)
 */
static void title(void) {
    show("<script>document.title = 'a\\nb\\u202e' + 'c'.repeat(1e6)</script>");
    expect("document.title.length", "1000004");
    CHECK(strlen(ask("state")) < 20000);
    ask("ax");
    ask("shot ~dir~/x.png");
}

/**
 * The title and the text of a link cannot pass for the address: the status line tells the truth.
 * @return (void)
 */
static void spoofed_link(void) {
    show("<a id=a href='~b~/evil' onclick='return true'>http://bank.example/</a>");
    ask("at #a");
    ask("move @");
    see("status=\"~b~/evil\"");
}

/**
 * The address shows the host as it is: user names, marks and lookalikes do not hide it.
 * @return (void)
 */
static void spoofed_address(void) {
    go("http://bank.example@b.localhost:~port~/r?body=x");
    expect("location.host", "b.localhost:~port~");
    CHECK(!has(strstr(ask("state"), "addr="), "bank.example"));
}

/**
 * A page that keeps changing its address, its title and its history cannot hold the browser.
 * @return (void)
 */
static void storm(void) {
    show("<script>setInterval(() => { for (let i = 0; i < 100; i++) { history.pushState(i, '', '?'"
         " + i); document.title = i; location.hash = i } }, 1)</script>");
    rest(300);
    alive();
}

/**
 * A page that goes elsewhere whenever it is left cannot keep the user.
 * @return (void)
 */
static void trap(void) {
    show("<script>onbeforeunload = onpagehide = onunload = () => { location = '/r?body=trap'; "
         "history.pushState(1, '', '#x'); open('/r?body=trap'); alert('stay') }</script>");
    leave("~h~/r?body=free");
    for (int i = 0; i < 5; i++) {
        rest(50);
        if (has(ask("state"), "ask leave"))
            ask("button Leave");
    }
    expect("document.body.innerText", "free");
    CHECK(count_of(ask("state"), "\n  tab ") == 1);
}

/**
 * A page that sends itself elsewhere all the time does not undo where the user goes.
 * @return (void)
 */
static void runaway(void) {
    serve("/runs", "text/html",
          "<script>setInterval(() => { location = '/r?delay=300&body=trap'; history.back(); "
          "location.reload() }, 1)</script>");
    leave("~h~/runs");
    rest(300);
    leave("~h~/r?delay=100&body=free");
    expect("document.body.innerText", "free");
    rest(400);
    expect("document.body.innerText", "free");
}

/**
 * Scripts that arrive as text or pictures are not run, and markup in JSON is no page.
 * @return (void)
 */
static void wrong_types(void) {
    serve("/t.txt", "text/plain\nX-Content-Type-Options: nosniff", "window.ran = 'text'");
    serve("/i.png", "image/png", "window.ran = 'image'");
    serve("/j.json", "application/json", "{\"a\": \"<script>document.title = 'json'</script>\"}");
    serve("/s.css", "text/plain\nX-Content-Type-Options: nosniff", "p{color:rgb(1,1,1)}");
    show("<link rel=stylesheet href=/s.css><p id=p>p</p><script src=/t.txt></script><script "
         "src=/i.png></script>");
    expect("typeof ran + getComputedStyle(p).color", "undefinedrgb(0, 0, 0)");
    go("~h~/j.json");
    CHECK(!has(ask("state"), "title=\"json\""));
}

/**
 * A policy against style attributes does not stop script that sets properties, nor their copies.
 * @return (void)
 */
static void csp_styles(void) {
    serve("/p", "text/html\nContent-Security-Policy: style-src 'none'",
          "<p style='color: red'>a</p><p>b</p>");
    go("~h~/p");
    js("window.look = e => getComputedStyle(e).color; [window.a, window.b] = "
       "document.querySelectorAll('p'); b.style.color = 'rgb(0, 0, 255)';"
       "window.c = b.cloneNode(true); document.body.append(c);"
       "window.d = a.cloneNode(true); document.body.append(d)");
    expect("[a, b, c, d].map(look).join('|')",
           "rgb(0, 0, 0)|rgb(0, 0, 255)|rgb(0, 0, 255)|rgb(0, 0, 0)");
    js("c.setAttribute('style', 'color: red'); document.body.append(window.e = c.cloneNode())");
    expect("look(c) + look(e)", "rgb(0, 0, 0)rgb(0, 0, 0)");
}

/**
 * Putting back what was typed takes no time to speak of when none of the fields are there any more.
 * @return (void)
 */
static void form_names(void) {
    serve("/p", "text/html\nCache-Control: no-store",
          "<body><script>const k = Math.random(); for (let i = 0; i < 20000; i++) { const e = "
          "document.createElement('input'); e.name = k + i; document.body.append(e); e.value = i }"
          "</script>");
    go("~h~/p");
    f64 start = now_ms();
    command(CMD_RELOAD);
    loaded();
    expect("document.forms.length + document.querySelectorAll('input').length", "20000");
    f64 took = now_ms() - start;
    if (took > patient(8000))
        fail("it takes %.0f ms", took);
}

/**
 * Content Security Policy stops what it names, wherever it comes from.
 * @return (void)
 */
static void csp(void) {
    serve("/csp", "text/html\nContent-Security-Policy: default-src 'none'; script-src 'nonce-a'",
          "<p id=p style='color:red' onclick='window.x = 1'>p</p><script>window.inline = 1</script>"
          "<script nonce=a>window.good = 1; try { eval('1') } catch (e) { window.ev = e.name }"
          "window.v = []; document.addEventListener('securitypolicyviolation', e => v.push("
          "e.effectiveDirective)); new Image().src = '/r'; p.click()</script><script src=/r?body=1>"
          "</script>");
    go("~h~/csp");
    expect("typeof inline + good + ev + typeof x", "undefined1EvalErrorundefined");
    expect("getComputedStyle(p).color", "rgb(0, 0, 0)");
    expect("v.includes('img-src')", "true");
    CHECK(!hits("/r"));
}

/**
 * Text that the user copies or drags from a page is text: no markup runs where it is pasted.
 * @return (void)
 */
static void pasted_markup(void) {
    show("<div id=e contenteditable></div><p id=p>x</p>");
    js("document.addEventListener('copy', e => { e.clipboardData.setData('text/html', '<img src=x "
       "onerror=\"window.ran = 1\"><script>window.ran = 2</scr' + 'ipt><b>bold</b>'); "
       "e.clipboardData.setData('text/plain', 'plain'); e.preventDefault() })");
    click_times("#p", 2);
    ask("edit copy");
    click("#e");
    ask("edit paste");
    expect("e.textContent != ''", "true");
    rest(100);
    expect("typeof ran", "undefined");
}

/**
 * Thousands of elements that match a sibling rule, and are changed one after another.
 * @return (void)
 */
static void slow_selectors(void) {
    show("<style>i:nth-last-child(odd) ~ i:has(+ i) b{color:red}</style><div id=d></div>");
    js("d.innerHTML = '<i><b>x</b></i>'.repeat(5000)");
    js("for (let i = 0; i < 20; i++) { d.children[i].className = 'x' + i; d.offsetHeight }");
    alive();
}

/**
 * An SVG with references in circles, patterns in patterns, and use of use of use.
 * @return (void)
 */
static void svg_bomb(void) {
    Buf b = {0};
    buf_puts(&b, S("<svg width=100 height=100><defs><g id=a0><rect width=1 height=1 /></g>"));
    for (int i = 1; i < 12; i++) {
        buf_printf(&b, "<g id=a%d>", i);
        for (int k = 0; k < 10; k++)
            buf_printf(&b, "<use href=#a%d />", i - 1);
        buf_puts(&b, S("</g>"));
    }
    buf_puts(&b, S("<pattern id=p width=9 height=9><rect width=9 height=9 fill=url(#p) /></pattern>"
                   "<filter id=f><feImage href=#s /></filter></defs><use href=#a11 /><use id=u "
                   "href=#u /><rect id=s width=50 height=50 fill=url(#p) filter=url(#f) mask="
                   "url(#m) /><mask id=m><rect mask=url(#m) width=9 height=9 /></mask></svg>"));
    buf_putc(&b, 0);
    serve("/svg", "text/html", b.p);
    buf_free(&b);
    leave("~h~/svg");
    loaded();
    alive();
}

/**
 * XML with entities that multiply, and one that reads a file.
 * @return (void)
 */
static void xml_bomb(void) {
    serve("/lol.xml", "application/xml",
          "<!DOCTYPE l [<!ENTITY a 'aaaaaaaaaa'><!ENTITY b '&a;&a;&a;&a;&a;&a;&a;&a;&a;&a;'>"
          "<!ENTITY c '&b;&b;&b;&b;&b;&b;&b;&b;&b;&b;'><!ENTITY d '&c;&c;&c;&c;&c;&c;&c;&c;&c;&c;'>"
          "<!ENTITY e '&d;&d;&d;&d;&d;&d;&d;&d;&d;&d;'><!ENTITY f '&e;&e;&e;&e;&e;&e;&e;&e;&e;&e;'>"
          "<!ENTITY g '&f;&f;&f;&f;&f;&f;&f;&f;&f;&f;'><!ENTITY h '&g;&g;&g;&g;&g;&g;&g;&g;&g;&g;'>"
          "<!ENTITY x SYSTEM 'file:///etc/passwd'>]><l>&h;&x;</l>");
    go("~h~/lol.xml");
    CHECK(!has(js("document.documentElement.textContent.slice(0, 2000)"), "root:"));
    alive();
}

/**
 * Two megabytes in one line, without a space.
 * @return (void)
 */
static void long_line(void) {
    show("<p id=p></p>");
    js("p.textContent = 'x'.repeat(2e6)");
    expect("p.scrollWidth > 1e6", "true");
    js("p.textContent = '\\u0301'.repeat(1e5) + '\\u202e'.repeat(1e5)");
    ask("shot ~dir~/x.png");
    alive();
}

static const Case cases[] = {
    RUN("tags without end", unclosed),
    RUN("masses of CSS", much_css),
    RUN("CSS variables", variables),
    RUN("numbers beyond bounds", numbers),
    RUN("encodings", encodings),
    RUN("damaged compression", bad_packing),
    RUN("title of a megabyte", title),
    RUN("link that lies", spoofed_link),
    RUN("address that lies", spoofed_address),
    RUN("storm of history", storm),
    RUN("page that will not be left", trap),
    RUN("page that runs away", runaway),
    RUN("wrong types", wrong_types),
    RUN("Content Security Policy", csp),
    RUN("policy and styles by script", csp_styles),
    RUN("form with other names each time", form_names),
    RUN("pasted markup", pasted_markup),
    RUN("costly selectors", slow_selectors),
    RUN("SVG bomb", svg_bomb),
    RUN("XML bomb", xml_bomb),
    RUN("line without a space", long_line),
    PAGE("misnested markup", "<p><b><i>x</b>y</i><table><tr>foster<td>z</table>",
         "document.querySelectorAll('i').length + document.querySelector('table')"
         ".previousSibling.textContent",
         "2foster"),
    PAGE("script in odd places",
         "<select><script>window.a = 1</script></select><table><script>"
         "window.b = 2</script></table><svg><script>window.c = 3</script></svg><noscript><script>"
         "window.d = 4</script></noscript>",
         "[a, b, c, typeof d].join()", "1,2,3,undefined"),
    PAGE("innerHTML runs no scripts",
         "<div id=d></div><script>d.innerHTML = '<script>window.x = 1"
         "</scr' + 'ipt>'; d.innerHTML += '<img src=x onerror=\"window.y = 2\">'</script>",
         "typeof x + window.y", "undefined2"),
    PAGE("ids do not replace the window",
         "<form id=document name=location></form><img name=self>"
         "<a id=alert></a>",
         "document.nodeType + typeof location.href + (self === window) + "
         "typeof alert",
         "9stringtruefunction"),
    PAGE("prototype changed",
         "<script>Object.prototype.x = 1; Array.prototype.push = () => { throw "
         "1 }; Element.prototype.matches = null; Promise = null</script><p id=p>p</p><details open>"
         "<summary>s</summary></details>",
         "p.offsetHeight > 0", "true"),
    PAGE("bad attributes", "<p a=1 a=2 <b =x \"y' id=p style='color:rgb(4,4,4);;;:;}color'>x</p>",
         "getComputedStyle(p).color + p.getAttribute('a')", "rgb(4, 4, 4)1"),
    PAGE("null in CSS", "<style>p::before{content:'\\0\\110000'}p{color:rgb(5,5,5)</style><p id=p>",
         "getComputedStyle(p).color", "rgb(5, 5, 5)"),
    PAGE("@import circle",
         "<style>@import url('data:text/css,@import url(#x)');p{color:rgb(6,6,6)}"
         "</style><p id=p>",
         "getComputedStyle(p).color", "rgb(6, 6, 6)"),
    PAGE("comment bombs", "<!--><p id=p>shown</p><!-- --!><p id=q>too</p><!-- - -- > hidden",
         "p.innerText + q.innerText + document.body.innerText.includes('hidden')", "showntoofalse"),
    PAGE("entities", "<p id=p>&notit;&lt;&#0;&#x110000;&#128;&NotEqualTilde;&amp</p>",
         "[...p.textContent].map(c => c.codePointAt(0).toString(16)).join()",
         "ac,69,74,3b,3c,fffd,fffd,20ac,2242,338,26"),
};

SUITE_MAIN("hostile", cases)
