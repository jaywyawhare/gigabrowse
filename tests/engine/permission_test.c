#include "../../src/rtc/internal.h"
#include "engine.h"
#include "../test.h"
#include "server.h"
#include "livemedia.h"
#include <math.h>

static Route routes[] = {
    {"/plain", "text/html", "<body>plain", 0, 0, NULL, 0},
    {"/none", "text/html", "<body>none", 0, 0,
     "Permissions-Policy: geolocation=(), camera=(self), fullscreen=()\r\n", 0},
    {"/given", "text/html", "<body>given", 0, 0, "Permissions-Policy: geolocation=*, camera=()\r\n",
     0},
    {"/public", "text/html", "<body>public", 0, 0,
     "Content-Security-Policy: treat-as-public-address\r\n", 0},
    {"/device", "text/plain", "router", 0, 0, "Access-Control-Allow-Origin: *\r\n", 0},
    {.path = NULL}};

static Browser* B;
static PermState state[PERM__N];

static struct {
    int asks, over, refused, shown, closed, listed;
    u32 ticket, what, recording, notice;
    bool clicked, mute, locating, silent, away;
    char origin[128], title[64], body[64];
    CaptureWish wish;
    LiveSource* camera;
    LiveSource* microphone;
    bool broken;
} H;

/**
 * Return the word of the user (PageHost.permission).
 * @param ud (void*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
static PermState h_permission(void* ud, Str origin, Permission what) {
    UNUSED(ud);
    snprintf(H.origin, sizeof H.origin, STR_FMT, STR_ARG(origin));
    return state[what];
}

/**
 * Note a question (PageHost.ask).
 * @param ud (void*)
 * @param a (const PageAsk*)
 * @return (bool)
 */
static bool h_ask(void* ud, const PageAsk* a) {
    UNUSED(ud);
    if (H.mute)
        return false;
    H.asks++;
    H.ticket  = a->ticket;
    H.what    = a->what;
    H.clicked = a->clicked;
    return true;
}

/**
 * Note that a question is void (PageHost.ask_over).
 * @param ud (void*)
 * @param ticket (u32)
 * @return (void)
 */
static void h_over(void* ud, u32 ticket) {
    UNUSED(ud);
    H.over += ticket == H.ticket;
}

/**
 * Count the pop-ups that did not open (PageHost.popup_refused).
 * @param ud (void*)
 * @param url (Str)
 * @return (void)
 */
static void h_refused(void* ud, Str url) {
    UNUSED(ud);
    H.refused += str_ends(url, S("/plain"));
}

/**
 * Note whether positions are wanted (PageHost.locate).
 * @param ud (void*)
 * @param on (bool)
 * @return (void)
 */
static void h_locate(void* ud, bool on) {
    UNUSED(ud);
    H.locating = on;
}

/**
 * Note a notification (PageHost.notify).
 * @param ud (void*)
 * @param n (const WebNotice*)
 * @return (bool)
 */
static bool h_notify(void* ud, const WebNotice* n) {
    UNUSED(ud);
    H.shown++;
    H.notice = n->id;
    H.silent = n->silent;
    snprintf(H.title, sizeof H.title, STR_FMT, STR_ARG(n->title));
    snprintf(H.body, sizeof H.body, STR_FMT, STR_ARG(n->body));
    return true;
}

/**
 * Count the notifications that were taken away (PageHost.notify_close).
 * @param ud (void*)
 * @param id (u32)
 * @return (void)
 */
static void h_notify_close(void* ud, u32 id) {
    UNUSED(ud);
    H.closed += id == H.notice;
}

/**
 * Have one camera and one microphone (PageHost.devices).
 * @param ud (void*)
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int h_devices(void* ud, CaptureDevice* out, int max) {
    UNUSED(ud);
    H.listed++;
    if (max < 2)
        return 0;
    out[0] = (CaptureDevice){.id = "serial-1", .label = "Front Camera", .camera = true};
    out[1] = (CaptureDevice){.id = "serial-2", .label = "Desk Microphone"};
    return 2;
}

/**
 * Note what is recorded (PageHost.capture).
 * @param ud (void*)
 * @param what (u32)
 * @return (void)
 */
static void h_capture(void* ud, u32 what) {
    UNUSED(ud);
    H.recording = what;
}

/**
 * Open a device (PageHost.record).
 * @param ud (void*)
 * @param wish (const CaptureWish*)
 * @return (LiveSource*)
 */
static LiveSource* h_record(void* ud, const CaptureWish* wish) {
    UNUSED(ud);
    LiveSource** s = wish->what == PERM_MICROPHONE ? &H.microphone : &H.camera;
    H.wish         = wish->what == PERM_MICROPHONE ? H.wish : *wish;
    if (H.broken)
        return NULL;
    live_unref(*s);
    *s = live_new(wish->what == PERM_MICROPHONE ? MEDIA_AUDIO : MEDIA_VIDEO, NULL, NULL);
    return live_ref(*s);
}

/**
 * Let the camera and the microphone send something.
 * @param p (Page*)
 * @return (void)
 */
static void feed(Page* p) {
    static const f32 silence[480];
    MediaFrame* f = live_frame_new(surface_new(64, 48), 0);
    if (H.camera)
        live_picture(H.camera, f);
    if (H.microphone)
        live_sound(H.microphone, silence, 480, 1);
    media_frame_unref(f);
    page_run(p, 100);
}

/**
 * Have a clipboard (PageHost.clipboard).
 * @param ud (void*)
 * @param write (bool)
 * @param text (Buf*)
 * @return (bool)
 */
static bool h_clipboard(void* ud, bool write, Buf* text) {
    UNUSED(ud);
    if (!write)
        buf_puts(text, S("copied"));
    return true;
}

/**
 * Tell whether the user looks at the page (PageHost.attended).
 * @param ud (void*)
 * @return (bool)
 */
static bool h_attended(void* ud) {
    UNUSED(ud);
    return !H.away;
}

static Page* g_popup;
static const PageHost host;

/**
 * Open no window for a page that may (PageHost.open).
 * @param ud (void*)
 * @param url (Str)
 * @param target (Str)
 * @param fg (bool)
 * @return (Page*)
 */
static Page* h_open(void* ud, Str url, Str target, bool fg) {
    UNUSED(ud);
    UNUSED(url);
    UNUSED(target);
    UNUSED(fg);
    g_popup = page_new(B, &host, 100, 100, 1);
    return g_popup;
}

static const PageHost host = {.permission    = h_permission,
                              .ask           = h_ask,
                              .ask_over      = h_over,
                              .popup_refused = h_refused,
                              .locate        = h_locate,
                              .notify        = h_notify,
                              .notify_close  = h_notify_close,
                              .devices       = h_devices,
                              .capture       = h_capture,
                              .record        = h_record,
                              .clipboard     = h_clipboard,
                              .attended      = h_attended,
                              .open          = h_open};

/**
 * Load a path of the test server under a host name in a page, a new tab when it is NULL.
 * @param p (Page*)
 * @param name (const char*)
 * @param path (const char*)
 * @return (Page*)
 */
static Page* go(Page* p, const char* name, const char* path) {
    if (!p)
        p = page_new(B, &host, 400, 300, 1);
    Buf u = {0};
    buf_printf(&u, "http://%s:%d%s", name, srv_port, path);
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
 * Start the body of an async function; its result, or the error's name, goes to window.res.
 * @param p (Page*)
 * @param js (const char*)
 * @return (void)
 */
static void begin(Page* p, const char* js) {
    Buf b = {0};
    buf_printf(&b,
               "window.res = 'pending'; (async () => { %s })().then(v => { res = String(v) }, e => "
               "{ res = e.name }); 1",
               js);
    buf_putc(&b, 0);
    ev(p, b.p);
    buf_free(&b);
    page_run(page_top(p), 200);
}

/**
 * Wait for the result of begin().
 * @param p (Page*)
 * @return (Str)
 */
static Str result(Page* p) {
    f64 end = now_ms() + 8000;
    while (str_eq(ev(p, "res"), S("pending")) && now_ms() < end)
        page_run(page_top(p), 200);
    return ev(p, "res");
}

/**
 * Run the body of an async function and return its result, or the error's name.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str later(Page* p, const char* js) {
    begin(p, js);
    return result(p);
}

/**
 * Add a frame that shows name/path.
 * @param p (Page*)
 * @param name (const char*)
 * @param path (const char*)
 * @param allow (const char*) its allow attribute
 * @return (Page*)
 */
static Page* frame(Page* p, const char* name, const char* path, const char* allow) {
    char js[512];
    snprintf(js, sizeof js,
             "{ const f = document.createElement('iframe'); f.allow = \"%s\"; "
             "f.src = 'http://%s:%d%s'; document.body.append(f) } 1",
             allow, name, srv_port, path);
    int n = page_nframes(p);
    ev(p, js);
    CHECK(page_run(p, 8000));
    CHECK(page_nframes(p) == n + 1);
    return page_frame(p, n);
}

/**
 * Click in the page.
 * @param p (Page*)
 * @return (void)
 */
static void click(Page* p) {
    MouseInfo m = {.x = 390, .y = 290, .detail = 1};
    page_mouse_button(p, &m, true);
    page_mouse_button(p, &m, false);
    page_run(p, 100);
}

/**
 * Answer the open question.
 * @param p (Page*)
 * @param yes (bool)
 * @return (void)
 */
static void answer(Page* p, bool yes) {
    for (int i = 0; i < PERM__N; i++)
        if (H.what & PERM_BIT(i))
            state[i] = yes ? PERM_ALLOW : PERM_BLOCK;
    page_answer(p, H.ticket, yes ? H.what : 0);
}

/**
 * Forget what the user said and what the host saw.
 * @return (void)
 */
static void reset(void) {
    live_unref(H.camera);
    live_unref(H.microphone);
    memset(state, 0, sizeof state);
    memset(&H, 0, sizeof H);
}

#define QUERY(name) "return (await navigator.permissions.query({name: '" name "'})).state"

/**
 * Check who has a feature at all: headers, allow attributes, and frames of other sites.
 * @return (void)
 */
static void t_policy(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    CHECK(page_feature(p, S("camera")));
    Page* f = frame(p, "b.localhost", "/plain", "");
    CHECK(!page_feature(f, S("camera")) && !page_feature(f, S("fullscreen")));
    CHECK(page_permission(f, PERM_CAMERA) == PERM_BLOCK);
    CHECK_STR(later(f, QUERY("camera")), S("denied"));
    CHECK_STR(later(p, QUERY("camera")), S("prompt"));
    f = frame(p, "b.localhost", "/plain", "camera; geolocation 'none'; microphone *");
    CHECK(page_feature(f, S("camera")) && page_feature(f, S("microphone")));
    CHECK(!page_feature(f, S("geolocation")));
    CHECK_STR(later(f, QUERY("camera")), S("prompt"));
    CHECK_STR(later(f, QUERY("notifications")), S("denied"));
    CHECK(page_permission(f, PERM_CAMERA) == PERM_ASK);
    CHECK(str_starts(str_c(H.origin), S("http://a.localhost:")));
    f = frame(p, "b.localhost", "/plain", "camera http://c.localhost");
    CHECK(!page_feature(f, S("camera")));
    f = frame(p, "a.localhost", "/plain", "");
    CHECK(page_feature(f, S("camera")) && page_permission(f, PERM_NOTIFY) == PERM_ASK);
    ev(p, "document.body.insertAdjacentHTML('beforeend', \"<iframe srcdoc='x' allow='camera'>"
          "</iframe><iframe allow='camera'></iframe>\"); 1");
    CHECK(page_run(p, 8000));
    for (int i = 1; i <= 2; i++) {
        f = page_frame(p, page_nframes(p) - i);
        CHECK(page_feature(f, S("camera")));
        CHECK(page_permission(f, PERM_CAMERA) == PERM_ASK);
    }
    go(p, "a.localhost", "/none");
    CHECK(!page_feature(p, S("geolocation")) && page_feature(p, S("camera")));
    f = frame(p, "b.localhost", "/plain", "camera; geolocation");
    CHECK(!page_feature(f, S("camera")) && !page_feature(f, S("geolocation")));
    CHECK_STR(ev(p, "document.fullscreenEnabled"), S("false"));
    go(p, "a.localhost", "/given");
    f = frame(p, "b.localhost", "/none", "geolocation");
    CHECK(page_feature(p, S("geolocation")) && !page_feature(f, S("geolocation")));
    f = frame(p, "b.localhost", "/plain", "geolocation");
    CHECK(page_feature(f, S("geolocation")));
    page_free(p);
}

#define WHERE                                                                                      \
    "return new Promise((r, x) => navigator.geolocation.getCurrentPosition("                       \
    "p => r(p.coords.latitude + ' ' + p.coords.altitude), e => r('error ' + e.code)))"

#define PAYMENT                                                                                    \
    "const r = new PaymentRequest([{supportedMethods: 'https://pay.example/a'}], {total: "         \
    "{label: 't', amount: {currency: 'USD', value: '1.00'}}}); "
#define REFUSED(methods, total)                                                                    \
    "try { new PaymentRequest(" methods ", {total: {label: 't', amount: " total                    \
    "}}); return 'made' } catch (e) { return e.name }"

/**
 * Check PaymentRequest without a handler: it says that it cannot pay, and shows nothing.
 * @return (void)
 */
static void t_payment(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    CHECK_STR(later(p, PAYMENT "return [await r.canMakePayment(), r.id.length, r.shippingType, "
                               "await r.show().catch(e => e.name)].join()"),
              S("false,36,,SecurityError"));
    click(p);
    CHECK_STR(later(p, PAYMENT "return [await r.show().catch(e => e.name), await "
                               "r.canMakePayment().catch(e => e.name), await r.abort().catch(e => "
                               "e.name), await r.show().catch(e => e.name)].join()"),
              S("NotSupportedError,InvalidStateError,InvalidStateError,SecurityError"));
    CHECK_STR(later(p, REFUSED("[]", "{currency: 'USD', value: '1'}")), S("TypeError"));
    CHECK_STR(later(p, REFUSED("[{supportedMethods: 'https://u@pay.example/'}]",
                               "{currency: 'USD', value: '1'}")),
              S("RangeError"));
    CHECK_STR(
        later(p, REFUSED("[{supportedMethods: 'basic-card'}]", "{currency: 'US', value: '1'}")),
        S("RangeError"));
    CHECK_STR(
        later(p, REFUSED("[{supportedMethods: 'basic-card'}]", "{currency: 'USD', value: '-1'}")),
        S("TypeError"));
    CHECK_STR(
        later(p, REFUSED("[{supportedMethods: 'basic-card'}]", "{currency: 'USD', value: '1.'}")),
        S("TypeError"));
    CHECK_STR(later(p, QUERY("background-sync")), S("granted"));
    Page* f = frame(p, "b.localhost", "/plain", "");
    CHECK_STR(
        later(f, REFUSED("[{supportedMethods: 'basic-card'}]", "{currency: 'USD', value: '1'}")),
        S("SecurityError"));
    f = frame(p, "b.localhost", "/plain", "payment");
    CHECK_STR(
        later(f, REFUSED("[{supportedMethods: 'basic-card'}]", "{currency: 'USD', value: '1'}")),
        S("made"));
    page_free(p);
}

/**
 * Check positions: the question, the answer, what script gets, and that watching ends.
 * @return (void)
 */
static void t_location(void) {
    const GeoFix fix = {.lat          = 1.5,
                        .lon          = 2.5,
                        .accuracy     = 1000,
                        .alt          = NAN,
                        .alt_accuracy = NAN,
                        .heading      = NAN,
                        .speed        = NAN,
                        .when         = wall_ms()};
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    begin(p, WHERE);
    CHECK(H.asks == 1 && H.what == PERM_BIT(PERM_LOCATION) && !H.locating);
    answer(p, false);
    CHECK_STR(result(p), S("error 1"));
    CHECK_STR(later(p, WHERE), S("error 1"));
    CHECK(H.asks == 1 && !H.locating);
    state[PERM_LOCATION] = PERM_ASK;
    begin(p, "const s = await navigator.permissions.query({name: 'geolocation'});"
             "window.seen = s.state; s.onchange = () => { seen += ' ' + s.state };" WHERE);
    answer(p, true);
    page_permissions_changed(p);
    page_run(p, 100);
    CHECK(H.locating);
    page_located(p, &fix);
    CHECK_STR(result(p), S("1.5 null"));
    CHECK_STR(ev(p, "seen"), S("prompt granted"));
    CHECK(!H.locating);
    ev(p, "window.n = 0; navigator.geolocation.watchPosition(() => n++); 1");
    page_run(p, 100);
    CHECK(H.locating);
    page_located(p, &fix);
    page_located(p, &fix);
    page_run(p, 100);
    CHECK_STR(ev(p, "n > 0"), S("true"));
    go(p, "a.localhost", "/plain");
    CHECK(!H.locating);
    page_free(p);
}

#define REACH(at)                                                                                  \
    "return fetch(location.href.replace('a.localhost', 'b.localhost').replace(/[^/]*$/, '" at      \
    "')).then(r => r.text(), () => 'no')"

/**
 * Check pages that count as ones of the internet: what they ask of this computer waits for the
 * user, one question for all of it, and frames need the page to hand that on.
 * @return (void)
 */
static void t_near(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    CHECK_STR(later(p, REACH("device")), S("router"));
    CHECK(!H.asks);
    go(p, "a.localhost", "/public");
    int hits = srv_hits;
    begin(p, REACH("device?1"));
    ev(p, "fetch(location.href.replace('a.l', 'b.l').replace(/[^/]*$/, 'device?2'))"
          ".then(r => r.text(), () => 'no').then(t => window.other = t); 1");
    page_run(p, 200);
    CHECK(H.asks == 1 && H.what == PERM_BIT(PERM_PROGRAMS) && srv_hits == hits);
    answer(p, false);
    CHECK_STR(result(p), S("no"));
    CHECK_STR(ev(p, "other"), S("no"));
    CHECK_STR(later(p, REACH("device?3")), S("no"));
    CHECK(H.asks == 1 && srv_hits == hits);

    state[PERM_PROGRAMS] = PERM_ASK;
    ev(p, "navigator.sendBeacon(location.origin.replace('a.l', 'b.l') + '/device?b', 'x'); 1");
    ev(p, "document.body.innerHTML = `<iframe name=d allow='loopback-network' src=\"data:text/html,"
          "<script>fetch('${location.origin}/device?d')</script>\"></iframe>`; 1");
    page_run(p, 500);
    CHECK(H.asks == 1 && srv_hits == hits);
    begin(p, REACH("device?4"));
    CHECK(H.asks == 2);
    answer(p, true);
    CHECK_STR(result(p), S("router"));
    CHECK_STR(later(p, REACH("device?5")), S("router"));
    CHECK(H.asks == 2);

    go(p, "a.localhost", "/plain");
    ev(p, "document.body.innerHTML = '<iframe name=f srcdoc=in></iframe>'; 1");
    page_run(p, 500);
    ev(p, "open('/device?a', 'f'); 1");
    page_run(p, 1000);
    ev(p, "open('/device?b', 'f'); 1");
    page_run(p, 1000);
    const int asks = H.asks;
    page_go(p, -1);
    page_run(p, 1000);
    CHECK_STR(ev(p, "f.location.search"), S("?a"));
    CHECK(H.asks == asks);
    go(p, "a.localhost", "/public");

    state[PERM_PROGRAMS] = PERM_ASK;
    begin(p, REACH("device?6"));
    CHECK(H.asks == 3 && !H.over);
    hits = srv_hits;
    go(p, "a.localhost", "/public");
    CHECK(H.over == 1 && srv_hits == hits + 1);

    H.mute = true;
    CHECK_STR(later(p, REACH("device?7")), S("no"));
    H.mute = false;
    begin(p, "return new Promise(r => { const w = new WebSocket(location.origin.replace('http',"
             "'ws') + '/none'); w.onerror = () => r('error') })");
    for (f64 end = now_ms() + 5000; H.asks < 4 && now_ms() < end; os_sleep(5))
        page_run(p, 20);
    CHECK(H.asks == 4 && H.what == PERM_BIT(PERM_PROGRAMS));
    hits = srv_hits;
    answer(p, true);
    CHECK_STR(result(p), S("error"));
    CHECK(srv_hits == hits + 1);

    state[PERM_PROGRAMS] = PERM_ASK;
    begin(p, "return new WebTransport(location.origin.replace('http:', 'https:') + '/none').ready"
             ".then(() => 'open', e => e.source)");
    for (f64 end = now_ms() + 5000; H.asks < 5 && now_ms() < end; os_sleep(5))
        page_run(p, 20);
    CHECK(H.asks == 5 && H.what == PERM_BIT(PERM_PROGRAMS));
    answer(p, false);
    CHECK_STR(result(p), S("session"));

    state[PERM_PROGRAMS] = PERM_ASK;
    CHECK_STR(later(p, "return (await navigator.permissions.query({name: 'loopback-network'}))"
                       ".state"),
              S("prompt"));
    page_free(p);
}

/**
 * Wait until the tab has come to rest somewhere and tell what it shows.
 * @param p (Page*)
 * @return (Str)
 */
static Str arrived(Page* p) {
    page_run(p, 2000);
    return ev(p, "document.body.textContent.includes('router')");
}

/**
 * Check that a tab which a page of the internet sends to this computer waits for the user too,
 * however it is sent, and that what the user opens does not.
 * @return (void)
 */
static void t_near_tab(void) {
    static const char* const ways[] = {
        "location.href = to",
        "const a = document.body.appendChild(document.createElement('a')); a.href = to; a.click()",
        "const f = document.body.appendChild(document.createElement('form')); f.action = to; "
        "f.method = 'post'; f.submit()",
        "const a = document.body.appendChild(document.createElement('a')); a.href = to; "
        "a.target = '_blank'; a.click()",
    };
    char js[600];
    reset();
    for (size_t i = 0; i < 2 * ARRAY_LEN(ways); i++) {
        const bool yes       = i % 2;
        state[PERM_POPUPS]   = PERM_ALLOW;
        state[PERM_PROGRAMS] = PERM_ASK;
        Page* p              = go(NULL, "a.localhost", "/public");
        const int asks = H.asks, hits = srv_hits;
        snprintf(js, sizeof js,
                 "const to = location.origin.replace('a.l', 'b.l') + '/device'; %s; 1",
                 ways[i / 2]);
        ev(p, js);
        for (f64 end = now_ms() + 5000; H.asks == asks && now_ms() < end; os_sleep(5))
            page_run(p, 20);
        CHECK(H.asks == asks + 1 && H.what == PERM_BIT(PERM_PROGRAMS) && srv_hits == hits);
        answer(p, yes);
        CHECK_STR(arrived(g_popup ? g_popup : p), yes ? S("true") : S("false"));
        CHECK((srv_hits > hits) == yes);
        if (g_popup)
            page_free(g_popup);
        page_free(p);
    }
    state[PERM_PROGRAMS] = PERM_ASK;
    const int asks       = H.asks;
    Page* p              = go(NULL, "a.localhost", "/public");
    go(p, "b.localhost", "/device");
    CHECK_STR(arrived(p), S("true"));
    go(p, "a.localhost", "/public");
    page_go(p, -1);
    CHECK_STR(arrived(p), S("true"));
    CHECK(H.asks == asks);
    page_free(p);
}

#define CALL                                                                                       \
    "window.pc = new RTCPeerConnection(); pc.createDataChannel('a'); "                             \
    "await pc.setLocalDescription(); await pc.setRemoteDescription({type: 'answer', sdp: "         \
    "pc.localDescription.sdp.replace('a=setup:actpass', 'a=setup:active')"                         \
    ".replace(/ice-ufrag:.*\\r/, 'ice-ufrag:abcd\\r')}); "

/**
 * Wait for a packet on a socket.
 * @param fd (int)
 * @param ms (int) how long at most
 * @param p (Page*) that runs meanwhile
 * @return (bool)
 */
static bool heard(int fd, int ms, Page* p) {
    char b[1500];
    RtcAddr from;
    f64 ago;
    for (f64 end = now_ms() + ms; now_ms() < end; os_sleep(5)) {
        page_run(p, 20);
        if (rtc_udp_get(fd, b, sizeof b, &from, &ago) > 0)
            return true;
    }
    return false;
}

/**
 * Check that a call sends nothing to an address of this computer that it was given, until the user
 * says it may, and nothing at all after a no.
 * @return (void)
 */
static void t_near_call(void) {
    RtcAddr own;
    CHECK(rtc_addr_parse(S("127.0.0.1"), 0, &own));
    const int fd = rtc_udp_new(&own);
    if (fd < 0) {
        printf("no sockets for calls on this system: not tested\n");
        return;
    }
    char js[900];
    snprintf(js, sizeof js,
             CALL "await pc.addIceCandidate({candidate: 'candidate:1 1 udp 2130706431 127.0.0.1 "
                  "%d typ host', sdpMid: '0'}); return 'ok'",
             own.port);
    for (int yes = 0; yes < 2; yes++) {
        reset();
        state[PERM_DIRECT]   = PERM_ALLOW;
        state[PERM_PROGRAMS] = PERM_ASK;
        Page* p              = go(NULL, "a.localhost", "/public");
        CHECK_STR(later(p, js), S("ok"));
        CHECK(!heard(fd, 500, p));
        CHECK(H.asks == 1 && H.what == PERM_BIT(PERM_PROGRAMS));
        answer(p, yes);
        CHECK(heard(fd, yes ? 5000 : 500, p) == (yes != 0));
        page_free(p);
        char b[1500];
        RtcAddr from;
        f64 ago;
        while (rtc_udp_get(fd, b, sizeof b, &from, &ago) > 0) {
        }
    }
    os_sock_close(fd);
}

#define PERMIT "return Notification.requestPermission()"

/**
 * Check notifications from the question to the click.
 * @return (void)
 */
static void t_notify(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    begin(p, PERMIT);
    CHECK(H.asks == 1 && !H.clicked);
    CHECK_STR(ev(p, "Notification.permission"), S("default"));
    CHECK_STR(later(p, "return new Promise(r => { new Notification('x').onerror = () => r('e') })"),
              S("e"));
    CHECK(!H.shown);
    H.mute = true;
    CHECK_STR(later(p, PERMIT), S("default"));
    H.mute = false;
    click(p);
    begin(p, PERMIT);
    CHECK(H.asks == 2 && H.clicked);
    answer(p, true);
    CHECK_STR(result(p), S("granted"));
    begin(p, "const n = window.note = new Notification('Hello', {body: 'World', silent: true});"
             "window.log = ''; for (const t of ['show', 'click', 'close', 'error'])"
             "n.addEventListener(t, () => log += t + ' '); return 1");
    CHECK(H.shown == 1 && H.silent);
    CHECK_STR(str_c(H.title), S("Hello"));
    CHECK_STR(str_c(H.body), S("World"));
    page_noticed(p, H.notice, NOTICE_SHOWN);
    page_noticed(p, H.notice + 7, NOTICE_CLICKED);
    page_noticed(p, H.notice, NOTICE_CLICKED);
    ev(p, "note.close(); 1");
    CHECK(H.closed == 1);
    page_noticed(p, H.notice, NOTICE_CLOSED);
    page_noticed(p, H.notice, NOTICE_CLICKED);
    CHECK_STR(ev(p, "log"), S("show click close "));
    Page* f = frame(p, "b.localhost", "/plain", "");
    CHECK_STR(ev(f, "Notification.permission"), S("denied"));
    CHECK_STR(later(f, PERMIT), S("denied"));
    CHECK(H.asks == 2);
    page_free(p);
}

#define DEVICES                                                                                    \
    "return (await navigator.mediaDevices.enumerateDevices()).map(d => d.kind + ':' + d.label + "  \
    "':' + (d.deviceId.length > 9)).join()"

/**
 * Check cameras: no names before a yes, one question for both devices, the picture, and the end.
 * @return (void)
 */
static void t_camera(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    CHECK_STR(later(p, DEVICES), S("audioinput::false,videoinput::false"));
    CHECK(!H.listed);
    begin(p, "window.s = await navigator.mediaDevices.getUserMedia({video: true, audio: true});"
             "return s.getTracks().map(t => t.kind + ' ' + t.readyState).join()");
    CHECK(H.asks == 1 && H.what == (PERM_BIT(PERM_CAMERA) | PERM_BIT(PERM_MICROPHONE)));
    CHECK(!H.recording);
    answer(p, true);
    page_run(p, 100);
    CHECK_STR(ev(p, "res"), S("pending"));
    feed(p);
    CHECK_STR(result(p), S("audio live,video live"));
    CHECK(H.recording == H.what);
    CHECK_STR(str_c(H.wish.device), S("serial-1"));
    CHECK_STR(later(p, DEVICES), S("audioinput:Desk Microphone:true,videoinput:Front Camera:true"));
    CHECK_STR(later(p, "return (await navigator.mediaDevices.enumerateDevices()).some(d => "
                       "d.deviceId.includes('serial'))"),
              S("false"));
    ev(p, "window.v = document.createElement('video'); document.body.append(v); v.srcObject = s;"
          "v.play(); 1");
    page_run(p, 100);
    feed(p);
    page_run(p, 200);
    CHECK_STR(ev(p, "v.videoWidth + 'x' + v.videoHeight + ' ' + v.paused"), S("64x48 false"));
    ev(p, "window.ended = 0; s.getVideoTracks()[0].onended = () => ended++; 1");
    page_stop_capture(p, PERM_BIT(PERM_CAMERA));
    page_run(p, 100);
    CHECK(H.recording == PERM_BIT(PERM_MICROPHONE));
    CHECK_STR(ev(p, "ended + s.getVideoTracks()[0].readyState"), S("1ended"));
    ev(p, "s.getAudioTracks()[0].stop(); 1");
    CHECK(!H.recording);
    begin(p, "window.s = await navigator.mediaDevices.getUserMedia({video: {width: {exact: 1280}, "
             "height: 720, frameRate: 15}}); return 1");
    CHECK(H.recording == PERM_BIT(PERM_CAMERA));
    CHECK(H.wish.w == 1280 && H.wish.h == 720 && H.wish.fps == 15);
    feed(p);
    CHECK_STR(result(p), S("1"));
    CHECK_STR(ev(p, "s.getVideoTracks()[0].getSettings().width + ''"), S("64"));
    CHECK_STR(later(p, "return navigator.mediaDevices.getUserMedia({video: {deviceId: {exact: "
                       "'nobody'}}})"),
              S("OverconstrainedError"));
    CHECK_STR(later(p, "return navigator.mediaDevices.getUserMedia({video: {facingMode: {exact: "
                       "'environment'}}}).catch(e => e.constraint)"),
              S("facingMode"));
    H.broken = true;
    CHECK_STR(later(p, "return navigator.mediaDevices.getUserMedia({video: true})"),
              S("NotReadableError"));
    H.broken = false;
    go(p, "a.localhost", "/plain");
    CHECK(!H.recording);
    state[PERM_CAMERA] = PERM_BLOCK;
    CHECK_STR(later(p, "return navigator.mediaDevices.getUserMedia({video: true})"),
              S("NotAllowedError"));
    page_free(p);
}

/**
 * Check that a question ends with its document, and what needs no question.
 * @return (void)
 */
static void t_life(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    begin(p, WHERE);
    CHECK(H.asks == 1 && !H.over);
    u32 old = H.ticket;
    go(p, "b.localhost", "/plain");
    CHECK(H.over == 1);
    state[PERM_LOCATION] = PERM_ALLOW;
    page_answer(p, old, H.what);
    page_answer(p, 0, H.what);
    CHECK(!H.locating);
    CHECK_STR(later(p, "return navigator.storage.persisted()"), S("false"));
    CHECK_STR(later(p, "return navigator.storage.persist()"), S("false"));
    CHECK(H.asks == 1);
    click(p);
    begin(p, "return navigator.storage.persist()");
    CHECK(H.what == PERM_BIT(PERM_STORAGE));
    answer(p, true);
    CHECK_STR(result(p), S("true"));
    CHECK_STR(later(p, "return navigator.storage.persisted()"), S("true"));
    state[PERM_CLIPBOARD] = PERM_ALLOW;
    CHECK_STR(later(p, "return navigator.clipboard.readText()"), S("copied"));
    H.away = true;
    CHECK_STR(later(p, "return navigator.clipboard.readText()"), S("NotAllowedError"));
    state[PERM_CLIPBOARD] = PERM_ASK;
    begin(p, "return navigator.clipboard.readText()");
    CHECK(H.what == PERM_BIT(PERM_CLIPBOARD));
    go(p, "a.localhost", "/plain");
    ev(p, "navigator.geolocation.watchPosition(() => 0); window.kept = 1; 1");
    page_run(p, 100);
    CHECK(H.locating);
    go(p, "b.localhost", "/plain");
    CHECK(!H.locating);
    CHECK(page_go(p, -1) && page_run(p, 8000));
    CHECK_STR(ev(p, "typeof kept"), S("undefined"));
    CHECK(!H.locating);
    page_free(p);
}

/**
 * Check that windows need a click, or the user's word.
 * @return (void)
 */
static void t_popups(void) {
    reset();
    Page* p = go(NULL, "a.localhost", "/plain");
    CHECK_STR(ev(p, "String(window.open('/plain'))"), S("null"));
    CHECK(H.refused == 1);
    click(p);
    CHECK_STR(ev(p, "typeof window.open('/plain')"), S("object"));
    CHECK(H.refused == 1);
    go(p, "b.localhost", "/plain");
    state[PERM_POPUPS] = PERM_ALLOW;
    CHECK_STR(ev(p, "window.open('/plain') !== null"), S("true"));
    CHECK(H.refused == 1);
    page_free(p);
}

/**
 * Run all.
 * @return (int)
 */
int main(void) {
    srv_start(routes);
    B = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    t_policy();
    t_payment();
    t_location();
    t_near();
    t_near_tab();
    t_near_call();
    t_notify();
    t_camera();
    t_life();
    t_popups();
    browser_free(B);
    TEST_DONE();
}
