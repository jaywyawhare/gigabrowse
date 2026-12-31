#include "engine.h"
#include "../test.h"
#include "server.h"
#include "../media/make.h"
#include "../media/standin.h"

static Route routes[] = {
    {"/page", "text/html",
     "<!doctype html><body style='margin:0'><video id=v controls width=400 height=300></video>"
     "<script>var log = []; const v = document.getElementById('v');"
     "for (const t of 'loadstart durationchange resize loadedmetadata loadeddata canplay "
     "canplaythrough play playing pause seeking seeked ended error volumechange emptied ratechange "
     "enterpictureinpicture leavepictureinpicture'.split(' ')) v.addEventListener(t, () => "
     "log.push(t)); const on = t => new Promise(r => v.addEventListener(t, r, {once: true}));"
     "function wav(s) { const n = 8000 * s, b = new DataView(new ArrayBuffer(44 + n)), "
     "t = (o, x) => { for (let i = 0; i < x.length; i++) b.setUint8(o + i, x.charCodeAt(i)) };"
     "t(0, 'RIFF'); b.setUint32(4, 36 + n, true); t(8, 'WAVEfmt '); b.setUint32(16, 16, true);"
     "b.setUint16(20, 1, true); b.setUint16(22, 1, true); b.setUint32(24, 8000, true);"
     "b.setUint32(28, 8000, true); b.setUint16(32, 1, true); b.setUint16(34, 8, true);"
     "t(36, 'data'); b.setUint32(40, n, true); return URL.createObjectURL(new Blob([b])) }"
     "</script>",
     0, 0, NULL, 0},
    {"/v.mp4", "video/mp4", "@binary", 0, 0, NULL, 0},
    {"/down.mp4", "video/mp4", "no", 0, 503, NULL, 0},
    {"/two.m3u8", "application/vnd.apple.mpegurl",
     "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2,\na.ts\n#EXTINF:2,\nb.ts\n#EXT-X-ENDLIST\n", 0, 0,
     NULL, 0},
    {"/one.m3u8", "application/vnd.apple.mpegurl",
     "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2,\nb.ts\n#EXT-X-ENDLIST\n", 0, 0, NULL, 0},
    {"/live.m3u8", "application/vnd.apple.mpegurl",
     "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\nb.ts\n", 0, 0, NULL, 0},
    {"/a.ts", "video/mp2t", "@binary", 0, 0, NULL, 0},
    {"/b.ts", "video/mp2t", "@binary", 0, 0, NULL, 0},
    {"/text.mp4", "video/mp4", "not a film", 0, 0, NULL, 0},
    {"/pieces.mp4", "video/mp4", "@binary", 0, 0, NULL, 0},
    {"/seg", "video/mp4", "@binary", 0, 0, "Access-Control-Allow-Origin: *\r\n", 0},
    {"/t.vtt", "text/vtt",
     "WEBVTT\n\n00:00.000 --> 00:00.500\nFirst\n\n00:00.500 --> 00:09.000\nSecond\n", 0, 0, NULL,
     0},
    {.path = NULL}};

#define PROOF_MS 1500

static Browser* B;
static int told, pictures, over;
static Element* small;

/**
 * PageHost.media: count.
 * @param ud (void*)
 * @return (void)
 */
static void h_media(void* ud) {
    UNUSED(ud);
    told++;
}

/**
 * PageHost.pip: note what the small window would show.
 * @param ud (void*)
 * @param e (Element*)
 * @param f (MediaFrame*)
 * @return (void)
 */
static void h_pip(void* ud, Element* e, MediaFrame* f) {
    UNUSED(ud);
    small = f ? e : NULL;
    if (f)
        pictures++;
    else
        over++;
}

/**
 * Open the page of the tests in a new tab.
 * @return (Page*)
 */
static Page* fresh(void) {
    Page* p = page_new(B, &(PageHost){.media = h_media, .pip = h_pip}, 600, 400, 1);
    Buf u   = {0};
    buf_printf(&u, "http://localhost:%d/page", srv_port);
    page_navigate(p, buf_str(&u));
    CHECK(page_run(p, 8000));
    buf_free(&u);
    return p;
}

/**
 * Evaluate a script and return its result as text; valid until the next call.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str ev(Page* p, const char* js) {
    static Buf b;
    b.n = 0;
    page_eval(p, str_c(js), &b);
    return buf_str(&b);
}

/**
 * Run the body of an async function in a page and return what it returned, or the error's name.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str later(Page* p, const char* js) {
    static u32 px[600 * 400];
    Surface s = {.px = px, .w = 600, .h = 400, .stride = 600};
    Buf b     = {0};
    buf_printf(&b,
               "window.res = 'pending'; (async () => { %s })().then(v => { res = String(v) }, e => "
               "{ res = e.name }); 1",
               js);
    buf_putc(&b, 0);
    ev(p, b.p);
    buf_free(&b);
    const f64 end = now_ms() + 30000;
    do {
        page_run(p, 20);
        if (page_needs_paint(p))
            page_paint(p, &s);
    } while (str_eq(ev(p, "res"), S("pending")) && now_ms() < end);
    return ev(p, "res");
}

/**
 * Compare a result with what is expected, and show it when it differs.
 * @param got (Str)
 * @param want (const char*)
 * @return (bool)
 */
static bool is(Str got, const char* want) {
    if (str_eq(got, str_c(want)))
        return true;
    printf("  got  " STR_FMT "\n  want %s\n", STR_ARG(got), want);
    return false;
}

/**
 * Loading, playing to the end and seeking, with the events in their order.
 * @return (void)
 */
static void test_events(void) {
    Page* p = fresh();
    CHECK(is(later(p, "v.src = '/v.mp4'; await on('canplaythrough'); return log.join()"),
             "loadstart,durationchange,resize,loadedmetadata,loadeddata,canplay,canplaythrough"));
    CHECK(is(ev(p, "[v.duration, v.videoWidth, v.videoHeight, v.readyState, v.paused, "
                   "v.networkState, v.seekable.end(0), v.buffered.end(0)].join()"),
             "2,320,240,4,true,1,2,2"));
    CHECK(is(later(p, "log = []; v.currentTime = 1; const a = v.seeking; await on('seeked');"
                      "return [a, v.currentTime, log].join()"),
             "true,1,seeking,seeked"));
    CHECK(is(later(p, "log = []; v.muted = true; v.playbackRate = 4; await v.play(); await "
                      "on('ended'); return [v.ended, v.paused, v.currentTime, log].join()"),
             "true,true,2,volumechange,ratechange,play,playing,pause,ended"));
    CHECK(is(later(p, "let n = 0; v.playbackRate = 1; v.requestVideoFrameCallback((t, m) => { n = "
                      "m.width + 'x' + m.height + ' ' + (m.mediaTime < 1) }); v.play(); await "
                      "on('timeupdate'); await new Promise(r => setTimeout(r, 200)); v.pause(); "
                      "return n"),
             "320x240 true"));
    CHECK(
        is(later(p, "const c = document.createElement('canvas'); c.width = 8; c.height = 6; const "
                    "x = c.getContext('2d'); x.drawImage(v, 0, 0); "
                    "return x.getImageData(0, 0, 1, 1).data.length"),
           "4"));
    CHECK(
        is(later(p, "log = []; v.src = '/none.mp4'; await on('error'); return v.error.code + ' ' + "
                    "v.networkState"),
           "4 3"));
    page_free(p);
}

/**
 * A video that failed is offered again at the second where it stopped, also after a try that
 * could not load it.
 * @return (void)
 */
static void test_retry(void) {
    Buf longer   = {0};
    Str whole    = srv_binary;
    MouseInfo at = {.x = 200, .y = 100, .detail = 1};
    AvInfo in;
    make_file(&longer, MAKE_MP4, 500);
    srv_binary = buf_str(&longer);
    Page* p    = fresh();
    CHECK(is(later(p, "v.muted = true; v.src = '/v.mp4'; await on('canplaythrough'); "
                      "v.currentTime = 1; await on('seeked'); return 1"),
             "1"));
    Element* e = doc_by_id(page_document(p), ATOM("v"));
    __atomic_store_n(&broken, 1, __ATOMIC_SEQ_CST);
    CHECK(is(later(p, "v.play(); await on('error'); return v.error.code"), "3"));
    CHECK(web_av_info(e, &in) && in.again && in.time >= 1);
    __atomic_store_n(&broken, 0, __ATOMIC_SEQ_CST);
    srv_binary = S("nothing");
    page_mouse_button(p, &at, true);
    page_mouse_button(p, &at, false);
    CHECK(is(later(p, "await on('error'); return v.error.code"), "4"));
    CHECK(web_av_info(e, &in) && in.again && in.time >= 1);
    srv_binary = buf_str(&longer);
    page_mouse_button(p, &at, true);
    page_mouse_button(p, &at, false);
    CHECK(is(later(p, "await on('playing'); return !v.error && v.currentTime >= 1"), "true"));
    page_free(p);
    srv_binary = whole;
    buf_free(&longer);
}

/**
 * Click the player of the page.
 * @param p (Page*)
 * @return (void)
 */
static void click(Page* p) {
    MouseInfo at = {.x = 200, .y = 100, .detail = 1};
    page_mouse_button(p, &at, true);
    page_mouse_button(p, &at, false);
}

/**
 * Answer a path of the test server with a status from now on.
 * @param path (const char*)
 * @param status (int) 0: as usual
 * @return (void)
 */
static void answer_with(const char* path, int status) {
    for (Route* r = routes; r->path; r++)
        if (!strcmp(r->path, path))
            __atomic_store_n(&r->status, status, __ATOMIC_SEQ_CST);
}

/**
 * A video whose <source> children could not be fetched is offered again.
 * @return (void)
 */
static void test_retry_sources(void) {
    Page* p = fresh();
    AvInfo in;
    CHECK(
        is(later(p, "v.muted = true; v.innerHTML = '<source src=/text.mp4><source src=/text.mp4>';"
                    "await new Promise(r => v.lastChild.onerror = r); return v.networkState"),
           "3"));
    Element* e = doc_by_id(page_document(p), ATOM("v"));
    CHECK(web_av_info(e, &in) && in.failed && !in.again);
    page_free(p);
    p = fresh();
    answer_with("/v.mp4", 503);
    CHECK(is(later(p, "v.muted = true; v.innerHTML = '<source src=/v.mp4><source src=/text.mp4>';"
                      "v.play(); await new Promise(r => v.lastChild.onerror = r); return "
                      "v.networkState"),
             "3"));
    e = doc_by_id(page_document(p), ATOM("v"));
    CHECK(web_av_info(e, &in) && in.failed && in.again);
    answer_with("/v.mp4", 0);
    click(p);
    CHECK(is(later(p, "await on('playing'); return v.currentSrc.endsWith('/v.mp4')"), "true"));
    page_free(p);
}

/**
 * A stream whose segment does not come is asked for again, then fails and is offered again.
 * @return (void)
 */
static void test_retry_stream(void) {
    Buf part        = {0};
    const Str whole = srv_binary;
    AvInfo in;
    make_file(&part, MAKE_TS, 50);
    srv_binary = buf_str(&part);
    answer_with("/b.ts", 503);
    static const char* const cases[][3] = {
        {"v.src = '/one.m3u8'; await on('error')", "4", "playing"},
        {"v.innerHTML = '<source src=/one.m3u8>'; await new Promise(r => v.firstChild.onerror = r)",
         "none", "playing"},
        {"v.src = '/live.m3u8'; await on('error')", "4", "loadedmetadata"},
        {"v.src = '/two.m3u8'; await on('error')", "2", "playing"},
    };
    for (size_t i = 0; i < 4; i++) {
        Page* p = fresh();
        Buf js  = {0};
        buf_printf(&js, "v.muted = true; %s; return v.error ? v.error.code : 'none'", cases[i][0]);
        buf_putc(&js, 0);
        const int before = __atomic_load_n(&srv_hits, __ATOMIC_SEQ_CST);
        CHECK(is(later(p, js.p), cases[i][1]));
        CHECK(__atomic_load_n(&srv_hits, __ATOMIC_SEQ_CST) - before >= 6);
        Element* e = doc_by_id(page_document(p), ATOM("v"));
        CHECK(web_av_info(e, &in) && in.failed && in.again);
        answer_with("/b.ts", 0);
        click(p);
        js.n = 0;
        buf_printf(&js, "await on('%s'); return !v.error", cases[i][2]);
        buf_putc(&js, 0);
        CHECK(is(later(p, js.p), "true"));
        answer_with("/b.ts", 503);
        buf_free(&js);
        page_free(p);
    }
    answer_with("/b.ts", 0);
    srv_binary = whole;
    buf_free(&part);
}

/**
 * A live stream starts at what its playlist lists.
 * @return (void)
 */
static void test_live_stream(void) {
    Buf part        = {0};
    const Str whole = srv_binary;
    make_file(&part, MAKE_TS, 50);
    srv_binary = buf_str(&part);
    Page* p    = fresh();
    CHECK(is(later(p, "v.muted = true; v.src = '/live.m3u8'; await on('loadedmetadata'); return "
                      "v.duration"),
             "Infinity"));
    page_free(p);
    srv_binary = whole;
    buf_free(&part);
}

/**
 * A silent video is what a tab plays when nothing is heard, and pieces without a stated length
 * are no live stream.
 * @return (void)
 */
static void test_silent_and_pieces(void) {
    Page* p = fresh();
    AvInfo in;
    Element* e = NULL;
    CHECK(is(later(p, "v.muted = true; v.loop = true; v.src = '/v.mp4'; await v.play(); return 1"),
             "1"));
    CHECK(page_media_info(p, &in, &e) && e && in.may_pip && !av_heard(&in));
    page_free(p);
    Buf frag  = {0};
    Str whole = srv_binary;
    make_file(&frag, MAKE_FRAG, 5);
    for (Route* r = routes; r->path; r++)
        if (!strcmp(r->path, "/pieces.mp4"))
            r->split = -(int)frag.n;
    frag.n = 0;
    make_file(&frag, MAKE_FRAG, 50);
    srv_binary = buf_str(&frag);
    p          = fresh();
    CHECK(is(later(p, "v.src = '/pieces.mp4'; await on('loadedmetadata'); return v.duration"),
             "Infinity"));
    CHECK(web_av_info(doc_by_id(page_document(p), ATOM("v")), &in) && !in.live);
    CHECK(is(later(p,
                   "const m = new MediaSource(); v.src = URL.createObjectURL(m); await new "
                   "Promise(r => m.onsourceopen = r); m.duration = Infinity; const s = "
                   "m.addSourceBuffer('video/mp4; codecs=\"avc1.42E01E\"'); const x = await (await "
                   "fetch('/pieces.mp4')).arrayBuffer(); s.appendBuffer(x); await "
                   "on('loadedmetadata'); return v.duration"),
             "Infinity"));
    CHECK(web_av_info(doc_by_id(page_document(p), ATOM("v")), &in) && in.live);
    page_free(p);
    srv_binary = whole;
    buf_free(&frag);
}

/**
 * The keys for the next and the previous title reach what the page has asked to be told.
 * @return (void)
 */
static void test_keys(void) {
    Page* p = fresh();
    CHECK(is(later(p, "window.got = []; for (const a of ['nexttrack', 'previoustrack']) "
                      "navigator.mediaSession.setActionHandler(a, d => got.push(d.action)); "
                      "v.muted = true; v.loop = true; v.src = '/v.mp4'; await v.play(); return 1"),
             "1"));
    page_media_do(p, AV_NEXT, 0);
    page_media_do(p, AV_PREVIOUS, 0);
    CHECK(is(later(p, "await new Promise(r => setTimeout(r, 50)); return got.join()"),
             "nexttrack,previoustrack"));
    page_free(p);
}

/**
 * What could not be fetched at all can be tried again, what is no film cannot.
 * @return (void)
 */
static void test_unreached(void) {
    Page* p = fresh();
    AvInfo in;
    CHECK(
        is(later(p, "v.src = '/down.mp4'; await on('error'); log = []; return v.error.code"), "4"));
    Element* e = doc_by_id(page_document(p), ATOM("v"));
    CHECK(web_av_info(e, &in) && in.failed && in.again);
    web_av_do(e, AV_TOGGLE, 0);
    CHECK(is(later(p, "await on('error'); return log.includes('loadstart')"), "true"));
    CHECK(is(later(p, "v.src = '/text.mp4'; await on('error'); return v.error.code"), "4"));
    CHECK(web_av_info(e, &in) && in.failed && !in.again);
    page_free(p);
}

/**
 * A WebM file that states no length is not called live.
 * @return (void)
 */
static void test_unsaid_webm(void) {
    const Str whole = srv_binary;
    Buf film        = {0};
    make_file(&film, MAKE_MKV, 25);
    bool cut = false;
    for (size_t i = 0; !cut && i + 10 <= film.n; i++)
        if (!memcmp(film.p + i, "\x44\x89\x10\0\0\x04", 6)) {
            memcpy(film.p + i, "\xec\x10\0\0\x05\0\0\0\0\0", 10);
            cut = true;
        }
    CHECK(cut);
    srv_binary = buf_str(&film);
    Page* p    = fresh();
    AvInfo in;
    CHECK(is(later(p, "v.muted = true; v.preload = 'metadata'; v.src = '/v.mp4'; await "
                      "on('loadedmetadata'); return v.duration"),
             "Infinity"));
    CHECK(web_av_info(doc_by_id(page_document(p), ATOM("v")), &in) && !in.live);
    page_free(p);
    srv_binary = whole;
    buf_free(&film);
}

/**
 * A media key runs what the page has set for it, and moves the player only where it has set
 * nothing.
 * @return (void)
 */
static void test_system_keys(void) {
    Page* p = fresh();
    page_mouse_button(p, &(MouseInfo){.x = 500, .y = 350, .detail = 1}, true);
    page_mouse_button(p, &(MouseInfo){.x = 500, .y = 350, .detail = 1}, false);
    CHECK(is(later(p, "window.got = []; v.src = wav(30); await v.play(); return 1"), "1"));
    page_media_do(p, (AvDo)(AV_PAUSE | AV_BY_KEY), 0);
    CHECK(is(later(p, "return v.paused"), "true"));
    page_media_do(p, (AvDo)(AV_TOGGLE | AV_BY_KEY), 0);
    CHECK(is(later(p, "return v.paused"), "false"));
    page_media_do(p, (AvDo)(AV_STOP | AV_BY_KEY), 0);
    CHECK(is(later(p,
                   "for (const a of ['play', 'pause', 'stop', 'seekbackward', 'seekforward', "
                   "'seekto']) navigator.mediaSession.setActionHandler(a, d => got.push([d.action, "
                   "d.seekOffset, d.seekTime].join(':'))); return v.paused"),
             "true"));

    const struct {
        AvDo what;
        f64 v;
    } keys[] = {{AV_PLAY, 0},   {AV_TOGGLE, 0}, {AV_PAUSE, 0},  {AV_STOP, 0},
                {AV_SKIP, -10}, {AV_SKIP, 15},  {AV_SEEK, 0.25}};

    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        page_media_do(p, (AvDo)(keys[i].what | AV_BY_KEY), keys[i].v);
    CHECK(is(later(p, "return v.paused + ' ' + got.join()"),
             "true play::,play::,pause::,stop::,seekbackward:10:,seekforward:15:,seekto::0.25"));
    page_media_do(p, AV_PLAY, 0);
    CHECK(is(later(p, "return v.paused + ' ' + got.length"), "false 7"));
    CHECK(is(later(p, "navigator.mediaSession.setActionHandler('play', null); "
                      "navigator.mediaSession.playbackState = 'paused'; got = []; return 1"),
             "1"));
    page_media_do(p, (AvDo)(AV_TOGGLE | AV_BY_KEY), 0);
    CHECK(is(later(p, "return v.paused + ' ' + got.length"), "false 0"));
    CHECK(is(later(p, "v.pause(); return v.paused"), "true"));
    page_media_do(p, (AvDo)(AV_TOGGLE | AV_BY_KEY), 0);
    CHECK(is(later(p, "return v.paused + ' ' + got.length"), "false 0"));
    CHECK(is(later(p, "navigator.mediaSession.playbackState = 'playing'; return 1"), "1"));
    page_media_do(p, (AvDo)(AV_TOGGLE | AV_BY_KEY), 0);
    CHECK(is(later(p, "return v.paused + ' ' + got.join()"), "false pause::"));
    CHECK(is(later(p, "navigator.mediaSession.setActionHandler('pause', null); "
                      "navigator.mediaSession.setActionHandler('play', () => got.push('play')); "
                      "got = []; return 1"),
             "1"));
    page_media_do(p, (AvDo)(AV_TOGGLE | AV_BY_KEY), 0);
    CHECK(is(later(p, "return v.paused + ' ' + got.length"), "true 0"));
    page_media_do(p, AV_VOLUME, 0.4);
    page_media_do(p, AV_RATE, 1.5);
    page_media_do(p, AV_LOOP, 1);
    CHECK(is(later(p, "return [v.volume, v.playbackRate, v.loop].join()"), "0.4,1.5,true"));
    page_media_do(p, AV_RATE, 0);
    CHECK(is(later(p, "return v.paused + ' ' + v.playbackRate"), "true 1.5"));
    page_free(p);
}

/**
 * A tab that is out of sight and heard keeps the pace of the timers of its frames and workers.
 * @return (void)
 */
static void test_pace(void) {
    Page* p = fresh();
    page_mouse_button(p, &(MouseInfo){.x = 500, .y = 350, .detail = 1}, true);
    page_mouse_button(p, &(MouseInfo){.x = 500, .y = 350, .detail = 1}, false);
    CHECK(
        is(later(p, "const f = document.createElement('iframe'); f.srcdoc = '<script>var n = 0; "
                    "setInterval(() => n++, 20)</' + 'script>'; document.body.append(f); "
                    "window.f = f; window.w = 0; new Worker(URL.createObjectURL(new Blob("
                    "['setInterval(() => postMessage(1), 20)']))).onmessage = () => w++; "
                    "v.src = wav(30); await v.play(); await new Promise(r => setTimeout(r, 300)); "
                    "return 1"),
           "1"));
    const char* count = "const a = f.contentWindow.n, b = w; await new Promise(r => "
                        "setTimeout(r, 1500)); return [f.contentWindow.n - a > 15, w - b > 15]"
                        ".join()";
    page_show(p, false);
    CHECK(page_media_live(p));
    CHECK(is(later(p, count), "true,true"));
    CHECK(is(later(p, "v.pause(); return 1"), "1"));
    CHECK(is(later(p, count), "false,true"));
    page_free(p);
}

/**
 * Sound needs the user; what is muted does not.
 * @return (void)
 */
static void test_autoplay(void) {
    Page* p = fresh();
    CHECK(is(later(p, "v.src = wav(30); await v.play()"), "NotAllowedError"));
    CHECK(is(later(p, "v.muted = true; await v.play(); return v.paused"), "false"));
    CHECK(is(later(p, "v.muted = false; return v.paused"), "true"));
    CHECK(!page_media_live(p));
    CHECK(is(later(p, "return document.createElement('video').autoplay + ' ' + "
                      "new Audio().preload"),
             "false auto"));
    page_mouse_button(p, &(MouseInfo){.x = 500, .y = 350, .detail = 1}, true);
    page_mouse_button(p, &(MouseInfo){.x = 500, .y = 350, .detail = 1}, false);
    CHECK(is(later(p, "await v.play(); return v.paused"), "false"));
    CHECK(page_media_live(p) && page_media(p, NULL) && !page_may_sleep(p) == !page_may_sleep(p));
    CHECK(told > 0);
    page_free(p);
}

/**
 * Media Source Extensions: appending in parts, the end, and changes of the duration.
 * @return (void)
 */
static void test_source(void) {
    Buf b     = {0};
    Str whole = srv_binary;
    make_file(&b, MAKE_FRAG, 50);
    srv_binary = buf_str(&b);
    Page* p    = fresh();
    CHECK(is(later(p, "const m = new MediaSource(); v.src = URL.createObjectURL(m); await new "
                      "Promise(r => m.onsourceopen = r); const s = m.addSourceBuffer('video/mp4; "
                      "codecs=\"avc1.42E01E\"'); const d = await (await "
                      "fetch('/v.mp4')).arrayBuffer(); const add = x => new Promise(r => { "
                      "s.addEventListener('updateend', r, {once: true}); s.appendBuffer(x) });"
                      "const k = d.byteLength >> 1; await add(d.slice(0, k)); const half = "
                      "s.buffered.end(0); await add(d.slice(k)); m.endOfStream(); window.m = m;"
                      "return [half < 2, s.buffered.length, s.buffered.end(0).toFixed(2), "
                      "m.readyState, v.duration.toFixed(2)].join()"),
             "true,1,2.00,ended,2.00"));
    CHECK(is(later(p, "v.muted = true; v.currentTime = 1.8; v.play(); await on('ended'); return "
                      "v.currentTime.toFixed(1)"),
             "2.0"));
    CHECK(is(ev(p, "try { m.addSourceBuffer('video/mp4; codecs=\"nix\"') } catch (e) { e.name }"),
             "NotSupportedError"));
    CHECK(is(ev(p, "[MediaSource.isTypeSupported('video/mp4; codecs=\"avc1.42E01E\"'), "
                   "MediaSource.isTypeSupported('video/mp4; codecs=\"nix\"'), "
                   "MediaSource.isTypeSupported('')].join()"),
             "true,false,false"));
    page_free(p);
    srv_binary = whole;
    buf_free(&b);
}

/**
 * Captions of a <track>, and what players and our controls see of them.
 * @return (void)
 */
static void test_captions(void) {
    Page* p = fresh();
    AvInfo in;
    CHECK(is(later(p, "v.innerHTML = '<track kind=captions src=/t.vtt default>'; v.src = '/v.mp4';"
                      "await on('canplaythrough'); const t = v.textTracks[0]; while (!t.cues || "
                      "!t.cues.length) await new Promise(r => setTimeout(r, 20)); v.currentTime = "
                      "1; await on('seeked'); await new Promise(r => setTimeout(r, 50)); return "
                      "[t.mode, t.cues.length, t.activeCues[0].text].join()"),
             "showing,2,Second"));
    Element* e = doc_by_id(page_document(p), ATOM("v"));
    CHECK(e && web_av_info(e, &in) && in.captions == 2);
    web_av_do(e, AV_CAPTIONS, -1);
    CHECK(web_av_info(e, &in) && in.captions == 1);
    page_free(p);
}

/**
 * Picture in picture: only by the user, one at a time, over when the element goes away.
 * @return (void)
 */
static void test_pip(void) {
    Page* p = fresh();
    CHECK(is(later(p, "v.muted = true; v.src = '/v.mp4'; await on('canplaythrough'); await "
                      "v.requestPictureInPicture()"),
             "NotAllowedError"));
    page_key(p, &(KeyInfo){.key = S("a"), .code = S("KeyA")}, true);
    page_key(p, &(KeyInfo){.key = S("a"), .code = S("KeyA")}, false);
    pictures = over = 0;
    CHECK(is(later(p, "const w = await v.requestPictureInPicture(); return w.width + ' ' + "
                      "(document.pictureInPictureElement === v) + ' ' + "
                      "document.pictureInPictureEnabled"),
             "360 true true"));
    CHECK(pictures > 0 && small);
    CHECK(page_media_live(p));
    CHECK(is(
        later(p, "log = []; v.remove(); await new Promise(r => setTimeout(r, 400)); return "
                 "document.pictureInPictureElement + ' ' + log.includes('leavepictureinpicture')"),
        "null true"));
    CHECK(over == 1 && !small);
    page_free(p);
}

/**
 * A video that moved to the document of a frame goes with it, also out of the small window, and
 * what a script still has of it does no harm.
 * @return (void)
 */
static void test_moved(void) {
    Page* p = fresh();
    CHECK(is(
        later(p,
              "v.muted = true; v.loop = true; v.src = '/v.mp4'; const f = document."
              "createElement('iframe'); document.body.append(f); f.contentDocument.body.append(v);"
              "await on('canplaythrough'); v.play(); await on('playing'); return "
              "v.ownerDocument === f.contentDocument"),
        "true"));
    Element* e = NULL;
    Page* in   = page_frame(p, 0);
    for (Node* n = &page_document(in)->n; n && !e; n = node_next(n, &page_document(in)->n))
        e = el_is(n, T_video) ? (Element*)n : NULL;
    pictures = over = 0;
    CHECK(e);
    web_av_do(e, AV_PIP, 1);
    CHECK(is(later(p, "await new Promise(r => setTimeout(r, 100)); return 1"), "1"));
    CHECK(pictures > 0 && small == e);
    CHECK(is(later(p, "document.querySelector('iframe').remove(); await new Promise(r => "
                      "setTimeout(r, 50)); return 1"),
             "1"));
    js_gc(browser_runtime(B));
    CHECK(over == 1 && !small && !page_media_live(p));
    CHECK(is(later(p, "try { v.play(); v.src = '' } catch (x) {} return 1"), "1"));
    js_gc(browser_runtime(B));
    page_run(p, 50);
    page_free(p);
}

/**
 * Our controls: the button, the slider, the keyboard; the page learns nothing of the clicks.
 * @return (void)
 */
static void test_controls(void) {
    Page* p         = fresh();
    MouseInfo at    = {.x = 22, .y = 280, .detail = 1};
    KeyInfo space   = {.key = S(" "), .code = S("Space")};
    const char* set = "v.src = '/v.mp4'; v.loop = true; window.clicks = 0; v.onclick = () => "
                      "clicks++; await on('canplaythrough'); return 1";
    CHECK(is(later(p, set), "1"));
    page_mouse_move(p, &at);
    page_mouse_button(p, &at, true);
    page_mouse_button(p, &at, false);
    CHECK(is(ev(p, "v.paused + ' ' + clicks"), "false 0"));
    page_key(p, &space, true);
    page_insert_text(p, S(" "), false);
    page_key(p, &space, false);
    CHECK(is(ev(p, "v.paused + ' ' + (document.activeElement === v) + ' ' + scrollY"),
             "true true 0"));
    at.x = 220;
    page_mouse_button(p, &at, true);
    page_mouse_button(p, &at, false);
    CHECK(is(later(p, "await on('seeked'); return v.currentTime > .4 && v.currentTime < 1.9"),
             "true"));
    page_free(p);
}

/**
 * Refuse a piece whose proof is too old, or that does not say which page asks (srv_seen).
 * @param head (const char*)
 * @return (void)
 */
static void proof_seen(const char* head) {
    const char* pot = strncmp(head, "POST /seg?pot=", 14) ? NULL : head + 14;
    if (!pot)
        return;
    const bool fresh_proof = wall_ms() - strtod(pot, NULL) < PROOF_MS;
    const bool named       = strstr(head, "\r\nOrigin: http://localhost:") != NULL;
    Route* r               = routes;
    while (strcmp(r->path, "/seg"))
        r++;
    r->status = fresh_proof && named ? 200 : 403;
}

/**
 * A player as the streaming sites have them: it posts for one piece after another from another
 * host, reads each as a stream while the film plays, and renews its proof on a timer.
 * @return (void)
 */
static void test_proof(void) {
    Buf b     = {0};
    Str whole = srv_binary;
    make_file(&b, MAKE_FRAG, 50);
    srv_binary = buf_str(&b);
    srv_seen   = proof_seen;
    Page* p    = fresh();
    ev(p, "window.play = async renew => { let pot = Date.now(); const t = renew && "
          "setInterval(() => pot = Date.now(), 200); const m = new MediaSource(); v.muted = true;"
          "v.src = URL.createObjectURL(m); await new Promise(r => m.onsourceopen = r); const s = "
          "m.addSourceBuffer('video/mp4; codecs=\"avc1.42E01E\"'); v.play(); let i = 0, status = "
          "200; for (; i < 10; i++) { const r = await fetch('http://127.0.0.1:' + location.port + "
          "'/seg?pot=' + pot, {method: 'POST', body: new Uint8Array([i])}); status = r.status; "
          "if (!r.ok) break; const got = [], rd = r.body.getReader(); for (let x; !(x = await "
          "rd.read()).done;) got.push(x.value); const d = new Uint8Array(await new "
          "Blob(got).arrayBuffer()), k = Math.ceil(d.length / 10); await new Promise(n => { "
          "s.addEventListener('updateend', n, {once: true}); s.appendBuffer(d.slice(i * k, (i + "
          "1) * k)) }); await new Promise(n => setTimeout(n, 250)) } clearInterval(t); return "
          "[status, i < 10, s.buffered.length ? s.buffered.end(0).toFixed(1) : 0] }; 1");
    CHECK(is(later(p, "return (await play(true)).join()"), "200,false,2.0"));
    CHECK(is(later(p, "return (await play(false)).slice(0, 2).join()"), "403,true"));
    page_free(p);
    srv_seen   = NULL;
    srv_binary = whole;
    buf_free(&b);
}

/**
 * What a page may learn about the machine: the answers everybody gives.
 * @return (void)
 */
static void test_answers(void) {
    Page* p = fresh();
    CHECK(is(ev(p, "['video/mp4', 'video/mp4; codecs=\"avc1.42E01E, mp4a.40.2\"', 'video/webm; "
                   "codecs=\"vp9\"', 'audio/mpeg', 'video/x-none', ''].map(t => "
                   "v.canPlayType(t)).join()"),
             "maybe,probably,probably,probably,,"));
    CHECK(is(later(p, "const r = await navigator.mediaCapabilities.decodingInfo({type: 'file', "
                      "video: {contentType: 'video/mp4; codecs=\"avc1.42E01E\"', width: 1920, "
                      "height: 1080, bitrate: 5e6, framerate: 30}}); return [r.supported, "
                      "r.smooth, r.powerEfficient].join()"),
             "true,true,true"));
    CHECK(is(later(p, "await navigator.requestMediaKeySystemAccess('com.widevine.alpha', "
                      "[{initDataTypes: ['cenc'], videoCapabilities: [{contentType: 'video/mp4; "
                      "codecs=\"avc1.42E01E\"'}]}])"),
             "NotSupportedError"));
    page_free(p);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    Buf b = {0};
    make_file(&b, MAKE_MP4, 50);
    srv_binary = buf_str(&b);
    srv_start(routes);
    media_set_platform(&fake);
    media_set_silent(true);
    B = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    test_events();
    test_autoplay();
    test_keys();
    test_system_keys();
    test_unreached();
    test_unsaid_webm();
    test_pace();
    test_source();
    test_proof();
    test_captions();
    test_pip();
    test_moved();
    test_controls();
    test_answers();
    test_retry();
    test_live_stream();
    test_retry_sources();
    test_retry_stream();
    test_silent_and_pieces();
    browser_free(B);
    buf_free(&b);
    CHECK(__atomic_load_n(&decoders, __ATOMIC_SEQ_CST) == 0);
    TEST_DONE();
}
