#include "children.h"
#include "engine.h"
#include "web.h"
#include "paint.h"
#define Origin NetOrigin
#define LEN_NONE NET_LEN_NONE
#include "../net/wt_server.h"
#undef Origin
#undef LEN_NONE
#include "../test.h"

static WtSrv g_server;
static Buf g_html;
static char g_pin[200];
static Buf g_told;

#define SCRIPT                                                                                     \
    "const enc = s => new TextEncoder().encode(s);\n"                                              \
    "const all = async r => { let s = ''; const d = new TextDecoder(); for (const g = "            \
    "r.getReader();;) { const {value, done} = await g.read(); if (done) return s; s += "           \
    "d.decode(value, {stream: true}); } };\n"                                                      \
    "const first = async r => { const g = r.getReader(); const v = (await g.read()).value; "       \
    "g.releaseLock(); return v; };\n"                                                              \
    "const failed = p => p.then(() => 'no failure', e => [e.constructor.name, e.source, "          \
    "e.streamErrorCode].join());\n"                                                                \
    "const make = (path, o) => new WebTransport(at + path, o);\n"                                  \
    "const send = async (w, s) => { const x = w.getWriter(); await x.write(enc(s)); await "        \
    "x.close(); };\n"                                                                              \
    "const tests = {\n"                                                                            \
    "async streams() {\n"                                                                          \
    "  const t = make('/echo'); await t.ready;\n"                                                  \
    "  const b = await t.createBidirectionalStream(); await send(b.writable, 'hello');\n"          \
    "  const u = await t.createUnidirectionalStream(); await send(u, ' one way');\n"               \
    "  const s = await first(t.incomingUnidirectionalStreams);\n"                                  \
    "  return [await all(b.readable), await all(s), t.reliability, b.writable instanceof "         \
    "WebTransportSendStream, s instanceof WebTransportReceiveStream, s instanceof "                \
    "ReadableStream].join(); },\n"                                                                 \
    "async large() {\n"                                                                            \
    "  const t = make('/echo'); await t.ready;\n"                                                  \
    "  const b = await t.createBidirectionalStream(), n = 160, w = b.writable.getWriter();\n"      \
    "  const read = (async () => { let got = 0, bad = 0; for await (const c of b.readable) "       \
    "for (const x of c) bad += x !== (got++ % 65536 & 255); return [got, bad].join(); })();\n"     \
    "  const chunk = new Uint8Array(65536).map((_, i) => i & 255);\n"                              \
    "  for (let i = 0; i < n; i++) await w.write(chunk); await w.close(); return read; },\n"       \
    "async datagrams() {\n"                                                                        \
    "  const t = make('/echo'); await t.ready; const w = t.datagrams.writable.getWriter();\n"      \
    "  await w.write(enc('dg')); await "                                                           \
    "t.datagrams.createWritable().getWriter().write(enc('2'));\n"                                  \
    "  const r = t.datagrams.readable.getReader(), d = new TextDecoder();\n"                       \
    "  const a = d.decode((await r.read()).value), b = d.decode((await r.read()).value);\n"        \
    "  return [a, b, t.datagrams.maxDatagramSize > 1000].join(); },\n"                             \
    "async reset() {\n"                                                                            \
    "  const t = make('/echo'); await t.ready;\n"                                                  \
    "  const a = await t.createBidirectionalStream(), b = await t.createBidirectionalStream();\n"  \
    "  a.writable.getWriter().write(enc('RESET')); const w = b.writable.getWriter(); "             \
    "w.write(enc('STOP'));\n"                                                                      \
    "  const x = await failed(a.readable.getReader().read()), y = await failed(w.closed);\n"       \
    "  const c = await t.createBidirectionalStream(); await c.writable.abort(new "                 \
    "WebTransportError('', {streamErrorCode: 5}));\n"                                              \
    "  const z = new TextDecoder().decode(await first(t.datagrams.readable));\n"                   \
    "  return [x, y, z].join(' '); },\n"                                                           \
    "async close() {\n"                                                                            \
    "  const t = make('/echo'); await t.ready; const b = await t.createBidirectionalStream();\n"   \
    "  const read = failed(b.readable.getReader().read()), ins = "                                 \
    "t.incomingBidirectionalStreams.getReader().read();\n"                                         \
    "  t.close({closeCode: 3, reason: 'done'}); const i = await t.closed;\n"                       \
    "  return [i.closeCode, i.reason, await read, (await ins).done, await "                        \
    "t.createUnidirectionalStream().catch(e => e.name)].join(); },\n"                              \
    "async asked() {\n"                                                                            \
    "  const t = make('/echo', {headers: {'x-mine': 'yes', Cookie: 'no', 'wt-x': 'no'}, "          \
    "protocols: ['one', 'two']});\n"                                                               \
    "  const before = t.responseHeaders; await t.ready;\n"                                         \
    "  const bad = [['a', 'a'], [''], ['\\u00e9']].map(p => { try { make('/', {protocols: p}); } " \
    "catch (e) { return e.name; } });\n"                                                           \
    "  return [before, t.protocol, t.responseHeaders.get('x-answer'), "                            \
    "t.responseHeaders.has('set-cookie'), ...bad].join(); },\n"                                    \
    "async pinned() {\n"                                                                           \
    "  const t = make('/echo', {serverCertificateHashes: [{algorithm: 'SHA-256', value: "          \
    "pin}]});\n"                                                                                   \
    "  await t.ready; const b = await t.createBidirectionalStream(); await send(b.writable, "      \
    "'by hash'); const got = await all(b.readable); t.close();\n"                                  \
    "  const no = await failed(make('/echo', {serverCertificateHashes: [{algorithm: 'sha-256', "   \
    "value: new Uint8Array(32)}]}).ready);\n"                                                      \
    "  return [got, no].join(); },\n"                                                              \
    "async counted() {\n"                                                                          \
    "  const t = make('/echo'), early = t.getStats(); await t.ready; await early;\n"               \
    "  const b = await t.createBidirectionalStream(); await send(b.writable, 'x'.repeat(5000));\n" \
    "  await all(b.readable); const s = await t.getStats(); t.close();\n"                          \
    "  const late = await t.getStats().catch(e => e.name);\n"                                      \
    "  return [s.bytesSent > 5000, s.bytesReceived > 5000, s.packetsSent > 4, s.smoothedRtt > 0, " \
    "s.bytesAcknowledged > 0, s.datagrams.lostOutgoing >= 0, late].join(); },\n"                   \
    "async ordered() {\n"                                                                          \
    "  const t = make('/echo'); await t.ready; const g = t.createSendGroup();\n"                   \
    "  const b = await t.createBidirectionalStream({sendOrder: 5, sendGroup: g}), w = "            \
    "b.writable;\n"                                                                                \
    "  const was = [w.sendOrder, w.sendGroup === g]; w.sendOrder = -3; w.sendGroup = null;\n"      \
    "  const other = make('/echo'); await other.ready; let no;\n"                                  \
    "  try { w.sendGroup = other.createSendGroup(); } catch (e) { no = e.name; }\n"                \
    "  await send(w, 'in order'); const got = await all(b.readable);\n"                            \
    "  return [...was, w.sendOrder, w.sendGroup, no, got].join(); },\n"                            \
    "async moved() {\n"                                                                            \
    "  const t = make('/echo'); await t.ready; const b = await t.createBidirectionalStream();\n"   \
    "  const c = new MessageChannel(), got = new Promise(r => c.port2.onmessage = e => "           \
    "r(e.data));\n"                                                                                \
    "  c.port1.postMessage([b.writable, b.readable], [b.writable, b.readable]);\n"                 \
    "  const [w, r] = await got; await send(w, 'moved');\n"                                        \
    "  return [w instanceof WebTransportSendStream, r instanceof WebTransportReceiveStream, "      \
    "await all(r), w.sendOrder].join(); },\n"                                                      \
    "async closed() {\n"                                                                           \
    "  const t = make('/close'); const i = await t.closed; return [i.closeCode, "                  \
    "i.reason].join(); "                                                                           \
    "},\n"                                                                                         \
    "async pushed() {\n"                                                                           \
    "  const t = make('/push'); await t.ready;\n"                                                  \
    "  const b = await first(t.incomingBidirectionalStreams), w = b.writable.getWriter();\n"       \
    "  const r = b.readable.getReader(), d = new TextDecoder(); let s = d.decode((await "          \
    "r.read()).value);\n"                                                                          \
    "  await w.write(enc('pong')); while (s.length < 8) s += d.decode((await r.read()).value);\n"  \
    "  return s; },\n"                                                                             \
    "async refused() {\n"                                                                          \
    "  const t = make('/deny');\n"                                                                 \
    "  const a = await failed(t.ready), b = await failed(t.closed);\n"                             \
    "  const names = ['http://localhost/', at + '/#x'].map(u => { try { new WebTransport(u); } "   \
    "catch (e) { return e.name; } });\n"                                                           \
    "  let h; try { make('/', {allowPooling: true, serverCertificateHashes: [{algorithm: "         \
    "'sha-256', value: new Uint8Array(32)}]}); } catch (e) { h = e.name; }\n"                      \
    "  return [a, b, ...names, h].join(' '); },\n"                                                 \
    "async worker() {\n"                                                                           \
    "  const code = `onmessage = async e => { const t = new WebTransport(e.data); await t.ready; " \
    "const b = await t.createBidirectionalStream(), w = b.writable.getWriter(); "                  \
    "await w.write(new TextEncoder().encode('from a worker')); await w.close(); "                  \
    "postMessage(await new Response(b.readable).text()); t.close(); }`;\n"                         \
    "  const w = new Worker(URL.createObjectURL(new Blob([code]))); w.postMessage(at + "           \
    "'/echo');\n"                                                                                  \
    "  return new Promise(r => w.onmessage = e => r(e.data)); },\n"                                \
    "async policy() {\n"                                                                           \
    "  const m = document.createElement('meta'); m.httpEquiv = 'Content-Security-Policy';\n"       \
    "  m.content = \"connect-src 'none'\"; document.head.append(m);\n"                             \
    "  return failed(make('/echo').ready); },\n"                                                   \
    "async blocked() { return failed(make('/blocked').ready); },\n"                                \
    "};\n"                                                                                         \
    "const run = n => { document.title = ''; tests[n]().then(v => document.title = v, e => "       \
    "document.title = 'threw ' + e + ' ' + e.stack); };\n"

/**
 * Serve the page of the cases.
 * @param p (Peer*)
 * @return (void)
 */
static void serve_page(Peer* p) {
    Buf carry = {0}, o = {0};
    SReq r;
    while (!atomic_load(&p->s->stop) && peer_request(p, &r, &carry)) {
        o.n = 0;
        buf_printf(&o, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: %zu\r\n\r\n",
                   g_html.n);
        buf_puts(&o, buf_str(&g_html));
        peer_write(p, buf_str(&o));
        sreq_free(&r);
    }
    buf_free(&carry);
    buf_free(&o);
}

/**
 * Run one of the scripted cases and check what it says.
 * @param p (Page*)
 * @param name (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void says(Page* p, const char* name, const char* want) {
    char js[64];
    Buf t      = {0};
    Surface* s = surface_new(5, 5);
    snprintf(js, sizeof js, "run('%s')", name);
    page_eval(p, str_c(js), &t);
    for (const f64 end = now_ms() + 20000; now_ms() < end;) {
        page_step(p, 2);
        page_paint(p, s);
        t.n = 0;
        page_eval(p, S("document.title"), &t);
        if (t.n)
            break;
        os_sleep(1);
    }
    CHECK_STR(buf_str(&t), str_c(want));
    surface_free(s);
    buf_free(&t);
}

/**
 * PageHost.block: the lists forbid one address as a transport.
 * @param ud (void*)
 * @param url (Str)
 * @param dest (Str)
 * @return (bool)
 */
static bool h_block(void* ud, Str url, Str dest) {
    return str_eq(dest, S("webtransport")) && str_ends(url, S("/blocked"));
}

/**
 * WebWatch.socket: note what developer tools hear of sessions.
 * @param ud (void*)
 * @param w (Web*)
 * @param n (const WebSocketNews*)
 * @return (void)
 */
static void h_socket(void* ud, Web* w, const WebSocketNews* n) {
    static const char* const phases[] = {"new", "open", "sent", "got", "failed", "over"};
    UNUSED(ud);
    UNUSED(w);
    if (n->session)
        buf_printf(&g_told, "%s ", phases[n->what]);
}

/**
 * Run all cases in a browser.
 * @param far (bool) with the page in a renderer process
 * @param get_only (bool) a browser that may only read, which gets no session
 * @return (void)
 */
static void run(bool far, bool get_only) {
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true, .get_only = get_only});
    browser_use_processes(b, far);
    Page* p = page_new(b, &(PageHost){.block = h_block}, 400, 300, 1);
    Srv web;
    g_html.n = 0;
    buf_printf(&g_html,
               "<head><title>loaded</title></head><script>const at = "
               "'https://localhost:%d';\nconst pin = new Uint8Array([%s]);\n%s</script>",
               g_server.port, g_pin, SCRIPT);
    srv_start(&web, serve_page, NULL);
    char url[64];
    snprintf(url, sizeof url, "http://localhost:%d/", web.port);
    page_navigate(p, str_c(url));
    CHECK(page_run(p, 8000));
    const int sessions = atomic_load(&g_server.sessions);
    if (get_only) {
        says(p, "blocked", "WebTransportError,session,");
        says(p, "policy", "WebTransportError,session,");
        CHECK(atomic_load(&g_server.sessions) == sessions);
        page_free(p);
        browser_free(b);
        srv_stop(&web);
        return;
    }
    says(p, "blocked", "WebTransportError,session,");
    CHECK(atomic_load(&g_server.sessions) == sessions);
    says(p, "streams", "hello, one way,supports-unreliable,true,true,true");
    says(p, "large", "10485760,0");
    says(p, "datagrams", "dg,2,true");
    says(p, "reset", "WebTransportError,stream,42 WebTransportError,stream,43 reset:52e4a40fa8e0");
    says(p, "close", "3,done,WebTransportError,session,,true,InvalidStateError");
    for (const f64 end = now_ms() + 5000; atomic_load(&g_server.close_code) != 3 && now_ms() < end;)
        page_step(p, 2);
    CHECK(atomic_load(&g_server.close_code) == 3);
    static const WebWatch watch = {.socket = h_socket};
    web_watch                   = &watch;
    g_told.n                    = 0;
    says(p, "closed", "7,bye");
    CHECK(far || str_eq(buf_str(&g_told), S("new open over ")));
    web_watch = NULL;
    says(p, "ordered", "5,true,-3,,InvalidStateError,in order");
    says(p, "moved", "true,true,moved,0");
    says(p, "counted", "true,true,true,true,true,true,InvalidStateError");
    says(p, "pinned", "by hash,WebTransportError,session,");
    says(p, "asked", ",two,here,false,SyntaxError,SyntaxError,SyntaxError");
    CHECK(strstr(g_server.heads, "x-mine: yes\n") && !strstr(g_server.heads, "ookie: no") &&
          !strstr(g_server.heads, "wt-x") &&
          strstr(g_server.heads, "wt-available-protocols: \"one\", \"two\"\n"));
    says(p, "pushed", "pingpong");
    says(p, "refused",
         "WebTransportError,session, WebTransportError,session, SyntaxError SyntaxError "
         "NotSupportedError");
    says(p, "worker", "from a worker");
    says(p, "policy", "WebTransportError,session,");
    CHECK(page_is_far(p) == far);
    page_free(p);
    browser_free(b);
    srv_stop(&web);
}

/**
 * Run the WebTransport API against a server on this machine, with the page here and in a renderer.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    Cert c = make_cert("localhost", "DNS:localhost", NULL, -3600, 3600);
    u8 sum[32];
    unsigned n = 0;
    CHECK(X509_digest(c.x, EVP_sha256(), sum, &n) && n == 32);
    for (size_t i = 0, at = 0; i < n; i++)
        at += (size_t)snprintf(g_pin + at, sizeof g_pin - at, "%d,", sum[i]);
    use_program(argv[0], "browser-child");
    for (int far = 0; far < 2; far++) {
        wts_start(&g_server, &c);
        run(far, false);
        run(far, true);
        wts_stop(&g_server);
    }
    cert_free(&c);
    buf_free(&g_html);
    buf_free(&g_told);
    sandbox_cool();
    TEST_DONE();
}
