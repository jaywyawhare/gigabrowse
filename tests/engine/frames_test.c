#include "engine.h"
#include "media.h"
#include "server.h"
#include <unistd.h>
#include "../scratch.h"
#include "../sandbox/children.h"
#include "../test.h"

#if defined(__APPLE__)
#define SANDBOXES true
#else
#define SANDBOXES false
#endif

static char top_page[900], nest_page[200], mid_page[200];
static Route routes[] = {
    {"/in", "text/html",
     "<body style='margin:0;background:#00a000'><script>n = 0; say = w => parent.postMessage(w, "
     "'*'); go = () => navigator.geolocation.getCurrentPosition(p => say('at ' + "
     "p.coords.latitude), e => say('no ' + e.code)); onmessage = e => eval(e.data)</script>",
     0, 0, NULL, 0},
    {"/top", "text/html", top_page, 0, 0, NULL, 0},
    {"/long", "text/html", "<title>long</title><p style='height:900px'>one<p>two", 0, 0, NULL, 0},
    {"/nest", "text/html", nest_page, 0, 0, NULL, 0},
    {"/mid", "text/html", mid_page, 0, 0, NULL, 0},
    {"/deep", "text/html",
     "<body style='margin:0;height:200px'><script>ondragover = e => { e.preventDefault(); "
     "top.document.querySelector('iframe').remove() }</script>",
     0, 0, NULL, 0},
    {"/text", "text/html",
     "<body style=margin:0><div style=height:40px>some text</div><script>there = 1</script>", 0, 0,
     NULL, 0},
    {"/login", "text/html", "<script>there = 1</script>", 0, 0,
     "Set-Cookie: n=1; SameSite=None; Secure; Max-Age=999\r\n", 0},
    {"/grant", "text/html",
     "<iframe name=open></iframe>"
     "<iframe name=barred sandbox='allow-scripts allow-same-origin'></iframe>"
     "<script>for (const f of document.querySelectorAll('iframe')) "
     "f.src = `http://t.localhost:${location.port}/asks?${f.name}`</script>",
     0, 0, NULL, 0},
    {"/asks", "text/html",
     "<script>const who = location.search.slice(1); (async () => { await fetch(`/fetch-${who}`); "
     "await fetch(`/script-${who}?${document.cookie}`); "
     "const s = new WebSocket(`ws://${location.host}/socket-${who}`); "
     "s.onclose = () => location.href = `/nav-${who}` })()</script>",
     0, 0, NULL, 0},
    {.path = NULL}};

static struct {
    int asked;
    u32 ticket, what;
    char origin[100];
    PermState is;
} user;

/**
 * PageHost.permission.
 * @param ud (void*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
static PermState h_permission(void* ud, Str origin, Permission what) {
    return what == PERM_LOCATION ? user.is : PERM_BLOCK;
}

/**
 * PageHost.ask: note the question.
 * @param ud (void*)
 * @param a (const PageAsk*)
 * @return (bool)
 */
static bool h_ask(void* ud, const PageAsk* a) {
    user.asked++;
    user.ticket = a->ticket;
    user.what   = a->what;
    snprintf(user.origin, sizeof user.origin, STR_FMT, STR_ARG(a->origin));
    return true;
}

/**
 * PageHost.locate.
 * @param ud (void*)
 * @param on (bool)
 * @return (void)
 */
static void h_locate(void* ud, bool on) {}

static const PageHost host = {.permission = h_permission, .ask = h_ask, .locate = h_locate};

/**
 * Give a page some time.
 * @param p (Page*)
 * @param ms (int)
 * @return (void)
 */
static void run_for(Page* p, int ms) {
    for (const f64 end = now_ms() + ms; now_ms() < end;) {
        page_step(p, 5);
        os_sleep(1);
    }
}

/**
 * Wait until an expression gives a text.
 * @param p (Page*)
 * @param code (const char*)
 * @param want (const char*)
 * @return (bool)
 */
static bool gives(Page* p, const char* code, const char* want) {
    Buf b   = {0};
    bool ok = false;
    for (const f64 end = now_ms() + 15000; !ok && now_ms() < end;) {
        run_for(p, 10);
        b.n = 0;
        page_eval(p, str_c(code), &b);
        ok = str_eq(buf_str(&b), str_c(want));
    }
    if (!ok)
        fprintf(stderr, "  %s is " STR_FMT ", not %s\n", code, STR_ARG(buf_str(&b)), want);
    buf_free(&b);
    return ok;
}

/**
 * Open the page with the frame.
 * @param b (Browser*)
 * @return (Page*)
 */
static Page* open_top(Browser* b) {
    char url[100];
    i64 of[2] = {0};
    Page* p   = page_new(b, &host, 400, 300, 1);
    snprintf(url, sizeof url, "http://a.localhost:%d/top", srv_port);
    page_navigate(p, str_c(url));
    CHECK(gives(p, "window.there", "1"));
    CHECK(page_frame_processes(p, of, 2) == 2 && of[0] && of[0] != page_process(p));
    return p;
}

/**
 * Tell whether a pixel has a colour, but for rounding.
 * @param s (const Surface*)
 * @param x (int)
 * @param y (int)
 * @param want (u32) 0xRRGGBB
 * @return (bool)
 */
static bool is(const Surface* s, int x, int y, u32 want) {
    const u32 px = s->px[y * s->stride + x];
    bool ok      = true;
    for (int at = 0; at < 24; at += 8)
        ok &= abs((int)(px >> at & 255) - (int)(want >> at & 255)) < 6;
    if (!ok)
        fprintf(stderr, "  at %d, %d is %06x, not %06x\n", x, y, px & 0xffffff, want);
    return ok;
}

/**
 * Write the sheets of a printing a step at a time: it can be stopped and begun again.
 * @param p (Page*) laid out for paper
 * @param sheets (int) how many there are, more than one
 * @return (void)
 */
static void in_steps(Page* p, int sheets) {
    Buf file = {0};
    CHECK(sheets > 1);
    CHECK(page_print_pdf_step(p, NULL, 0, &file) == sheets - 1 && !file.n);
    page_print_pdf_stop(p);
    int left = page_print_pdf_step(p, NULL, 0, &file), steps = 1;
    CHECK(left == sheets - 1);
    for (; left > 0; steps++)
        left = page_print_pdf_step(p, NULL, 0, &file);
    CHECK(!left && steps == sheets && str_starts(buf_str(&file), S("%PDF-")));
    buf_free(&file);
}

/**
 * A page without frames, whose renderer writes the file, a step at a time.
 * @param b (Browser*)
 * @return (void)
 */
static void test_long(Browser* b) {
    char url[100];
    Page* p = page_new(b, &host, 400, 300, 1);
    snprintf(url, sizeof url, "http://a.localhost:%d/long", srv_port);
    page_navigate(p, str_c(url));
    CHECK(gives(p, "document.title", "long"));
    const PrintSetup set = {.w = 400, .h = 300, .scale = 1, .margins = PRINT_MARGINS_NONE};
    CHECK(page_is_far(p) && page_print_begin(p, &set));
    in_steps(p, page_print_layout(p, &set));
    page_print_end(p);
    page_free(p);
}

/**
 * The frame is in the picture on the screen, in one of all of the page, on paper and in the file.
 * @param p (Page*)
 * @return (void)
 */
static void test_pictures(Page* p) {
    Surface* s = surface_new(400, 300);
    page_settle(p);
    page_paint(p, s);
    CHECK(is(s, 50, 50, 0x00a000) && is(s, 150, 50, 0xffffff) && is(s, 20, 20, 0xff0000));
    page_paint_part(p, (Rect){0, 0, 400, 300}, 1, s);
    CHECK(is(s, 50, 50, 0x00a000) && is(s, 150, 50, 0xffffff) && is(s, 20, 20, 0xff0000));
    const PrintSetup set = {
        .w = 400, .h = 600, .scale = 1, .margins = PRINT_MARGINS_NONE, .backgrounds = true};
    CHECK(page_print_begin(p, &set));
    while (page_print_loading(p))
        os_sleep(1);
    CHECK(page_print_layout(p, &set) >= 1);
    Surface* paper = surface_new(400, 600);
    page_print_paint(p, 0, paper);
    CHECK(is(paper, 50, 50, 0x00a000) && is(paper, 20, 20, 0xff0000));
    Buf file = {0};
    CHECK(page_print_pdf(p, NULL, &file));
    CHECK(str_starts(buf_str(&file), S("%PDF-")) && str_find(buf_str(&file), S("/Image")) > 0);
    buf_free(&file);
    const PrintSetup small = {
        .w = 400, .h = 60, .scale = 1, .margins = PRINT_MARGINS_NONE, .backgrounds = true};
    in_steps(p, page_print_layout(p, &small));
    page_print_end(p);
    surface_free(paper);
    surface_free(s);
}

/**
 * A question of a frame names the tab, and the answer and the position go to that frame alone; one
 * whose element does not allow it asks nobody.
 * @param p (Page*)
 * @return (void)
 */
static void test_questions(Page* p) {
    char origin[100];
    Buf b = {0};
    snprintf(origin, sizeof origin, "http://a.localhost:%d", srv_port);
    user.is = PERM_ASK;
    page_eval(p, S("g.contentWindow.postMessage('go()', '*')"), &b);
    CHECK(gives(p, "'' + heard", "no 1"));
    CHECK(!user.asked);
    page_eval(p, S("heard.length = 0; f.contentWindow.postMessage('go()', '*')"), &b);
    for (int i = 0; i < 200 && !user.asked; i++)
        run_for(p, 10);
    CHECK(user.asked == 1 && user.what == PERM_BIT(PERM_LOCATION) && !strcmp(user.origin, origin));
    user.is = PERM_ALLOW;
    page_answer(p, user.ticket, user.what);
    run_for(p, 200);
    page_located(p, &(GeoFix){.lat = 12, .lon = 7, .accuracy = 1});
    CHECK(gives(p, "'' + heard", "at 12"));
    buf_free(&b);
}

/**
 * A saved card goes into the fields of a frame of another site, not to the page around it.
 * @param p (Page*)
 * @return (void)
 */
static void test_card(Page* p) {
    static const Str card[FILL__N] = {[FILL_CARD_NUMBER] = S("4111111111111111")};
    Buf b                          = {0};
    FillSpot spot                  = {0};
    page_eval(p,
              S("heard.length = 0; f.contentWindow.postMessage(`document.body.innerHTML = '<input "
                "id=cc autocomplete=cc-number style=\"position:absolute;left:0;top:0;width:90px;"
                "height:90px\">'; say('made')`, '*')"),
              &b);
    CHECK(gives(p, "'' + heard", "made"));
    Surface* seen = surface_new(400, 300);
    page_settle(p);
    page_paint(p, seen);
    const MouseInfo m = {.x = 60, .y = 60, .button = 0, .buttons = 1, .detail = 1};
    bool found        = false;
    for (int i = 0; i < 300 && !found; i++) {
        if (i % 50 == 0) {
            page_paint(p, seen);
            page_mouse_button(p, &m, true);
            page_mouse_button(p, &(MouseInfo){.x = 60, .y = 60, .detail = 1}, false);
        }
        run_for(p, 10);
        found = page_fill_at(p, &spot);
    }
    surface_free(seen);
    CHECK(found && !spot.barred && spot.card && spot.foreign);
    CHECK(page_fill(p, &spot, card) == 1);
    page_eval(p, S("heard.length = 0; f.contentWindow.postMessage('say(cc.value)', '*')"), &b);
    CHECK(gives(p, "'' + heard", "4111111111111111"));
    buf_free(&b);
}

/**
 * A one-time code goes into the field of a frame of another site, as banks ask for one there, but
 * that frame is offered no password.
 * @param p (Page*) after test_card, whose frame has the keys
 * @return (void)
 */
static void test_code(Page* p) {
    Buf b       = {0};
    LoginSpot s = {0};
    page_eval(p,
              S("heard.length = 0; f.contentWindow.postMessage(`document.body.innerHTML = '<input "
                "id=otp autocomplete=one-time-code>'; otp.focus(); say('made')`, '*')"),
              &b);
    CHECK(gives(p, "'' + heard", "made"));
    Surface* seen = surface_new(400, 300);
    for (int i = 0; i < 300 && !page_writes_code(p); i++) {
        run_for(p, 10);
        page_paint(p, seen);
    }
    surface_free(seen);
    CHECK(page_writes_code(p));
    CHECK(page_login_at(p, &s) && s.code && s.barred);
    CHECK(page_typing_kind(p) == PAGE_TYPES_TEXT);
    CHECK(page_code_paste(p, &s, S("123456"), S("")));
    page_eval(p, S("heard.length = 0; f.contentWindow.postMessage('say(otp.value)', '*')"), &b);
    CHECK(gives(p, "'' + heard", "123456"));
    page_eval(p,
              S("heard.length = 0; f.contentWindow.postMessage(`otp.type = 'password'; otp.blur(); "
                "otp.focus(); say('made')`, '*')"),
              &b);
    CHECK(gives(p, "'' + heard", "made"));
    seen = surface_new(400, 300);
    for (int i = 0; i < 300 && page_typing_kind(p) != PAGE_TYPES_PASSWORD; i++) {
        run_for(p, 10);
        page_paint(p, seen);
    }
    surface_free(seen);
    CHECK(page_typing_kind(p) == PAGE_TYPES_PASSWORD);
    page_eval(p, S("heard.length = 0; f.contentWindow.postMessage(`otp.type = 'text'`, '*')"), &b);
    buf_free(&b);
}

/**
 * A frame cannot say that its field is outside the part of the tab that it is seen in.
 * @param p (Page*) after test_code
 * @return (void)
 */
static void test_outside(Page* p) {
    Buf b       = {0};
    LoginSpot s = {0};
    page_eval(p,
              S("heard.length = 0; f.contentWindow.postMessage(`otp.style = "
                "'position:fixed;left:50px;top:50px;width:900px;height:20px'; "
                "otp.focus({preventScroll: true}); "
                "say('moved')`, '*')"),
              &b);
    CHECK(gives(p, "'' + heard", "moved"));
    CHECK(page_login_at(p, &s) && s.code);
    CHECK(s.r.x >= 0 && s.r.x + s.r.w <= 100 && s.r.y >= 0 && s.r.y + s.r.h <= 100);
    fprintf(stderr, "  field at %g %g %g %g\n", s.r.x, s.r.y, s.r.w, s.r.h);
    buf_free(&b);
}

/**
 * A frame that goes while it is asked about a drag is not looked at again: the inner frame, of the
 * page's own site, takes away the frame around it as soon as something is dragged over it.
 * @param b (Browser*)
 * @return (void)
 */
static void test_drag_gone(Browser* b) {
    char url[100];
    i64 of[2]   = {0};
    Surface* s  = surface_new(400, 300);
    Page* p     = page_new(b, &host, 400, 300, 1);
    const Str f = S("tests/engine/frames_test.c");
    snprintf(url, sizeof url, "http://a.localhost:%d/nest", srv_port);
    page_navigate(p, str_c(url));
    for (int i = 0; i < 500 && page_frame_processes(p, of, 2) < 2; i++)
        run_for(p, 10);
    CHECK(page_frame_processes(p, of, 2) == 2);
    for (int i = 0; i < 50; i++) {
        run_for(p, 10);
        page_paint(p, s);
    }
    page_drag(p, &(MouseInfo){.x = 50, .y = 50}, 2, &f, 1, S(""));
    CHECK(gives(p, "'' + length", "0"));
    CHECK(!page_frame_processes(p, of, 2));
    page_free(p);
    surface_free(s);
}

/**
 * Sound in a frame of one process keeps the pace of the timers of the page in another, out of
 * sight, and only for as long as it plays.
 * @param br (Browser*)
 * @return (void)
 */
static void test_pace(Browser* br) {
    Buf b               = {0};
    Page* p             = open_top(br);
    const MouseInfo m   = {.x = 60, .y = 60, .buttons = 1, .detail = 1};
    const MouseInfo off = {.x = 60, .y = 60, .detail = 1};
    page_eval(p,
              S("heard.length = 0; var n = 0; setInterval(() => n++, 20); var count = async () => "
                "{ n = 0; await new Promise(r => setTimeout(r, 1500)); heard.push(n > 15) }; "
                "f.contentWindow.postMessage(`onclick = () => { const k = 8000 * 30, d = new "
                "DataView(new ArrayBuffer(44 + k)), t = (o, x) => { for (let i = 0; i < x.length; "
                "i++) d.setUint8(o + i, x.charCodeAt(i)) }; t(0, 'RIFF'); d.setUint32(4, 36 + k, "
                "true); t(8, 'WAVEfmt '); d.setUint32(16, 16, true); d.setUint16(20, 1, true); "
                "d.setUint16(22, 1, true); d.setUint32(24, 8000, true); d.setUint32(28, 8000, "
                "true); d.setUint16(32, 1, true); d.setUint16(34, 8, true); t(36, 'data'); "
                "d.setUint32(40, k, true); new Uint8Array(d.buffer, 44).fill(128); window.s = new "
                "Audio(URL.createObjectURL(new Blob([d]))); s.play().then(() => say('up'), e => "
                "say(e.name)) }; say('set')`, '*')"),
              &b);
    CHECK(gives(p, "'' + heard", "set"));
    Surface* seen = surface_new(400, 300);
    page_settle(p);
    page_paint(p, seen);
    surface_free(seen);
    page_mouse_button(p, &m, true);
    page_mouse_button(p, &off, false);
    CHECK(gives(p, "'' + heard", "set,up"));
    run_for(p, 300);
    page_show(p, false);
    page_eval(p, S("heard.length = 0; count()"), &b);
    CHECK(gives(p, "'' + heard", "true"));
    page_eval(p, S("heard.length = 0; f.contentWindow.postMessage('s.pause(); say(0)', '*')"), &b);
    CHECK(gives(p, "'' + heard", "0"));
    run_for(p, 300);
    page_eval(p, S("heard.length = 0; count()"), &b);
    CHECK(gives(p, "'' + heard", "false"));
    page_free(p);
    buf_free(&b);
}

enum { BY_FETCH, BY_SCRIPT, BY_SOCKET, BY_NAV, WAYS };

static _Atomic int came[2][WAYS], with_cookie[2][WAYS];

/**
 * Note which frame asked by which way, and whether it had its cookie (srv_seen).
 * @param head (const char*)
 * @return (void)
 */
static void note_grant(const char* head) {
    static const char* const ways[]  = {"fetch", "script", "socket", "nav"};
    static const char* const names[] = {"open", "barred"};
    char want[32];
    for (int who = 0; who < 2; who++)
        for (int way = 0; way < WAYS; way++) {
            snprintf(want, sizeof want, "GET /%s-%s", ways[way], names[who]);
            if (!str_starts(str_c(head), str_c(want)))
                continue;
            came[who][way]++;
            with_cookie[who][way] += way == BY_SCRIPT ? !strncmp(head + strlen(want), "?n=1", 4)
                                                      : srv_cookies(head).n > 0;
        }
}

/**
 * After a yes to storage access, a frame in a renderer sends its cookies by every way, and one that
 * its sandbox bars from asking sends them by none.
 * @return (void)
 */
static void test_grant(void) {
    char url[64], top[64];
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_use_processes(b, true);
    browser_split_frames(b, true);
    Page* p = page_new(b, &host, 400, 300, 1);
    snprintf(url, sizeof url, "http://t.localhost:%d/login", srv_port);
    page_navigate(p, str_c(url));
    CHECK(gives(p, "window.there", "1"));
    snprintf(top, sizeof top, "http://a.localhost:%d", srv_port);
    for (int ws = 0; ws < 2; ws++) {
        Url u;
        snprintf(url, sizeof url, "%s://t.localhost:%d", ws ? "ws" : "http", srv_port);
        CHECK(url_parse(str_c(url), NULL, &u));
        net_set_storage_access(browser_net(b), str_c(top), &u, true);
        url_free(&u);
    }
    srv_seen = note_grant;
    snprintf(url, sizeof url, "%s/grant", top);
    page_navigate(p, str_c(url));
    for (const f64 end = now_ms() + 20000; now_ms() < end && !(came[0][BY_NAV] && came[1][BY_NAV]);)
        run_for(p, 20);
    for (int way = 0; way < WAYS; way++) {
        CHECK(came[0][way] == 1 && with_cookie[0][way] == 1);
        CHECK(came[1][way] == 1 && with_cookie[1][way] == 0);
    }
    srv_seen = NULL;
    page_free(p);
    browser_free(b);
}

/**
 * The cursor of the place the mouse was just moved to can be asked at once, as a resting finger
 * does to tell text from the rest.
 * @return (void)
 */
static void test_cursor(void) {
    char url[64];
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_use_processes(b, true);
    Page* p = page_new(b, &host, 400, 300, 1);
    snprintf(url, sizeof url, "http://a.localhost:%d/text", srv_port);
    page_navigate(p, str_c(url));
    CHECK(gives(p, "window.there", "1"));
    CHECK(page_is_far(p));
    page_mouse_move(p, &(MouseInfo){.x = 300, .y = 200});
    CHECK(page_cursor_now(p) == CUR_DEFAULT);
    page_mouse_move(p, &(MouseInfo){.x = 12, .y = 10});
    CHECK(page_cursor_now(p) == CUR_TEXT);
    page_free(p);
    browser_free(b);
}

/**
 * Two browsers, as those of private windows are, have no process in common.
 * @param p (const Page*) of the first
 * @return (void)
 */
static void test_apart(const Page* p) {
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true, .apart = true});
    browser_use_processes(b, true);
    browser_split_frames(b, true);
    Page* q = open_top(b);
    i64 one[2], two[2];
    page_frame_processes(p, one, 2);
    page_frame_processes(q, two, 2);
    CHECK(one[0] != two[0] && page_process(p) != page_process(q));
    CHECK(one[0] == one[1] && two[0] == two[1]);
    page_free(q);
    browser_free(b);
}

/**
 * Write a file of the profile of a test.
 * @param dir (const char*)
 * @param name (const char*)
 * @param text (const char*)
 * @return (void)
 */
static void put_page(const char* dir, const char* name, const char* text) {
    char path[300];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE* f = fopen(path, "w");
    CHECK(f && fputs(text, f) >= 0 && !fclose(f));
}

/**
 * Pages of data: and file: addresses that were typed are in a renderer too, and one file still
 * links to the next.
 * @param b (Browser*)
 * @return (void)
 */
static void test_local(Browser* b) {
    ScratchPath dir;
    char url[320];
    CHECK(scratch_new(dir, "local"));
    put_page(dir, "one.html", "<title>one</title><a href=two.html>on</a>");
    put_page(dir, "two.html", "<title>two</title>");
    put_page(dir, "own.js", "window.own = 1");
    put_page(dir, "three.html", "<title>three</title><script src=own.js></script>");
    Page* p = page_new(b, &host, 400, 300, 1);
    page_navigate(p, S("data:text/html,<title>typed</title><p>x"));
    CHECK(gives(p, "document.title + self.origin", "typednull"));
    CHECK(page_is_far(p) && page_process(p) != (i64)getpid());
    CHECK(gives(p,
                "window.got = window.got || (fetch('file:///etc/hosts').then(() => got = 'read', "
                "() => got = 'refused'), 'asked')",
                "refused"));
    snprintf(url, sizeof url, "file://%s/one.html", dir);
    page_navigate(p, str_c(url));
    CHECK(gives(p, "document.title", "one"));
    CHECK(page_is_far(p));
    CHECK(gives(p, "document.querySelector('a')?.click(), document.title", "two"));
    CHECK(page_is_far(p));
    snprintf(url, sizeof url, "file://%s/three.html", dir);
    page_navigate(p, str_c(url));
    CHECK(gives(p, "document.title + window.own", "three1"));
    page_free(p);
    CHECK(scratch_free(dir));
}

/**
 * Run all of it.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    if (!SANDBOXES)
        return 0;
    media_set_silent(true);
    srv_start(routes);
    snprintf(top_page, sizeof top_page,
             "<body style=margin:0><script>there = 0; heard = []; onmessage = e => "
             "heard.push(e.data); onload = () => there = 1</script><iframe id=f allow=geolocation "
             "style='border:0;display:block' width=100 height=100 "
             "src='http://b.localhost:%d/in'></iframe><div style='position:absolute;left:10px;"
             "top:10px;width:20px;height:20px;background:#f00'></div><iframe id=g width=50 "
             "height=50 src='http://b.localhost:%d/in'></iframe>",
             srv_port, srv_port);
    snprintf(nest_page, sizeof nest_page,
             "<body style=margin:0><iframe style=border:0 width=200 height=200 "
             "src='http://b.localhost:%d/mid'></iframe>",
             srv_port);
    snprintf(mid_page, sizeof mid_page,
             "<body style=margin:0><iframe style=border:0 width=200 height=200 "
             "src='http://a.localhost:%d/deep'></iframe>",
             srv_port);
    use_program(argv[0], "browser-child");
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_use_processes(b, true);
    browser_split_frames(b, true);
    Page* p = open_top(b);
    test_pictures(p);
    test_questions(p);
    test_card(p);
    test_code(p);
    test_outside(p);
    test_apart(p);
    test_card(p);
    test_drag_gone(b);
    test_pace(b);
    page_free(p);
    test_long(b);
    test_local(b);
    browser_free(b);
    test_grant();
    test_cursor();
    sandbox_cool();
    TEST_DONE();
}
