#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/shell/shell.h"
#include "../../src/shell/spell.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include "../../src/shell/linux_app.h"
#endif
#include "kit/kit.h"

/**
 * End the process of a tab, never the group of this one, which 0 would mean.
 * @param process (long)
 * @return (bool) false: there is none
 */
static bool end_process(long process) { return process > 1 && !kill((pid_t)process, SIGKILL); }

/**
 * Start the browser with pages in processes of their own.
 * @return (void)
 */
static void apart(void) {
    browser_quit();
    browser_start((Start){.env = "BROWSER_PROCESSES=1"});
}

/**
 * Tell whether pages usually live in processes of their own.
 * @return (bool)
 */
static bool pages_usual(void) {
#if defined(__APPLE__) || defined(__linux__) || defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

/**
 * Pages of sites have processes of their own by default, and BROWSER_PROCESSES=0 puts them back.
 * @return (void)
 */
static void switched(void) {
    static const char* const env[] = {NULL, "BROWSER_PROCESSES=0"};
    const char* had                = getenv("BROWSER_PROCESSES");
    char* saved                    = had ? strdup(had) : NULL;
    unsetenv("BROWSER_PROCESSES");
    for (size_t i = 0; i < ARRAY_LEN(env); i++) {
        browser_quit();
        browser_start((Start){.env = env[i]});
        go("~h~/r?body=<title>apart</title><p id=p>apart");
        CHECK((process_of(0) != 0) == (!i && pages_usual()));
        expect("p.innerText", "apart");
    }
    if (saved) {
        setenv("BROWSER_PROCESSES", saved, 1);
        free(saved);
    }
}

/**
 * A page that ends says so and can be loaded again; the browser and other sites go on.
 * @return (void)
 */
static void crash(void) {
    apart();
    go("~a~/r?body=<title>first</title><p id=p>first");
    ask("open ~b~/r?body=<title>second</title><p id=p>second");
    loaded();
    const long first = process_of(0), second = process_of(1);
    CHECK(first && second && first != second);
    js("window.kept = 7");
    CHECK(end_process(first));
    expect("kept", "7");
    CHECK(process_of(1) == second);
    ask("cmd %d", CMD_PREV_TAB);
    expect("document.body.innerText.includes('This page has crashed')", "true");
    CHECK(process_of(0) == 0);
    command(CMD_RELOAD);
    loaded();
    expect("p.innerText", "first");
    CHECK(process_of(0) && process_of(0) != first);
    see("title=\"first\"");
}

/**
 * The button on the page about a crash loads the page again, also one of many that end at once.
 * @return (void)
 */
static void again(void) {
    apart();
    go("~a~/r?body=<title>one</title><p id=p>one");
    ask("open ~a~/r?body=<title>two</title><p id=p>two");
    loaded();
    const long both = process_of(0);
    CHECK(both && process_of(1) == both);
    CHECK(end_process(both));
    expect("document.body.innerText.includes('This page has crashed')", "true");
    click("button, a");
    expect("window.p && p.innerText", "two");
    ask("cmd %d", CMD_PREV_TAB);
    expect("document.body.innerText.includes('This page has crashed')", "true");
}

/**
 * No header, type or address of a site brings its document into the browser itself.
 * @return (void)
 */
static void no_way_in(void) {
    static const struct {
        const char *path, *type;
    } pages[] = {
        {"/csp", "text/html\nContent-Security-Policy: sandbox allow-scripts"},
        {"/csp2", "text/html\nContent-Security-Policy: sandbox allow-scripts allow-same-origin"},
        {"/none", ""},
        {"/xhtml", "application/xhtml+xml"},
        {"/odd", "text/html; charset=utf-7"},
        {"/plain", "text/plain"},
        {"/json", "application/json"},
        {"/svg", "image/svg+xml"},
    };

    apart();
    for (size_t i = 0; i < ARRAY_LEN(pages); i++)
        serve(pages[i].path, pages[i].type,
              strstr(pages[i].path, "svg")
                  ? "<svg xmlns='http://www.w3.org/2000/svg'><circle r='9'/></svg>"
                  : "<html xmlns='http://www.w3.org/1999/xhtml'><body>there</body></html>");
    for (size_t i = 0; i < ARRAY_LEN(pages); i++) {
        go(text("~h~%s", pages[i].path));
        if (!process_of(0))
            fail("%s is in the browser", pages[i].path);
    }
}

/**
 * A page with a sandbox of its own has no origin in its process either.
 * @return (void)
 */
static void sandboxed(void) {
    apart();
    serve("/csp", "text/html\nContent-Security-Policy: sandbox allow-scripts",
          "<body><script>try { localStorage.x = 1; r = 'kept' } catch (e) { r = e.name }</script>");
    go("~h~/csp");
    expect("r + self.origin", "SecurityErrornull");
    CHECK(process_of(0));
    show("<iframe sandbox='allow-scripts allow-popups' srcdoc=\"<body style=height:90vh "
         "onclick='window.open(`~h~/r?body=<title>popup</title>`)'>\"></iframe>");
    click("iframe");
    see("title=\"popup\"");
    expect("self.origin", "null");
    CHECK(process_of(1) == process_of(0));
    serve("/csp2", "text/html\nContent-Security-Policy: sandbox allow-scripts allow-popups",
          "<a href='/r?body=<title>led</title>'>led</a>");
    go("~h~/csp2");
    expect("self.origin", "null");
    ask("hold cmd shift");
    click("a");
    ask("hold");
    see("title=\"led\"");
    expect("self.origin", "null");
}

/**
 * Pages made by scripts open in tabs, and going to them works.
 * @return (void)
 */
static void made_pages(void) {
    apart();
    show("<button id=b>x</button>");
    js("b.onclick = () => open(URL.createObjectURL(new Blob(['<title>made</title>made'], {type: "
       "'text/html'})))");
    click("#b");
    see("title=\"made\"");
    expect("document.body.innerText", "made");
    command(CMD_CLOSE_TAB);
    js("location = URL.createObjectURL(new Blob(['<title>went</title>went'], {type: "
       "'text/html'}))");
    see("title=\"went\"");
    expect("document.body.innerText", "went");
}

/**
 * After the history was erased, a page that makes entries of its own goes on from the one it is at.
 * @return (void)
 */
static void erased(void) {
    apart();
    show("<title>steps</title><input>");
    click("input");
    type("words");
    js("history.pushState(1, '', '#one'); history.pushState(2, '', '#two')");
    see("#two");
    command(CMD_CLEAR_HISTORY);
    answer("confirm", "", "OK");
    see("#two");
    expect("history.length", "1");
    js("history.pushState(3, '', '#three')");
    see("#three");
    command(CMD_BACK);
    see("#two\"");
    expect("location.hash + history.state", "#two2");
}

/**
 * Sound is decoded and played, though the page has neither decoders nor speakers: its time goes on,
 * and the sidebar says so.
 * @return (void)
 */
static void plays(void) {
    apart();
    show("<title>tone</title><button id=b>x</button>");
    js("b.onclick = () => { a = new AudioContext(); o = a.createOscillator(); "
       "o.connect(a.destination); o.start() }");
    click("#b");
    expect("a.state + (a.currentTime > 0.2)", "runningtrue");
    see("playing=2");
    CHECK(process_of(0));
    command(CMD_RELOAD);
    see("playing=0");
}

/**
 * Give the command for the reader and wait until the article alone is there.
 * @return (void)
 */
static void read_it(void) {
    command(CMD_READER);
    expect("location.href", "about:reader");
}

/**
 * The reader view of a page that is in a process: what it leaves out, its look, its links and
 * pictures, and the way back to the same place of the text.
 * @return (void)
 */
static void reader(void) {
    Buf b = {0};
    apart();
    buf_puts(&b,
             S("<!doctype html><title>The Lamp - Site</title><nav id=up><a href=/>Home</a></nav>"
               "<main><h1>The Lamp</h1><p><img id=i width=300 height=200 src=/dot.svg>"));
    for (int i = 0; i < 40; i++) {
        buf_printf(&b,
                   "<p id=p%d>The keeper climbed the stairs every evening, lit the lamp, and wrote "
                   "in the book what the weather had been, and which ships had passed. ",
                   i);
        buf_puts(&b, i == 1 ? S("See <a id=on href='~h~/r?body=<title>on</title>'>more</a>, <a "
                                "href='#up'>up</a> and <a href='file:///etc/hosts'>that</a>.")
                            : S("And so on."));
    }
    buf_puts(&b, S("</main><script>window.kept = 1</script>"));
    serve("/dot.svg", "image/svg+xml",
          "<svg xmlns='http://www.w3.org/2000/svg' width='300' height='200'><rect width='300' "
          "height='200' fill='#08f'/></svg>");
    buf_putc(&b, 0);
    serve("/lamp", "text/html", b.p);
    buf_free(&b);
    go("~h~/lamp");
    const long process = process_of(0);
    read_it();
    CHECK(process && process_of(0) == process);
    expect("document.querySelector('h1').textContent + document.querySelectorAll('nav,script')"
           ".length + typeof kept",
           "The Lamp0undefined");
    expect("document.images[0].naturalWidth", "300");
    CHECK(hits("/dot.svg") == 1);
    expect("document.links[document.links.length - 1].getAttribute('href')", "#up");
    expect("document.documentElement.className", "auto s2 serif");
    click(".to-sepia");
    expect("document.documentElement.className", "sepia s2 serif");
    expect_color(".bar", .5f, .9f, 0xf7f0e2);
    command(CMD_ZOOM_IN);
    expect("document.documentElement.className", "sepia s3 serif");
    js("document.querySelector('a[href$=theme3]').click()");
    js("document.querySelectorAll('article p')[30].scrollIntoView()");
    command(CMD_READER);
    expect("window.kept", "1");
    expect("p30.getBoundingClientRect().top > -400 && p30.getBoundingClientRect().top < "
           "innerHeight",
           "true");
    read_it();
    js("scrollTo(0, 0); document.querySelector('a[href=\"#up\"]').scrollIntoView({block: "
       "'center'})");
    click("a[href=\"#up\"]");
    expect("location.hash", "#up");
    CHECK(process_of(0) == process);
    read_it();
    js("document.querySelector('article a').scrollIntoView({block: 'center'})");
    click("article a");
    see("title=\"on\"");
    command(CMD_READER);
    expect("document.title", "on");
    ask("language de");
    go("~h~/lamp");
    CHECK(process_of(0));
    read_it();
    expect("document.querySelector('.to-dark').title", "Dunkel");
    expect("navigator.language", "en-US");
}

/**
 * A page whose process ends while the reader covers it says so.
 * @return (void)
 */
static void reader_gone(void) {
    apart();
    show(
        "<main><h1>Lamp</h1><script>for (let i = 0; i < 20; i++) document.write("
        "'<p>The keeper climbed the stairs every evening, lit the lamp, and wrote in the book what "
        "the weather had been, and which ships had passed since the morning.</p>')</script>");
    read_it();
    CHECK(end_process(process_of(0)));
    expect("document.body.innerText.includes('This page has crashed')", "true");
    command(CMD_RELOAD);
    expect("document.title", "t");
    read_it();
    go("~b~/r?body=<p>other");
    expect("document.body.innerText", "other");
}

/**
 * Count the red spelling marks in the right of the picture.
 * @return (int)
 */
static int spell_red(void) {
    const Surface* s = picture();
    int red          = 0;
    for (int y = 0; y < s->h; y++)
        for (int x = s->w / 3; x < s->w; x++) {
            const u32 c = s->px[y * s->stride + x];
            red += (c >> 16 & 255) > 180 && (c >> 8 & 255) < 130 && (c & 255) < 130;
        }
    return red;
}

/**
 * Tell whether this system has a checker that can mark a word.
 * @return (bool)
 */
static bool spell_ready(void) {
#if defined(__APPLE__)
    return true;
#elif defined(__linux__) && !defined(__ANDROID__)
    spell_linux_start();
    return spell_source != NULL;
#else
    return true;
#endif
}

/**
 * Misspelled words are marked where the user writes.
 * @return (void)
 */
static void spelling(void) {
    apart();
    show("<style>textarea{font:30px monospace;width:500px;height:100px;border:0;outline:0;"
         "caret-color:transparent}</style><textarea lang=en></textarea>");
    click("textarea");
    type("The house xqzzv ");
    if (!spell_ready()) {
        for (int i = 0; i <= 20; i++)
            rest(200);
        if (spell_red() > 20)
            fail("a word is marked");
        return;
    }
    for (int i = 0;; i++) {
        if (spell_red() > 20)
            break;
        if (i > 20)
            fail("no word is marked");
        rest(200);
    }
}

/**
 * A picture of all of a page has what lies far below; the selected text is found.
 * @return (void)
 */
static void whole(void) {
    Buf b = {0};
    apart();
    show("<style>body{margin:0}div{height:3000px;background:#0a0}p{margin:0;"
         "height:100px;background:#00f}</style><div>green word</div><p id=end></p>");
    command(CMD_PICTURE);
    press("Whole Page");
    press("Save");
    see_file("home/Downloads/t.png", "");
    CHECK(file_read(text("~dir~/home/Downloads/t.png"), &b));
    Image* im        = image_decode(buf_str(&b));
    const Surface* s = im && im->nframes ? im->frames[0].s : NULL;
    CHECK(s && s->h * 10 > s->w * 31 && s->h > 3000);
    CHECK((s->px[10 * s->stride + s->w - 10] & 0xffffff) == 0x00aa00);
    CHECK((s->px[(s->h - 10) * s->stride + 10] & 0xffffff) == 0x0000ff);
    image_free(im);
    buf_free(&b);
    js("getSelection().setBaseAndExtent(document.querySelector('div').firstChild, 6, "
       "document.querySelector('div').firstChild, 10)");
    command(CMD_FIND_SELECTION);
    see("find=1(1/1)");
}

/**
 * A page hears at once that its requests are over, also those that never go out, while nothing else
 * keeps the browser awake.
 * @return (void)
 */
static void ends_of_requests(void) {
    apart();
    serve("/small", "text/plain", "small");
    go("~h~/r?body=<title>t</title>");
    js("slow = ''; (async () => { let n = 0; for (let i = 0; i < 60; i++) { const at = "
       "performance.now(); try { n += (await (await fetch(i % 3 ? '/small' : "
       "'http://localhost:1/')).text()).length } catch { n++ } const ms = performance.now() - at; "
       "if (ms > 500) slow += i + ': ' + ms + ' ' } sum = n })()");
    expect("sum", "220");
    expect("slow", "");
}

/**
 * What a page throws when the selection is asked for is not looked for in it.
 * @return (void)
 */
static void no_selection(void) {
    static const char* const ways[] = {"", "getSelection = () => { throw 'word' }"};

    for (int i = 0; i < 4; i++) {
        if (i == 2)
            apart();
        show("word");
        js(ways[i % 2]);
        command(CMD_FIND_SELECTION);
        rest(100);
        see("find=0");
    }
}

/**
 * A page draws with the graphics chip, by way of the browser, also from a worker; what it draws is
 * on the screen and can be read.
 * @return (void)
 */
static void chip(void) {
    apart();
#if !defined(__APPLE__)
    return;
#endif
    show("<canvas id=c width=64 height=64></canvas><script>"
         "function draw(c, v) { const g = c.getContext(v, {preserveDrawingBuffer: true});"
         " if (!g) return 'none'; g.clearColor(1, .5, 0, 1); g.clear(g.COLOR_BUFFER_BIT);"
         " const p = new Uint8Array(4); g.readPixels(9, 9, 1, 1, g.RGBA, g.UNSIGNED_BYTE, p);"
         " return [...p].join('.') + g.getError() }"
         "</script>");
    expect("draw(document.getElementById('c'), 'webgl')", "255.128.0.2550");
    expect("draw(document.createElement('canvas'), 'webgl2')", "255.128.0.2550");
    js("{const w = new Worker(URL.createObjectURL(new Blob(['const draw = ' + draw + "
       "';postMessage(draw(new OffscreenCanvas(32, 32), \"webgl\"))'])));"
       "w.onmessage = e => { window.said = e.data }}");
    expect("window.said", "255.128.0.2550");
    CHECK(process_of(0));
}

/**
 * Back and Forward show pages as they were left, with their scripts and what was typed, within a
 * site, across sites, and after a process has ended not at all.
 * @return (void)
 */
static void back(void) {
    apart();
    go("~a~/r?body=<title>one</title><input id=i><p id=p>one<div style=height:3000px></div>");
    js("window.kept = 7; i.value = 'typed'; scrollTo(0, 500); log = []; window.name = 'n';"
       "for (const t of ['pagehide', 'pageshow']) addEventListener(t, e => log.push(t + "
       "e.persisted))");
    js("location = '~a~/r?body=<title>two</title><p id=p>two'");
    see("title=\"two\"");
    expect("p.innerText + name", "twon");
    js("window.kept = 8");
    command(CMD_BACK);
    see("title=\"one\"");
    expect("kept + i.value + scrollY + log", "7typed500pagehidetrue,pageshowtrue");
    CHECK(process_of(0));
    command(CMD_FORWARD);
    see("title=\"two\"");
    expect("kept", "8");
    go("~b~/r?body=<title>three</title><p id=p>three");
    CHECK(process_of(0));
    command(CMD_BACK);
    see("title=\"two\"");
    expect("kept + p.innerText", "8two");
    js("p.innerHTML = '<button id=b>press</button>'; b.onclick = () => p.textContent = 'works'");
    click("#b");
    expect("p.innerText", "works");
    const long process = process_of(0);
    go("~b~/r?body=<title>four</title><p id=p>four");
    CHECK(process_of(0) != process && end_process(process));
    rest(100);
    command(CMD_BACK);
    see("title=\"two\"");
    expect("typeof kept + p.innerText", "undefinedtwo");
}

/**
 * A page gets pictures and sound of a camera and a microphone after a yes, and the browser says so
 * as long as it has them.
 * @return (void)
 */
static void camera(void) {
    apart();
    show("<title>camera</title><video id=v autoplay muted width=320 height=240></video>"
         "<button id=b>x</button>");
    js("b.onclick = async () => { try { s = await navigator.mediaDevices.getUserMedia({video: "
       "true, audio: true}); v.srcObject = s; state = 'on' } catch (e) { state = e.name } }");
    click("#b");
    see_ask("ax", "Question of the site");
    rest(450);
    press("Allow");
    expect("window.state", "on");
    CHECK(process_of(0));
    expect("v.videoWidth > 0 && v.currentTime > 0.1", "true");
    js("k = document.createElement('canvas').getContext('2d')");
    expect("k.drawImage(v, 0, 0, 80, 60), [...k.getImageData(5, 5, 1, 1).data].map(x => x > "
           "200).join()",
           "true,true,true,true");
    js("a = new AudioContext(); n = a.createAnalyser(); a.createMediaStreamSource(s).connect(n); "
       "f = new Uint8Array(n.fftSize)");
    expect("n.getByteTimeDomainData(f), Math.max(...f) > 140", "true");
    js("navigator.mediaDevices.getUserMedia({video: {facingMode: 'environment', width: 1280, "
       "height: 720}}).then(x => { t = x.getVideoTracks()[0]; const g = t.getSettings(); got = "
       "[g.width, g.height, g.frameRate, g.facingMode, t.getCapabilities().width.max].join(); "
       "t.stop() }, e => got = e.name)");
    expect("window.got", "1280,720,15,environment,1280");
    see("recording=");
    js("s.getTracks().forEach(t => t.stop())");
    for (int i = 0; has(ask("state"), "recording="); i++) {
        if (i > 50)
            fail("the camera stays on");
        rest(50);
    }
}

/**
 * Two ends of a call find each other through the sockets of the browser, once the user has allowed
 * that, and not before.
 * @return (void)
 */
static void calls(void) {
    apart();
    show("<title>call</title><button id=b>x</button>");
    js("log = ''; b.onclick = async () => { const p = new RTCPeerConnection(), q = new "
       "RTCPeerConnection(); p.onicecandidate = e => q.addIceCandidate(e.candidate); "
       "q.onicecandidate = e => p.addIceCandidate(e.candidate); q.ondatachannel = e => { "
       "e.channel.onmessage = m => { log += m.data; e.channel.send('back') } }; const c = "
       "p.createDataChannel('c'); c.onmessage = m => { log += m.data }; c.onopen = () => "
       "c.send('there'); await p.setLocalDescription(); await "
       "q.setRemoteDescription(p.localDescription); await q.setLocalDescription(); await "
       "p.setRemoteDescription(q.localDescription) }");
    click("#b");
    see_ask("ax", "Question of the site");
    rest(450);
    expect("log", "");
    press("Allow");
    expect("log", "thereback");
    CHECK(process_of(0));
}

/**
 * A relay behind TLS whose certificate nobody vouches for is not used, and the process of the page,
 * which can neither read the roots of the system nor call it for its connections, goes on.
 * @return (void)
 */
static void relay_unknown(void) {
    apart();
    show("<title>relay</title><button id=b>x</button>");
    js("log = ''; b.onclick = async () => { const p = new RTCPeerConnection({iceServers: [{urls: "
       "'turns:localhost:' + new URL('~self~').port + '?transport=tcp', username: 'u', credential: "
       "'p'}], iceTransportPolicy: 'relay'}); p.onicecandidate = e => { log += e.candidate ? "
       "e.candidate.type : 'end' }; p.createDataChannel('c'); await p.setLocalDescription() }; 0");
    click("#b");
    see_ask("ax", "Question of the site");
    rest(450);
    press("Allow");
    expect("log", "end");
    CHECK(process_of(0));
}

/**
 * A page records what it draws, where the system can encode; the encoders are the browser's.
 * @return (void)
 */
static void records(void) {
    apart();
    show("<canvas id=c width=160 height=120></canvas><video id=v muted></video>");
    if (!has(js("String(MediaRecorder.isTypeSupported('video/webm;codecs=h264'))"), "true")) {
        expect("(() => { try { new MediaRecorder(c.captureStream(), {mimeType: "
               "'video/webm;codecs=h264'}); return 'made' } catch (e) { return e.name } })()",
               "NotSupportedError");
        return;
    }
    js("k = c.getContext('2d'); n = 0; setInterval(() => { k.fillStyle = n++ % 2 ? '#f00' : "
       "'#0a0'; k.fillRect(0, 0, 160, 120) }, 30); r = new MediaRecorder(c.captureStream(30)); "
       "parts = []; size = 0; r.ondataavailable = e => { parts.push(e.data); size += e.data.size "
       "}; "
       "r.onstop = () => { v.src = URL.createObjectURL(new Blob(parts, {type: r.mimeType})); "
       "v.play() }; r.start(); "
       "setTimeout(() => r.stop(), 700)");
    expect("r.state + (size > 500)", "inactivetrue");
    if (!has(js("v.canPlayType('video/webm;codecs=h264') || 'no'"), "no"))
        expect("v.videoWidth + 'x' + v.videoHeight + (v.currentTime > 0)", "160x120true");
    CHECK(process_of(0));
}

/**
 * A video goes into the small window above all others and back.
 * @return (void)
 */
static void small_window(void) {
    apart();
    show("<title>film</title><canvas id=c width=320 height=180></canvas><video id=v muted "
         "autoplay></video><button id=b>x</button>");
    js("k = c.getContext('2d'); n = 0; setInterval(() => { k.fillStyle = n++ % 2 ? '#f00' : "
       "'#0a0'; k.fillRect(0, 0, 320, 180) }, 30); v.srcObject = c.captureStream(30); b.onclick "
       "= () => v.requestPictureInPicture().then(() => said = 'in', e => said = e.name); "
       "v.onleavepictureinpicture = () => said = 'out'");
    expect("v.videoWidth", "320");
    click("#b");
    expect("window.said", "in");
    see("  pip 400x225");
    CHECK(process_of(0));
    js("document.exitPictureInPicture()");
    expect("window.said", "out");
    see("  pip 0x0");
}

/**
 * Count the pixels of a picture of the window that are green, as nothing of ours is.
 * @return (int)
 */
static int greens(void) {
    const Surface* s = picture();
    int n            = 0;
    for (int i = 0; i < s->w * s->h; i++) {
        const u32 px = s->px[i / s->w * s->stride + i % s->w];
        n += (px >> 8 & 255) > 180 && (px >> 16 & 255) < 90 && (px & 255) < 90;
    }
    return n;
}

/**
 * What moves is there, also beside another page and in a page that hangs; and so is the page that
 * comes after one that cannot rest.
 * @return (void)
 */
static void moving(void) {
    static const char* const box =
        "<style>i{position:absolute;left:20px;top:90px;width:100px;height:100px;background:#0c0}"
        "</style><i id=m></i><script>n=0;(go=()=>{m.style.transform=`translate(${n++%90}px,0)`;"
        "requestAnimationFrame(go)})()</script>";

    enum { GREEN = 100 * 100 };

    apart();
    show(box);
    CHECK(process_of(0));
    rest(600);
    const int all = greens();
    if (all < GREEN * 9 / 10)
        fail("%d green pixels", all);
    js("setTimeout(() => { const t = Date.now(); while (Date.now() - t < 3000); }, 0)");
    rest(500);
    CHECK(abs(greens() - all) < all / 20);
    show("<canvas id=c width=320 height=180></canvas><video id=v muted autoplay></video>"
         "<button id=b>x</button><script>k=c.getContext('2d');setInterval(()=>k.fillRect(0,0,9,9),"
         "30);v.srcObject=c.captureStream(30);b.onclick=()=>v.requestPictureInPicture()</script>");
    expect("v.videoWidth", "320");
    click("#b");
    see("  pip 400x225");
    show(box);
    rest(600);
    CHECK(abs(greens() - all) < all / 20);
}

/**
 * A service worker answers for its site after the browser was started again, without a network and
 * without a page of the site, from what it had put into a cache.
 * @return (void)
 */
static void worker_again(void) {
    apart();
    serve("/sw/sw.js", "text/javascript",
          "oninstall = e => e.waitUntil(caches.open('v1').then(c => c.addAll(['/sw/page', "
          "'/sw/kept']))); onfetch = e => e.respondWith(caches.match(e.request).then(r => r || "
          "fetch(e.request)))");
    serve("/sw/kept", "text/html", "<title>kept</title>kept page<script>n = 1</script>");
    serve("/sw/page", "text/html",
          "<title>page</title><script>navigator.serviceWorker.register('/sw/sw.js').then(() => "
          "navigator.serviceWorker.ready).then(r => { const w = r.active; const on = () => { if "
          "(w.state == 'activated') document.title = 'ready' }; w.onstatechange = on; on() "
          "})</script>");
    go("~h~/sw/page");
    expect("document.title", "ready");
    browser_quit();
    server_offline(true);
    browser_start((Start){.env = "BROWSER_PROCESSES=1"});
    go("~h~/sw/kept");
    expect("document.body.innerText + n", "kept page1");
    expect("!!navigator.serviceWorker.controller", "true");
    CHECK(process_of(0));
    server_offline(false);
    go("~h~/r?body=<title>net</title>through");
    expect("document.body.innerText", "through");
}

/**
 * What a screen reader finds in a page, and what it does there.
 * @return (void)
 */
static void read_aloud(void) {
    apart();
    show("<h1>Lamps</h1><button onclick='document.title = `pressed`'>Light it</button>"
         "<label>Name <input value=Ada></label><iframe srcdoc='<h2>Inside</h2>'></iframe>");
    CHECK(process_of(0));
    see_ask("ax", "Lamps");
    see_ask("ax", "Light it");
    see_ask("ax", "Ada");
    see_ask("ax", "Inside");
    ask("axpress Light it");
    see("title=\"pressed\"");
}

/**
 * What ends while a page waits for the user, or while others go on, ends alone: the process under a
 * question, the tab under it, and pages that leave, open and close each other all at once.
 * @return (void)
 */
static void at_bad_times(void) {
    apart();
    go("~a~/r?body=<title>one</title><p id=p>one");
    ask("open ~b~/r?body=<title>two</title><p id=p>two");
    loaded();
    const long process = process_of(1);
    js("setTimeout(() => confirm('stay?'))");
    see("ask confirm");
    CHECK(end_process(process));
    answer("confirm", "stay?", "OK");
    expect("document.body.innerText.includes('This page has crashed')", "true");
    command(CMD_RELOAD);
    loaded();
    js("setTimeout(() => { confirm('go?'); location = '~a~/r?body=<title>three</title>' })");
    see("ask confirm");
    command(CMD_CLOSE_TAB);
    answer("confirm", "go?", "OK");
    see("title=\"one\"");
    for (int i = 0; i < 12; i++) {
        ask("open ~%c~/r?body=<title>x</title><textarea></textarea><script>onpagehide = () => "
            "localStorage.x = 1; setInterval(() => { history.pushState(0, '', '%%23' + "
            "Math.random()"
            "); document.title += 1; fetch('/r').then(r => r.text()) })</script>",
            i % 2 ? 'a' : 'b');
        if (i % 3)
            loaded();
        if (i % 4 == 1)
            command(CMD_BACK);
        if (i % 4 == 2)
            command(CMD_RELOAD);
        if (i % 6 == 4)
            end_process(process_of(1));
        command(CMD_CLOSE_TAB);
    }
    see("title=\"one\"");
}

/**
 * What a page asks that has just been left is not shown over the one that came after it.
 * @return (void)
 */
static void old_questions(void) {
    apart();
    for (int i = 0; i < 12; i++) {
        show("<title>old</title><button id=b>b</button><script>b.onclick = () => setInterval(() => "
             "{ document.title += 1; alert('stay') }, 1)</script>");
        click("#b");
        answer("alert", "stay", "OK");
        see("ask alert \"stay\"");
        ask("mute");
        answer("alert", "stay", "OK");
        go(i % 2 ? "~h~/r?body=away" : "~a~/r?body=away");
        expect("document.body.innerText", "away");
        rest(20);
        if (has(ask("state"), "ask alert") || has(ask("state"), "title=\"old"))
            fail("the page before has a say: %s", ask("state"));
    }
}

/**
 * The developer tools look into a page where it is: it is not loaded again, keeps what it was in
 * the middle of, and goes on after the end of its process.
 * @return (void)
 */
static void tools(void) {
    apart();
    go("~a~/r?body=<title>looked at</title><p id=p>first");
    const long was = process_of(0);
    CHECK(was);
    js("kept = 7");
    command(CMD_INSPECT);
    see_ask("ax", "Elements");
    see_ask("ax", "first");
    CHECK(process_of(0) == was);
    expect("kept", "7");
    js("p.textContent = 'changed'");
    see_ask("ax", "changed");
    end_process(was);
    command(CMD_RELOAD);
    loaded();
    see_ask("ax", "first");
    command(CMD_INSPECT);
    go("~a~/r?body=<p id=p>next");
    expect("p.innerText", "next");
    CHECK(process_of(0));
}

/**
 * A page with many pictures has several of them decoded at once, and may ask for the processors.
 * @return (void)
 */
static void many_pictures(void) {
    apart();
    go("~a~/r?body=<title>pictures</title>");
    js("got = 0; (async () => {"
       "  const c = new OffscreenCanvas(480, 320), k = c.getContext('2d'), all = [];"
       "  for (let i = 0; i < 40; i++) {"
       "    for (let j = 0; j < 60; j++) {"
       "      k.fillStyle = `rgb(${i * 6},${j * 4},9)`;"
       "      k.fillRect(j * 8, i * 3, 9, 99);"
       "    }"
       "    all.push(await c.convertToBlob());"
       "  }"
       "  for (const b of all) {"
       "    const m = new Image;"
       "    m.onload = () => got += m.naturalWidth == 480;"
       "    m.src = URL.createObjectURL(b);"
       "    document.body.append(m);"
       "  }"
       "})(), 0");
    expect("got", "40");
    expect("navigator.hardwareConcurrency > 0", "true");
    CHECK(process_of(0));
}

/**
 * Dates of zones that the system has files for, on the page and on another thread.
 * @return (void)
 */
static void zones(void) {
    apart();
    go("~a~/r?body=<title>zones</title>");
    expect("new Date(0).toLocaleDateString('en', {timeZone: 'Pacific/Honolulu'})", "12/31/1969");
    expect("new Intl.DateTimeFormat('en').resolvedOptions().timeZone", "UTC");
    expect("Intl.supportedValuesOf('timeZone').filter("
           "z => !new Intl.DateTimeFormat('en', {timeZone: z}).format(0)).length",
           "0");
    js("got = ''; new Worker(URL.createObjectURL(new Blob([\"postMessage("
       "new Date(0).toLocaleDateString('en', {timeZone: 'America/New_York'}))\"])))"
       ".onmessage = e => got = e.data; 0");
    expect("got", "12/31/1969");
    CHECK(process_of(0));
}

/**
 * The pointer, a game controller, captions and a passkey come to a page in a process of its own.
 * @return (void)
 */
static void powers(void) {
    apart();
    serve("/words.vtt", "text/vtt", "WEBVTT\n\n00:00.000 --> 00:09.000\nHello there\n");
    show("<title>powers</title><button id=b>x</button><button id=c>y</button>"
         "<video id=v muted></video>");
    js("state = ''; document.onpointerlockchange = () => state = document.pointerLockElement ? "
       "'locked' : 'free'; document.onpointerlockerror = () => state = 'error'; "
       "b.onclick = () => document.body.requestPointerLock(); 0");
    ask("keywin 1");
    js("document.body.requestPointerLock(); 0");
    expect("state", "error");
    click("#b");
    expect("state", "locked");
    ask("key 53 esc");
    expect("state", "free");
    ask("pad 0 1 0.5 0");
    expect("(navigator.getGamepads()[0] || {buttons: [{}]}).buttons[0].pressed + ''", "true");
    ask("pad 0 -1 0 0");
    expect("navigator.getGamepads()[0] + ''", "null");
    js("t = document.createElement('track'); t.src = '/words.vtt'; t.kind = 'captions'; t.default "
       "= true; v.append(t); 0");
    expect("v.textTracks[0].cues && v.textTracks[0].cues.length ? "
           "v.textTracks[0].cues[0].text : ''",
           "Hello there");
    CHECK(process_of(0));
}

/**
 * A key of the user makes a passkey for a page in a process of its own, and signs with it.
 * @return (void)
 */
static void passkey(void) {
    apart();
    go("~h~/r?body=<title>key</title><button id=b>x</button><button id=c>y</button>");
    js("state = ''; some = n => crypto.getRandomValues(new Uint8Array(n)); b.onclick = async () => "
       "{ try { const r = await navigator.credentials.create({publicKey: {rp: {name: 'T'}, user: "
       "{id: some(8), name: 'me', displayName: 'Me'}, challenge: some(16), pubKeyCredParams: "
       "[{type: 'public-key', alg: -7}], authenticatorSelection: {authenticatorAttachment: "
       "'cross-platform'}}}); id = r.rawId; state = 'made' } catch (e) { state = e.name } }; "
       "c.onclick = async () => { try { const r = await navigator.credentials.get({publicKey: "
       "{challenge: some(16), allowCredentials: [{type: 'public-key', id}]}}); state = "
       "r.response.signature.byteLength > 60 } catch (e) { state = e.name } }; 0");
    ask("keywin 1");
    ask("softkey ctap21");
    click("#b");
    ask("touch 1");
    expect("state", "made");
    click("#c");
    ask("touch 1");
    expect("state + ''", "true");
    ask("softkey none");
    CHECK(process_of(0));
}

/**
 * What asks the system for something on its first use ends a process whose sandbox does not know
 * it: a page goes through much of what there is, and is still there.
 * @return (void)
 */
static void rare_calls(void) {
    apart();
    go("~h~/r?body=<title>rare</title><canvas id=c></canvas>");
    js("got = []; const wasm = new Uint8Array([0,97,115,109,1,0,0,0,1,4,1,96,0,0,3,2,1,0,7,5,1,1,"
       "102,0,0,10,5,1,3,0,0,11]); const work = s => new Promise((ok, no) => { const w = new "
       "Worker(URL.createObjectURL(new Blob([s]))); w.onmessage = e => ok(e.data); w.onerror = no "
       "}); const all = {"
       "trap: async () => { const {instance: i} = await WebAssembly.instantiate(wasm); try { "
       "i.exports.f() } catch (e) { return e.name } },"
       "grow: () => new WebAssembly.Memory({initial: 1, maximum: 5000}).grow(4000),"
       "deep: () => { const f = () => f() + 1; try { f() } catch (e) { return e.name } },"
       "deeper: () => work('const f = () => f() + 1; try { f() } catch (e) { postMessage(e.name) "
       "}'),"
       "keys: async () => (await crypto.subtle.generateKey({name: 'RSA-PSS', modulusLength: 2048, "
       "publicExponent: new Uint8Array([1, 0, 1]), hash: 'SHA-256'}, true, "
       "['sign'])).privateKey.type,"
       "curve: async () => (await crypto.subtle.generateKey({name: 'ECDH', namedCurve: 'P-256'}, "
       "true, ['deriveBits'])).publicKey.type,"
       "zip: async () => (await new Response(new Blob(['a'.repeat(9999)]).stream().pipeThrough(new "
       "CompressionStream('gzip'))).arrayBuffer()).byteLength < 200,"
       "off: async () => { const o = new OffscreenCanvas(60, 60), k = o.getContext('2d'); "
       "k.filter = 'blur(2px)'; k.fillRect(0, 0, 9, 9); return (await o.convertToBlob({type: "
       "'image/jpeg'})).size > 100 },"
       "png: () => c.toDataURL().length > 100,"
       "sound: async () => { const a = new OfflineAudioContext(2, 44100, 44100), o = "
       "a.createOscillator(); o.connect(a.destination); o.start(); return (await "
       "a.startRendering()).length },"
       "worklet: async () => { const a = new AudioContext(); await a.audioWorklet.addModule("
       "URL.createObjectURL(new Blob(['registerProcessor(\"p\", class extends "
       "AudioWorkletProcessor { process() { return false } })'], {type: 'text/javascript'}))); "
       "new AudioWorkletNode(a, 'p'); await a.close(); return a.state },"
       "store: async () => typeof (await navigator.storage.estimate()).usage,"
       "asks: async () => (await navigator.permissions.query({name: 'geolocation'})).state,"
       "words: () => [new Intl.Collator('sv').compare('z', 'ä'), new "
       "Intl.NumberFormat('de').format(1234.5), [...new Intl.Segmenter('th', {granularity: "
       "'word'}).segment('สวัสดีครับ')].length > 1].join(),"
       "lines: async () => (await new Promise(ok => { const s = new WebSocket('~ws~/ws/echo'); "
       "s.onopen = () => s.send('hi'); s.onmessage = e => ok(e.data) })),"
       "cores: () => navigator.hardwareConcurrency > 0,"
       "voices: () => typeof speechSynthesis}; (async () => { for (const k in all) { let v; try { "
       "v = await all[k]() } catch (e) { v = e.name } got.push(k + ' ' + v) } got.push('over') "
       "})(); 0");
    expect("got[got.length - 1]", "over");
    expect("got.join('; ')",
           "trap RuntimeError; grow 1; deep RangeError; deeper RangeError; keys private; curve "
           "public; zip true; off true; png true; sound 44100; worklet closed; store number; asks "
           "prompt; words -1,1.234,5,true; lines hi; cores true; voices undefined; over");
    CHECK(process_of(0));
}

static const Case cases[] = {
    RUN("on unless switched off", switched),
    RUN("a page ends", crash),
    RUN("the button on it", again),
    RUN("no way in", no_way_in),
    RUN("sandboxed document", sandboxed),
    RUN("made by scripts", made_pages),
    RUN("history erased", erased),
    RUN("sound", plays),
    RUN("reader", reader),
    RUN("reader over a page that ends", reader_gone),
    RUN("spelling", spelling),
    RUN("whole page, selection", whole),
    RUN("ends of requests", ends_of_requests),
    RUN("no selection", no_selection),
    RUN("graphics chip", chip),
    RUN("back as it was", back),
    RUN("camera and microphone", camera),
    RUN("service worker after a restart", worker_again),
    RUN("a call", calls),
    RUN("a call by an unknown relay", relay_unknown),
    RUN("recording", records),
    RUN("small window", small_window),
    RUN("moving boxes", moving),
    RUN("screen reader", read_aloud),
    RUN("developer tools", tools),
    RUN("many pictures", many_pictures),
    RUN("time zones", zones),
    RUN("pointer, controller, captions", powers),
    RUN("passkey", passkey),
    RUN("rare calls of the system", rare_calls),
    RUN("at bad times", at_bad_times),
    RUN("questions of a page that was left", old_questions),
};

SUITE_MAIN("processes", cases)
