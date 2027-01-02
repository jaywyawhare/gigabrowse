#include "../../src/rtc/relay.h"
#include "../../tools/wptrun_media.h"
#include "../test.h"
#include "engine.h"
#include "livemedia.h"
#include "net.h"
#include "server.h"
#include <math.h>
#include <unistd.h>

static Route routes[] = {{"/a", "text/html", "<body>a", 0, 0, NULL, 0}, {.path = NULL}};

static Browser* B;
static PermState state[PERM__N];

static struct {
    int asks;
    u32 ticket, what, recording;
} H;

/**
 * PageHost.permission.
 * @param ud (void*)
 * @param origin (Str)
 * @param what (Permission)
 * @return (PermState)
 */
static PermState h_permission(void* ud, Str origin, Permission what) {
    UNUSED(ud);
    UNUSED(origin);
    return state[what];
}

/**
 * PageHost.ask.
 * @param ud (void*)
 * @param a (const PageAsk*)
 * @return (bool)
 */
static bool h_ask(void* ud, const PageAsk* a) {
    UNUSED(ud);
    H.asks++;
    H.ticket = a->ticket;
    H.what   = a->what;
    return true;
}

/**
 * PageHost.capture.
 * @param ud (void*)
 * @param what (u32)
 * @return (void)
 */
static void h_capture(void* ud, u32 what) {
    UNUSED(ud);
    H.recording = what;
}

static const PageHost host = {.permission = h_permission,
                              .ask        = h_ask,
                              .devices    = media_devices,
                              .capture    = h_capture,
                              .record     = media_record};

/**
 * Open a page.
 * @param name (const char*) host
 * @return (Page*)
 */
static Page* go(const char* name) {
    Page* p = page_new(B, &host, 800, 600, 1);
    Buf u   = {0};
    buf_printf(&u, "http://%s:%d/a", name, srv_port);
    page_navigate(p, buf_str(&u));
    CHECK(page_run(p, 8000));
    buf_free(&u);
    return p;
}

/**
 * Evaluate a script.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str) valid until the next call
 */
static Str ev(Page* p, const char* js) {
    static Buf b;
    b.n = 0;
    page_eval(p, str_c(js), &b);
    return buf_str(&b);
}

/**
 * Run the body of an async function and return its result, or what was thrown.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str later(Page* p, const char* js) {
    Buf b         = {0};
    const f64 end = now_ms() + 15000;
    buf_printf(&b,
               "window.res = 'pending'; (async () => { %s })().then(v => { res = String(v) }, e => "
               "{ res = e.name + ': ' + e.message }); 1",
               js);
    buf_putc(&b, 0);
    ev(p, b.p);
    buf_free(&b);
    while (str_eq(ev(p, "res"), S("pending")) && now_ms() < end)
        if (page_step(p, 20))
            usleep(1000);
    return ev(p, "res");
}

#define HELP                                                                                       \
    "window.join = (a, b) => { a.onicecandidate = e => b.addIceCandidate(e.candidate || "          \
    "undefined);"                                                                                  \
    " b.onicecandidate = e => a.addIceCandidate(e.candidate || undefined); };"                     \
    "window.swap = async (a, b) => { await a.setLocalDescription(); await "                        \
    "b.setRemoteDescription(a.localDescription); await b.setLocalDescription(); await "            \
    "a.setRemoteDescription(b.localDescription); };"                                               \
    "window.when = (t, e) => new Promise(r => t.addEventListener(e, r, {once: true}));"            \
    "window.until = async (f, ms = 8000) => { const end = performance.now() + ms; while (!(await " \
    "f())) { if (performance.now() > end) throw Error('late: ' + f); await new Promise(r => "      \
    "setTimeout(r, 10)) } };"

/**
 * Stand for a process with the sockets that has ended: there is no way to it.
 * @return (IpcHandle)
 */
static IpcHandle no_sockets(void) { return IPC_NO_HANDLE; }

/**
 * Check that nothing happens before a yes, and what a no does.
 * @return (void)
 */
static void quiet(void) {
    memset(state, 0, sizeof state);
    H       = (typeof(H)){0};
    Page* p = go("localhost");
    ev(p, HELP "1");
    ev(p,
       "window.pc = new RTCPeerConnection({iceServers: [{urls: 'stun:127.0.0.1:9'}]});"
       "window.log = []; pc.onicecandidate = e => log.push(e.candidate ? e.candidate.candidate : "
       "'end'); pc.onicegatheringstatechange = () => log.push(pc.iceGatheringState);"
       "pc.createDataChannel('x'); 1");
    CHECK_STR(later(p,
                    "const o = await pc.createOffer(); await pc.setLocalDescription(o); return "
                    "o.type + pc.signalingState + pc.localDescription.sdp.includes('a=candidate')"),
              S("offerhave-local-offerfalse"));
    page_run(p, 300);
    CHECK(H.asks == 1 && H.what == PERM_BIT(PERM_DIRECT));
    CHECK_STR(ev(p, "log.join() + pc.iceGatheringState"), S("new"));
    state[PERM_DIRECT] = PERM_BLOCK;
    page_answer(p, H.ticket, 0);
    page_run(p, 100);
    CHECK_STR(ev(p, "log.join()"), S("complete,end"));
    state[PERM_DIRECT] = PERM_ALLOW;
    CHECK_STR(later(p,
                    "const q = new RTCPeerConnection(); const l = []; q.onicecandidate = e => "
                    "l.push(e.candidate); q.createDataChannel(''); await q.setLocalDescription(); "
                    "await until(() => q.iceGatheringState == 'complete'); const c = l[0]; const "
                    "ok = l.length == 2 && l[1] === null && c.type == 'host' && "
                    "/^[-0-9a-f]{36}\\.local$/.test(c.address) && c.sdpMid == '0' && "
                    "c.usernameFragment.length == 4 && !/127\\.0\\.0\\.1 \\d+ typ/.test("
                    "q.localDescription.sdp) && q.localDescription.sdp.includes(c.candidate); "
                    "q.close(); return ok + q.signalingState + q.connectionState"),
              S("trueclosedclosed"));
    CHECK(H.asks == 1);
    ev(p, "window.why = ''; navigator.mediaDevices.getUserMedia({video: {width: {min: 100000}}})"
          ".catch(e => why = e.name + e.constraint); 1");
    page_run(p, 100);
    CHECK_STR(ev(p, "why"), S(""));
    CHECK(H.asks == 2 && H.what == PERM_BIT(PERM_CAMERA));
    state[PERM_CAMERA] = PERM_ALLOW;
    page_answer(p, H.ticket, PERM_BIT(PERM_CAMERA));
    page_run(p, 100);
    CHECK_STR(ev(p, "why"), S("OverconstrainedErrorwidth"));
    net_set_dns(browser_net(B), S("https://127.0.0.1:9/dns-query"));
    CHECK(net_dns_hides(browser_net(B), S("stun.example.com")));
    CHECK_STR(later(p, "const q = new RTCPeerConnection({iceServers: [{urls: "
                       "'stun:stun.example.com'}]}); q.createDataChannel(''); const from = "
                       "performance.now(); await q.setLocalDescription(); await until(() => "
                       "q.iceGatheringState == 'complete'); q.close(); return performance.now() - "
                       "from < 1400"),
              S("true"));
    net_set_dns(browser_net(B), S(""));
    CHECK(!net_dns_hides(browser_net(B), S("stun.example.com")));
    static const char tried[] =
        "const q = new RTCPeerConnection({iceServers: [{urls: 'stun:127.0.0.1:3478'}]});"
        "const l = []; q.onicecandidate = e => l.push(e.candidate); "
        "const x = []; q.onicecandidateerror = e => x.push([e instanceof "
        "RTCPeerConnectionIceErrorEvent, e.errorCode, e.url, e.errorText, e.address, "
        "e.port, typeof e.address, typeof e.port, l.length]); "
        "q.createDataChannel(''); await q.setLocalDescription(); await until(() => "
        "q.iceGatheringState == 'complete'); q.close(); return l.length + '' + l[0] + "
        "JSON.stringify(x)";
    net_set_proxy(browser_net(B), S("http://127.0.0.1:9"));
    CHECK_STR(later(p, tried),
              S("1null[[true,701,\"stun:127.0.0.1:3478\",\"Calls are blocked while a proxy is "
                "set.\",null,null,\"object\",\"object\",0]]"));
    net_set_proxy(browser_net(B), S(""));
    rtc_elsewhere(no_sockets);
    CHECK_STR(later(p, tried),
              S("1null[[true,701,\"stun:127.0.0.1:3478\",\"Calls cannot be made now: the process "
                "that opens their connections is silent.\",null,null,\"object\",\"object\",0]]"));
    rtc_else = NULL;
    net_trust_elsewhere(NULL);
    CHECK_STR(
        later(p, "return new RTCPeerConnection({iceServers: [{urls: 'http://x'}]})"),
        S("SyntaxError: Failed to construct 'RTCPeerConnection': 'http://x' is not a valid URL "
          "of a server."));
    page_free(p);
}

/**
 * Check data channels between two connections of a page.
 * @return (void)
 */
static void channels(void) {
    state[PERM_DIRECT] = PERM_ALLOW;
    Page* p            = go("localhost");
    ev(p,
       HELP "window.a = new RTCPeerConnection(); window.b = new RTCPeerConnection(); join(a, b);"
            "window.c = a.createDataChannel('chat', {ordered: false, maxRetransmits: 2, protocol: "
            "'p1'}); window.d = null; b.ondatachannel = e => { d = e.channel; d.got = []; "
            "d.onmessage = m => d.got.push(m.data) }; c.got = []; c.onmessage = m => "
            "c.got.push(m.data); 1");
    CHECK_STR(later(p, "await swap(a, b); await until(() => d && c.readyState == 'open' && "
                       "d.readyState == 'open'); return [d.label, d.ordered, d.maxRetransmits, "
                       "d.protocol, d.id === c.id, a.connectionState, b.connectionState, "
                       "a.sctp.state, a.sctp.maxMessageSize].join()"),
              S("chat,false,2,p1,true,connected,connected,connected,262144"));
    const char* count = "let n = 0; const i = setInterval(() => n++, 20); await new Promise(r => "
                        "setTimeout(r, 1500)); clearInterval(i); return n > 15";
    page_show(p, false);
    CHECK_STR(later(p, count), S("true"));
    page_show(p, true);
    CHECK_STR(later(p, "c.send('hallo \\u{1f600}'); c.send(new Uint8Array([1, 2, 3])); c.send(''); "
                       "d.send('back'); d.binaryType = 'blob'; await until(() => d.got.length == 3 "
                       "&& c.got.length == 1); return d.got[0] + (d.got[1].size || "
                       "d.got[1].byteLength) + (d.got[2] === '') + c.got[0]"),
              S("hallo \xF0\x9F\x98\x80"
                "3trueback"));
    CHECK_STR(later(p,
                    "const e = a.createDataChannel('big'); await when(e, 'open'); const f = await "
                    "new Promise(r => 0 || (b.ondatachannel = null, until(() => 1).then(() => "
                    "r(1)))); let low = 0; e.bufferedAmountLowThreshold = 1000; "
                    "e.onbufferedamountlow = () => low++; for (let i = 0; i < 40; i++) e.send(new "
                    "ArrayBuffer(100000)); const full = e.bufferedAmount; await until(() => "
                    "e.bufferedAmount == 0); return (full > 1e6) + '' + low"),
              S("true1"));
    CHECK_STR(later(p, "try { c.send(new ArrayBuffer(300000)) } catch (e) { return e.name }"),
              S("TypeError"));
    CHECK_STR(later(p, "const w = when(d, 'close'); c.close(); await w; await until(() => "
                       "c.readyState == 'closed'); return d.readyState"),
              S("closed"));
    CHECK_STR(later(p,
                    "const s = [...(await a.getStats()).values()]; return s.filter(x => "
                    "['transport', 'candidate-pair'].includes(x.type)).length + '' + s.some(x => "
                    "x.address || x.ip)"),
              S("2false"));
    CHECK_STR(later(p, "let n = 0; const more = () => { n++; try { "
                       "b.createDataChannel('').onclose = more } catch (e) {} }; more(); const w = "
                       "until(() => b.connectionState != 'connected'); a.close(); await w; "
                       "return a.connectionState + b.connectionState + (n < 5)"),
              S("closeddisconnectedtrue"));
    page_free(p);
}

/**
 * Check that connections end when a proxy is set while they are in use.
 * @return (void)
 */
static void proxied(void) {
    state[PERM_DIRECT] = PERM_ALLOW;
    Page* p            = go("localhost");
    ev(p, HELP "window.a = new RTCPeerConnection(); window.b = new RTCPeerConnection(); join(a, b);"
               "window.c = a.createDataChannel('x'); window.got = 0; b.ondatachannel = e => "
               "e.channel.onmessage = () => got++; 1");
    CHECK_STR(later(p, "await swap(a, b); await until(() => c.readyState == 'open'); c.send('1'); "
                       "await until(() => got == 1); return got"),
              S("1"));
    net_set_proxy(browser_net(B), S("socks5://127.0.0.1:9"));
    CHECK_STR(later(p, "await new Promise(r => setTimeout(r, 1500)); c.send('2'); await new "
                       "Promise(r => setTimeout(r, 500)); return got"),
              S("1"));
    net_set_proxy(browser_net(B), S(""));
    page_free(p);
}

/**
 * Tell whether the pictures of a call can be coded and decoded here: Linux needs x264 and VA-API.
 * @return (bool)
 */
static bool pictures(void) { return media_encodes(CODEC_H264) && media_can(CODEC_H264); }

/**
 * Check a call between two pages with pictures and sound, renegotiation and its end.
 * @return (void)
 */
static void call(void) {
    state[PERM_DIRECT] = PERM_ASK;
    state[PERM_CAMERA] = state[PERM_MICROPHONE] = PERM_ALLOW;
    H                                           = (typeof(H)){0};
    Page* p                                     = go("localhost");
    ev(p, HELP
       "window.v = document.createElement('video'); v.autoplay = true; document.body.append(v);"
       "window.a = new RTCPeerConnection(); window.b = new RTCPeerConnection(); join(a, b);"
       "window.log = []; a.onnegotiationneeded = () => log.push('needed'); b.ontrack = e => { "
       "log.push(e.track.kind + e.streams.length + e.track.muted + e.transceiver.mid); "
       "v.srcObject = e.streams[0] }; 1");
    CHECK_STR(later(p,
                    "window.s = await navigator.mediaDevices.getUserMedia({audio: true, video: "
                    "{width: 640, height: 360}}); for (const t of s.getTracks()) a.addTrack(t, s); "
                    "await new Promise(r => setTimeout(r, 30)); await swap(a, b); return "
                    "log.join()"),
              S("needed,audio1true0,video1true1"));
    if (pictures())
        CHECK_STR(
            later(p, "await until(() => v.videoWidth == 640 && v.readyState == 4 && !v.paused && "
                     "b.getReceivers().every(r => !r.track.muted)); const t = "
                     "b.getReceivers().map(r => r.track.muted); return "
                     "[v.videoWidth, v.videoHeight, t, s.id == v.srcObject.id, "
                     "a.getTransceivers().map(t => t.currentDirection), b.getTransceivers().map(t "
                     "=> t.currentDirection)].join()"),
            S("640,360,false,false,true,sendonly,sendonly,recvonly,recvonly"));
    if (pictures())
        CHECK_STR(
            later(p, "const c = document.createElement('canvas'); c.width = 640; c.height = 360; "
                     "const x = c.getContext('2d'); const near = (i, r, g, b) => { "
                     "x.drawImage(v, 0, 0); const d = x.getImageData(i, 20, 1, 1).data; return "
                     "Math.abs(d[0] - r) + Math.abs(d[1] - g) + Math.abs(d[2] - b) < 60 }; await "
                     "until(() => near(40, 232, 232, 232) && near(440, 207, 74, 74)); return 1"),
            S("1"));
    if (pictures())
        CHECK_STR(
            later(p,
                  "let s, v, a; await until(async () => { s = [...(await "
                  "b.getStats()).values()].filter(x => x.type == 'inbound-rtp'); v = s.find(x => "
                  "x.kind == 'video'); a = s.find(x => x.kind == 'audio'); return v && a && "
                  "v.framesDecoded > 20 && a.packetsReceived > 40 && "
                  "b.getReceivers()[0].getSynchronizationSources()[0]?.audioLevel > .1 }); "
                  "return [s.length, v.packetsLost].join()"),
            S("2,0"));
    CHECK(H.asks == 0 && H.recording);
    CHECK_STR(later(p, "log.length = 0; a.ontrack = e => log.push('a' + e.track.kind); const t = "
                       "b.getTransceivers(); t[0].direction = 'sendrecv'; await "
                       "t[0].sender.replaceTrack(s.getAudioTracks()[0].clone()); await swap(b, a); "
                       "return log.join() + b.getTransceivers()[0].currentDirection"),
              S("aaudiosendrecv"));
    if (pictures())
        CHECK_STR(later(p, "const tr = b.getReceivers()[1].track; const m = when(tr, 'mute'); "
                           "a.removeTrack(a.getSenders()[1]); await swap(a, b); await m; return "
                           "tr.muted + a.getTransceivers()[1].currentDirection + "
                           "v.srcObject.getTracks().length"),
                  S("trueinactive1"));
    if (pictures())
        CHECK_STR(
            later(p, "log.length = 0; await a.getSenders()[1].replaceTrack(s.getVideoTracks()[0]); "
                     "a.getTransceivers()[1].direction = 'sendonly'; await swap(a, b); await "
                     "until(() => !b.getReceivers()[1].track.muted); "
                     "return log.join().replace(/true|false/, '')"),
            S("video11"));
    CHECK_STR(later(p,
                    "const name = () => /ice-ufrag:(\\S+)/.exec(a.localDescription.sdp)[1]; const "
                    "was = name(); a.restartIce(); await swap(a, b); await until(() => "
                    "a.iceConnectionState == 'connected'); await new Promise(r => setTimeout(r, "
                    "300)); return (name() != was) + a.connectionState"),
              S("trueconnected"));
    CHECK_STR(later(p,
                    "const e = when(b.getReceivers()[0].track, 'ended'); "
                    "a.getTransceivers()[0].stop(); await swap(a, b); return "
                    "a.getTransceivers().length + a.localDescription.sdp.match(/m=audio \\d+/)[0]"),
              S("1m=audio 0"));
    ev(p, "s.getTracks().forEach(t => t.stop()); a.close(); b.close(); 1");
    page_run(p, 100);
    page_free(p);
}

/**
 * Check that the section of a sound that was stopped can be used again for a picture, and that of
 * the picture for a sound: neither gets what the other left behind.
 * @return (void)
 */
static void used_again(void) {
    if (!pictures())
        return;
    state[PERM_CAMERA] = state[PERM_MICROPHONE] = PERM_ALLOW;
    Page* p                                     = go("localhost");
    ev(p, HELP
       "window.v = document.createElement('video'); v.autoplay = v.muted = true; "
       "document.body.append(v); window.a = new RTCPeerConnection(); window.b = new "
       "RTCPeerConnection(); join(a, b); b.ontrack = e => { window.now = e; v.srcObject = new "
       "MediaStream([e.track]) }; window.turn = async t => { const x = a.addTransceiver(t); await "
       "swap(a, b); await until(async () => [...(await b.getStats()).values()].some(s => s.type "
       "== 'inbound-rtp' && s.kind == t.kind && s.packetsReceived > 30)); if (t.kind == 'video') "
       "await until(() => v.videoWidth == 320); const say = a.localDescription.sdp.match(/m=\\w+ "
       "\\d/g).join(); x.stop(); await swap(a, b); return say + now.track.kind; }; 1");
    CHECK_STR(later(p,
                    "const s = await navigator.mediaDevices.getUserMedia({audio: true, video: "
                    "{width: 320, height: 180}}); const [m, c] = s.getTracks(); const all = []; "
                    "for (const t of [m, c, m, c]) all.push(await turn(t)); s.getTracks().forEach("
                    "t => t.stop()); a.close(); b.close(); return all.join(' ')"),
              S("m=audio 9audio m=video 9video m=audio 9audio m=video 9video"));
    page_run(p, 100);
    page_free(p);
}

/**
 * Check calls with a telephone at the other end: its sound, its keys, and descriptions of old
 * gateways, which say no more than a number.
 * @return (void)
 */
static void telephone(void) {
    state[PERM_DIRECT] = state[PERM_MICROPHONE] = PERM_ALLOW;
    Page* p                                     = go("localhost");
    ev(p, HELP
       "window.a = new RTCPeerConnection(); window.b = new RTCPeerConnection(); join(a, b); 1");
    CHECK_STR(later(p,
                    "window.s = await navigator.mediaDevices.getUserMedia({audio: true}); "
                    "window.t = a.addTransceiver(s.getTracks()[0]); const all = "
                    "RTCRtpSender.getCapabilities('audio').codecs; const some = all.filter(c => "
                    "/PCMA|telephone/.test(c.mimeType)); t.setCodecPreferences(some); let bad = "
                    "''; for (const l of [[{mimeType: 'audio/x', clockRate: 1}], some.slice(1)]) "
                    "try { t.setCodecPreferences(l) } catch (e) { bad += e.name + ' ' } await "
                    "swap(a, b); return bad + t.sender.getParameters().codecs.map(c => c.mimeType "
                    "+ c.clockRate + c.payloadType)"),
              S("InvalidModificationError InvalidModificationError "
                "audio/PCMA80008,audio/telephone-event48000110,audio/telephone-event8000126"));
    CHECK_STR(later(p, "const r = b.getReceivers()[0]; await until(() => !r.track.muted && "
                       "r.getSynchronizationSources().length && "
                       "r.getSynchronizationSources()[0].audioLevel > .1); const c = [...(await "
                       "b.getStats()).values()].find(x => x.type == 'codec'); return c.mimeType + "
                       "c.clockRate"),
              S("audio/PCMA8000"));
    CHECK_STR(later(p,
                    "const d = t.sender.dtmf, l = []; let bad = ''; try { d.insertDTMF('12x') } "
                    "catch (e) { bad = e.name } const can = d.canInsertDTMF; const over = new "
                    "Promise(r => d.ontonechange = e => { l.push(e.tone + '/' + d.toneBuffer); if "
                    "(!e.tone) r() }); d.insertDTMF('1a#', 80, 40); await over; const i = "
                    "[...(await b.getStats()).values()].find(x => x.type == 'inbound-rtp'); return "
                    "[bad, can, l.join(' '), i.packetsLost, d === t.sender.dtmf].join()"),
              S("InvalidCharacterError,true,1/A# A/# #/ /,0,true"));
    CHECK_STR(
        later(p, "const c = new RTCPeerConnection(); const sdp = b.remoteDescription.sdp.replace(/"
                 "a=(rtpmap|rtcp-fb|fmtp|extmap).*\\r\\n/g, '').replace(/(m=audio.*SAVPF).*/, '$1 "
                 "18 0'); await c.setRemoteDescription({type: 'offer', sdp}); await "
                 "c.setLocalDescription(); const m = /m=audio.*/.exec(c.localDescription.sdp)[0]; "
                 "c.close(); return m + a.addTransceiver('video').sender.dtmf"),
        S("m=audio 9 UDP/TLS/RTP/SAVPF 0null"));
    CHECK_STR(later(p,
                    "const x = new RTCPeerConnection(), y = new RTCPeerConnection(); join(x, y); "
                    "x.addTransceiver('audio'); await x.setLocalDescription(); await "
                    "y.setRemoteDescription(x.localDescription); y.addTrack(s.getTracks()[0]); "
                    "await y.setLocalDescription(); await x.setRemoteDescription({type: 'answer', "
                    "sdp: y.localDescription.sdp.replace(/SAVPF 111 0 8/, 'SAVPF 8')}); const r = "
                    "x.getReceivers()[0]; await until(() => r.getSynchronizationSources().length "
                    "&& r.getSynchronizationSources()[0].audioLevel > .1); const m = "
                    "[...(await x.getStats()).values()].find(i => i.type == 'codec').mimeType; "
                    "x.close(); y.close(); return m"),
              S("audio/PCMA"));
    CHECK_STR(later(p,
                    "const e = when(t.receiver.track, 'ended'); t.stop(); const at = "
                    "t.receiver.track.readyState; await e; const r = b.getTransceivers()[0], f = "
                    "when(r.receiver.track, 'ended'); await a.setLocalDescription(); await "
                    "b.setRemoteDescription(a.localDescription); await f; const now = "
                    "[r.direction, r.mid, b.getSenders().length]; await b.setLocalDescription(); "
                    "await a.setRemoteDescription(b.localDescription); return [at, now, r.mid, "
                    "t.mid, t.currentDirection].join()"),
              S("live,stopped,0,1,,,stopped"));
    ev(p, "s.getTracks().forEach(t => t.stop()); a.close(); b.close(); 1");
    page_run(p, 100);
    page_free(p);
}

/**
 * Check offers that cross, going back, and descriptions that do not fit.
 * @return (void)
 */
static void states(void) {
    state[PERM_DIRECT] = PERM_ALLOW;
    Page* p            = go("localhost");
    ev(p, HELP "window.a = new RTCPeerConnection(); window.b = new RTCPeerConnection(); 1");
    CHECK_STR(later(p, "a.createDataChannel('x'); b.addTransceiver('video'); await "
                       "a.setLocalDescription(); await b.setLocalDescription(); const l = []; "
                       "b.onsignalingstatechange = () => l.push(b.signalingState); await "
                       "b.setRemoteDescription(a.localDescription); await b.setLocalDescription(); "
                       "await a.setRemoteDescription(b.localDescription); return l.join() + "
                       "b.getTransceivers()[0].mid + a.signalingState"),
              S("have-remote-offer,stablenullstable"));
    CHECK_STR(later(p,
                    "await swap(b, a); return b.getTransceivers()[0].mid + "
                    "b.getTransceivers()[0].currentDirection + a.getTransceivers()[0].direction"),
              S("1sendonlyrecvonly"));
    CHECK_STR(later(p,
                    "const x = new RTCPeerConnection(), y = new RTCPeerConnection(); join(x, y); "
                    "x.onicecandidate = e => { const c = e.candidate; setTimeout(() => "
                    "y.addIceCandidate(c || undefined).catch(() => 0), 100) }; y.onicecandidate "
                    "= e => { const c = e.candidate; setTimeout(() => x.addIceCandidate(c || "
                    "undefined).catch(() => 0), 100) }; x.createDataChannel('x'); "
                    "y.createDataChannel('y'); await x.setLocalDescription(); await "
                    "y.setLocalDescription(); await y.setRemoteDescription(x.localDescription); "
                    "await y.setLocalDescription(); await "
                    "x.setRemoteDescription(y.localDescription); await until(() => "
                    "x.connectionState == 'connected' && y.connectionState == 'connected'); "
                    "x.close(); y.close(); return 1"),
              S("1"));
    CHECK_STR(later(p, "const x = new RTCPeerConnection(), y = new RTCPeerConnection(), l = []; "
                       "x.createDataChannel('x'); await x.setLocalDescription(); await "
                       "y.setRemoteDescription(x.localDescription); y.addTransceiver('audio'); "
                       "y.onnegotiationneeded = () => l.push('needed ' + y.signalingState); await "
                       "y.setLocalDescription(); l.push(y.localDescription.type); await until(() "
                       "=> l.length > 1); x.close(); y.close(); return l + ''"),
              S("answer,needed stable"));
    CHECK_STR(later(p, "await a.setRemoteDescription({type: 'answer', sdp: 'v=0'})"),
              S("InvalidStateError: The description does not fit the state."));
    CHECK_STR(later(p, "const q = new RTCPeerConnection(); await q.setRemoteDescription({type: "
                       "'offer', sdp: 'nonsense'})"),
              S("OperationError: Invalid SDP line: nonsense"));
    CHECK_STR(later(p, "const q = new RTCPeerConnection(); await q.addIceCandidate({candidate: "
                       "'candidate:1 1 udp 1 1.2.3.4 5000 typ host', sdpMid: '0'})"),
              S("InvalidStateError: There is no remote description."));
    CHECK_STR(
        later(p, "const q = new RTCPeerConnection(); const h = 'v=0\\r\\no=- 1 1 IN IP4 "
                 "0.0.0.0\\r\\ns=-\\r\\nt=0 0\\r\\na=group:BUNDLE 0 1\\r\\na=ice-ufrag:abcd\\r\\n"
                 "a=ice-pwd:abcdefghijklmnopqrstuvwx\\r\\na=fingerprint:sha-256 ' + "
                 "Array(32).fill('AA').join(':') + '\\r\\na=setup:actpass\\r\\n'; await "
                 "q.setRemoteDescription({type: 'offer', sdp: h + 'm=video 9 UDP/TLS/RTP/SAVPF "
                 "96\\r\\na=mid:0\\r\\na=rtpmap:96 VP8/90000\\r\\nm=audio 9 UDP/TLS/RTP/SAVPF "
                 "109 0\\r\\na=mid:1\\r\\na=rtpmap:109 opus/48000/2\\r\\n'}); await "
                 "q.setLocalDescription(); const s = q.localDescription.sdp; const r = "
                 "[s.includes('m=video 0'), s.includes('SAVPF 109 0\\r\\n'), "
                 "s.includes('BUNDLE 1\\r\\n'), s.includes('setup:active'), "
                 "q.getTransceivers().length].join(); q.close(); return r"),
        S("true,true,true,true,1"));
    CHECK_STR(later(p,
                    "const c = await RTCPeerConnection.generateCertificate({name: 'ECDSA', "
                    "namedCurve: 'P-256'}); const q = new RTCPeerConnection({certificates: [c]}); "
                    "q.createDataChannel(''); const o = await q.createOffer(); return "
                    "o.sdp.toLowerCase().includes(c.getFingerprints()[0].value)"),
              S("true"));
    CHECK_STR(later(p, "const q = new RTCPeerConnection(); return await new Promise(r => "
                       "q.createOffer(o => r('old ' + o.type), r))"),
              S("old offer"));
    page_free(p);
}

/**
 * Check MediaRecorder on what a page records, and play the file in the page.
 * @return (void)
 */
static void recorder(void) {
    state[PERM_CAMERA] = state[PERM_MICROPHONE] = PERM_ALLOW;
    Page* p                                     = go("localhost");
    ev(p, HELP "1");
    static const char* const types[] = {"video/webm", "video/mp4"};
    for (int i = 0; i < 2; i++) {
        if (!media_encodes(CODEC_H264) || !media_encodes(i ? CODEC_AAC : CODEC_OPUS))
            continue;
        char js[2000];
        snprintf(
            js, sizeof js,
            "const s = await navigator.mediaDevices.getUserMedia({audio: true, video: true}); "
            "const r = new MediaRecorder(s, {mimeType: '%s'}); const l = [], parts = []; for "
            "(const e of ['start', 'pause', 'resume', 'stop']) r.addEventListener(e, () => "
            "l.push(e)); r.ondataavailable = e => parts.push(e.data); const over = new "
            "Promise(k => r.onstop = k); r.start(300); await new Promise(k => setTimeout(k, "
            "1200)); r.pause(); r.resume(); s.getTracks().forEach(t => t.stop()); await over; "
            "const f = new Blob(parts, {type: r.mimeType}); const v = "
            "document.createElement('video'); v.muted = true; document.body.append(v); v.src = "
            "URL.createObjectURL(f); let w = 640; if (v.canPlayType(r.mimeType)) { await v.play(); "
            "await until(() => v.currentTime > .3); w = v.videoWidth } "
            "return [l, parts.length > 2, f.size > 2000, w, r.state, "
            "r.mimeType.split(';')[0]].join()",
            types[i]);
        Buf want = {0};
        buf_printf(&want, "start,pause,resume,stop,true,true,640,inactive,%s", types[i]);
        CHECK_STR(later(p, js), buf_str(&want));
        buf_free(&want);
    }
    const bool opus = media_encodes(CODEC_OPUS), aac = media_encodes(CODEC_AAC),
               film = media_encodes(CODEC_H264);
    CHECK_STR(
        later(p, "const s = await navigator.mediaDevices.getUserMedia({audio: true}), found = []; "
                 "for (const mimeType of ['audio/webm', 'audio/mp4'].filter(t => "
                 "MediaRecorder.isTypeSupported(t))) { const r = new "
                 "MediaRecorder(s, {mimeType}), l = []; r.ondataavailable = e => l.push(e.data); "
                 "const over = new Promise(k => r.onstop = k); r.start(); await new Promise(k => "
                 "setTimeout(k, 1000)); r.stop(); await over; const c = new "
                 "OfflineAudioContext(1, 1, 48000); const f = (await c.decodeAudioData(await new "
                 "Blob(l).arrayBuffer())).getChannelData(0); let n = 0, most = 0; for (let i = "
                 "9600; i < 33600; i++) { n += f[i - 1] < 0 && f[i] >= 0; most = Math.max(most, "
                 "Math.abs(f[i])) } found.push(n > 210 && n < 230 && most > .2 && most < .45) } "
                 "s.getTracks()[0].stop(); return found.join()"),
        str_c(opus && aac ? "true,true" : "true"));
    CHECK_STR(ev(p, "[MediaRecorder.isTypeSupported('video/webm;codecs=vp9'), "
                    "MediaRecorder.isTypeSupported('audio/webm;codecs=opus'), "
                    "MediaRecorder.isTypeSupported('audio/ogg'), "
                    "MediaRecorder.isTypeSupported('video/mp4;codecs=\"avc1.42E01E, "
                    "mp4a.40.2\"')].join()"),
              str_c(opus ? (film && aac ? "false,true,false,true" : "false,true,false,false")
                         : (film && aac ? "false,false,false,true" : "false,false,false,false")));
    CHECK_STR(later(p, "const s = await navigator.mediaDevices.getUserMedia({audio: true}); const "
                       "r = new MediaRecorder(s), l = []; r.ondataavailable = e => l.push(e.data); "
                       "r.onstop = () => l.push('stop'); const wait = k => new Promise(f => "
                       "setTimeout(f, k)); r.start(); await wait(300); r.stop(); r.start(); await "
                       "wait(300); const was = r.state; r.stop(); await until(() => l.length == "
                       "4); s.getTracks()[0].stop(); const h = async b => new "
                       "Uint8Array(await b.arrayBuffer())[0]; return [was, r.state, l[1], l[3], "
                       "l[0].size > 500, l[2].size > 500, await h(l[0]), await h(l[2])].join()"),
              S("recording,inactive,stop,stop,true,true,26,26"));
    CHECK_STR(later(p,
                    "const q = new RTCPeerConnection(), M = Map, put = "
                    "M.prototype.set; T = Set; Map = Set = 1; M.prototype.set = 1; const n = "
                    "(await q.getStats()).size + CSS.highlights.size + document.fonts.size + new "
                    "Highlight().size; Map = M; Set = T; M.prototype.set = put; q.close(); "
                    "return n > 1"),
              S("true"));
    page_free(p);
}

/**
 * Check that a copy of a shared screen goes on when the first track is stopped, and that a track
 * that is switched off lets no sound through, however much comes at once.
 * @return (void)
 */
static void copies(void) {
    state[PERM_SCREEN] = PERM_ALLOW;
    Page* p            = go("localhost");
    ev(p, HELP "1");
    const MouseInfo m = {.x = 5, .y = 5};
    page_mouse_button(p, &m, true);
    page_mouse_button(p, &m, false);
    CHECK_STR(later(p, "const s = await navigator.mediaDevices.getDisplayMedia(), t = "
                       "s.getTracks()[0], c = t.clone(); t.stop(); const v = "
                       "document.createElement('video'); v.muted = true; v.srcObject = new "
                       "MediaStream([c]); await v.play(); const say = c.readyState + v.videoWidth; "
                       "c.stop(); return say"),
              S("live640"));
    CHECK(!H.recording);
    page_free(p);
    state[PERM_SCREEN] = PERM_ASK;
    LiveSource *from   = live_new(MEDIA_AUDIO, NULL, NULL),
               *to     = live_fitted(from, &(LiveFit){0}, NULL, NULL);
    f32* loud          = xcalloc(LIVE_RATE, 2 * sizeof *loud);
    for (int i = 0; i < LIVE_RATE * 2; i++)
        loud[i] = .5f;
    live_shut(to, true);
    live_sound(from, loud, LIVE_RATE, 2);
    CHECK(live_level(to) <= 0);
    live_shut(to, false);
    live_sound(from, loud, LIVE_RATE, 2);
    CHECK(live_level(to) > .4);
    live_unref(to);
    live_unref(from);
    free(loud);
}

/**
 * Check canvases that are filmed, and sound that goes from a microphone through Web Audio into
 * another track.
 * @return (void)
 */
static void made_here(void) {
    state[PERM_MICROPHONE] = PERM_ALLOW;
    Page* p                = go("localhost");
    ev(p, HELP "1");
    web_sound_unasked(true);
    CHECK_STR(
        later(p,
              "const c = document.createElement('canvas'), x = c.getContext('2d'); c.width = "
              "64; c.height = 48; x.fillStyle = 'red'; x.fillRect(0, 0, 64, 48); const s = "
              "c.captureStream(), t = s.getVideoTracks()[0]; const v = "
              "document.createElement('video'); v.muted = true; v.srcObject = s; await v.play(); "
              "const d = document.createElement('canvas').getContext('2d'); d.drawImage(v, 0, "
              "0); const a = d.getImageData(9, 9, 1, 1).data; x.fillStyle = 'blue'; "
              "x.fillRect(0, 0, 64, 48); await until(() => { d.drawImage(v, 0, 0); return "
              "d.getImageData(9, 9, 1, 1).data[2] == 255 }); const kind = t instanceof "
              "CanvasCaptureMediaStreamTrack && t.canvas == c; t.stop(); return [a[0], a[2], "
              "v.videoWidth, v.videoHeight, kind, c.captureStream(0).active] + ''"),
        S("255,0,64,48,true,true"));
    CHECK_STR(
        later(p,
              "const m = await navigator.mediaDevices.getUserMedia({audio: true}), c = new "
              "AudioContext({sampleRate: 44100}), to = c.createMediaStreamDestination(), an = "
              "c.createAnalyser(); c.createMediaStreamSource(m).connect(to); "
              "c.createMediaStreamSource(to.stream).connect(an); const f = new "
              "Float32Array(an.fftSize); /* the first moments have gaps, until enough has gathered "
              "*/ await until(() => { an.getFloatTimeDomainData(f); let n = 0, bent = 0; for (let "
              "i = 2; i < f.length; i++) { n += f[i - 1] < 0 && f[i] >= 0; bent += Math.abs(f[i] - "
              "2 * f[i - 1] + f[i - 2]) > .01; } return !bent && (n == 20 || n == 21) }); "
              "m.getTracks()[0].stop(); await until(() => { an.getFloatTimeDomainData(f); return "
              "Math.max(...f) < .01 }); c.close(); return true"),
        S("true"));
    web_sound_unasked(false);
    page_free(p);
}

/**
 * Check two cameras at once, the size and the rate of each as constraints choose them, and what
 * the tracks say they got.
 * @return (void)
 */
static void cameras(void) {
    state[PERM_CAMERA] = PERM_ALLOW;
    Page* p            = go("localhost");
    ev(p, HELP "window.get = async v => (await navigator.mediaDevices.getUserMedia({video: v}))"
               ".getVideoTracks()[0]; window.say = t => { const s = t.getSettings(); return "
               "[t.label, s.width, s.height, s.frameRate, s.facingMode].join() }; 1");
    CHECK_STR(later(p, "return say(await get(true))"), S("Test Camera,640,480,30,user"));
    CHECK_STR(later(p, "return say(await get({width: 1280, height: 720, frameRate: 60}))"),
              S("Test Camera,1280,720,60,user"));
    CHECK_STR(later(p, "return say(await get({width: {exact: 800}, height: {exact: 600}}))"),
              S("Test Camera,800,600,30,user"));
    CHECK_STR(later(p, "return say(await get({width: {max: 320}, frameRate: {max: 10}}))"),
              S("Test Camera,320,240,10,user"));
    CHECK_STR(later(p, "return say(await get({facingMode: 'environment'}))"),
              S("Second Camera,640,480,30,environment"));
    CHECK_STR(later(p, "return say(await get({facingMode: {exact: 'environment'}, width: 1280, "
                       "height: 720}))"),
              S("Second Camera,1280,720,15,environment"));
    CHECK_STR(later(p, "return say(await get({width: {min: 1600}}))"),
              S("Test Camera,1600,900,30,user"));
    CHECK_STR(later(p, "return get({width: {min: 1920}, frameRate: {min: 60}}).then(() => 'had', "
                       "e => e.constraint)"),
              S("width"));
    CHECK_STR(later(p, "return get({frameRate: {exact: 120}}).then(() => 'had', e => "
                       "e.constraint)"),
              S("frameRate"));
    CHECK_STR(later(p, "const c = (await get(true)).getCapabilities(); return [c.width.max, "
                       "c.height.max, c.frameRate.max, c.facingMode].join()"),
              S("1920,1080,60,user"));
    CHECK_STR(later(p, "const t = await get(true); await t.applyConstraints({width: 1920, height: "
                       "1080}); const v = document.createElement('video'); v.muted = true; "
                       "v.srcObject = new MediaStream([t]); await v.play(); await until(() => "
                       "v.videoWidth == 1920); return say(t)"),
              S("Test Camera,1920,1080,30,user"));
    CHECK_STR(later(p,
                    "const all = (await navigator.mediaDevices.enumerateDevices()).filter(d => "
                    "d.kind == 'videoinput'); const seen = []; for (const d of all) { const t = "
                    "await get({deviceId: {exact: d.deviceId}}); const v = "
                    "document.createElement('video'); v.muted = true; v.srcObject = new "
                    "MediaStream([t]); await v.play(); await until(() => v.videoWidth); const k = "
                    "document.createElement('canvas').getContext('2d'); k.drawImage(v, 0, 0); "
                    "seen.push([t.readyState, t.getSettings().deviceId == d.deviceId, "
                    "k.getImageData(5, 5, 1, 1).data[0] > 128]) } return seen.join(' ')"),
              S("live,true,true live,true,false"));
    page_free(p);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    srv_start(routes);
    plat_media_init();
    media_set_silent(true);
    services_pretend();
    B = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    quiet();
    channels();
    proxied();
    call();
    used_again();
    telephone();
    states();
    recorder();
    copies();
    made_here();
    cameras();
    browser_free(B);
    CHECK(!pretended.recording);
    TEST_DONE();
}
