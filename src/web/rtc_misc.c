#include "rtc_web.h"

const char* const rtc_sdp_types[] = {[WE_RTCSdpType_offer]    = "offer",
                                     [WE_RTCSdpType_pranswer] = "pranswer",
                                     [WE_RTCSdpType_answer]   = "answer",
                                     [WE_RTCSdpType_rollback] = "rollback"};

typedef struct Description {
    WebObj o;
    JSValue type, sdp;
} Description;

/**
 * Tracer of RTCSessionDescription.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void description_trace(JSTracer* t, void* p) {
    js_trace(t, ((Description*)p)->type);
    js_trace(t, ((Description*)p)->sdp);
}

WEB_CLASS(RTCSessionDescription, .trace = description_trace);

/**
 * Make a description.
 * @param w (Web*)
 * @param type (const char*)
 * @param sdp (Str)
 * @return (JSValue)
 */
JSValue rtc_description(Web* w, const char* type, Str sdp) {
    Description* d = web_obj_new(w, WI_RTCSessionDescription, sizeof *d);
    JSValue self   = SELF(d);
    d->sdp         = JS_NULL;
    d->type        = web_str(w, str_c(type));
    d->sdp         = web_str(w, sdp);
    HOLD(self);
    return self;
}

/**
 * Tell whether a description says something.
 * @param v (JSValue) RTCSessionDescription
 * @param type (const char*)
 * @param sdp (Str)
 * @return (bool)
 */
bool rtc_description_is(JSValue v, const char* type, Str sdp) {
    const Description* d = OP(v);
    JSContext* cx        = d->o.w->cx;
    return str_eq(js_str_atomic(cx, d->type), str_c(type)) &&
           str_eq(js_str_atomic(cx, d->sdp), sdp);
}

WEB_CTOR(RTCSessionDescription) {
    Description* d = web_obj_new_ctor(w, sizeof *d);
    if (!d)
        return JS_EXCEPTION;
    const WVal* i = w->a[0].dict;
    d->sdp        = JS_NULL;
    d->type       = web_str(w->w, str_c(rtc_sdp_types[i[WD_RTCSessionDescriptionInit_type].e]));
    d->sdp        = web_str(w->w, i[WD_RTCSessionDescriptionInit_sdp].s);
    return SELF(d);
}

WEB_GET(RTCSessionDescription, type) { return ((Description*)w->self)->type; }

WEB_GET(RTCSessionDescription, sdp) { return ((Description*)w->self)->sdp; }

WEB_OP(RTCSessionDescription, toJSON) { return web_default_tojson(w); }

typedef struct Candidate {
    WebObj o;
    JSValue text, mid, line, name;
} Candidate;

/**
 * Tracer of RTCIceCandidate.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void candidate_trace(JSTracer* t, void* p) {
    const Candidate* c = p;
    js_trace(t, c->text);
    js_trace(t, c->mid);
    js_trace(t, c->line);
    js_trace(t, c->name);
}

WEB_CLASS(RTCIceCandidate, .trace = candidate_trace);
#define CANDIDATE ((Candidate*)w->self)

/**
 * Make a candidate.
 * @param w (Web*)
 * @param text (Str)
 * @param mid (Str)
 * @param line (int)
 * @param name (Str) ufrag
 * @return (JSValue)
 */
JSValue rtc_candidate_new(Web* w, Str text, Str mid, int line, Str name) {
    Candidate* c = web_obj_new(w, WI_RTCIceCandidate, sizeof *c);
    JSValue self = SELF(c);
    c->text = c->mid = c->name = JS_NULL;
    c->line                    = js_int(line);
    c->text                    = web_str(w, text);
    c->mid                     = web_str(w, mid);
    c->name                    = web_str(w, name);
    HOLD(self);
    return self;
}

WEB_CTOR(RTCIceCandidate) {
    const WVal* d    = w->a[0].dict;
    const WVal *mid  = &d[WD_RTCLocalIceCandidateInit_sdpMid],
               *line = &d[WD_RTCLocalIceCandidateInit_sdpMLineIndex],
               *name = &d[WD_RTCLocalIceCandidateInit_usernameFragment];
    if (mid->kind == WT_UNDEF && line->kind == WT_UNDEF)
        return web_type_error(w, "sdpMid and sdpMLineIndex are both null.");
    Candidate* c = web_obj_new_ctor(w, sizeof *c);
    if (!c)
        return JS_EXCEPTION;
    c->text = c->mid = c->name = JS_NULL;
    c->line                    = line->kind == WT_UNDEF ? JS_NULL : js_int((int)line->u);
    c->text                    = web_str(w->w, d[WD_RTCLocalIceCandidateInit_candidate].s);
    c->mid                     = mid->kind == WT_UNDEF ? JS_NULL : web_str(w->w, mid->s);
    c->name                    = name->kind == WT_UNDEF ? JS_NULL : web_str(w->w, name->s);
    return SELF(c);
}

WEB_GET(RTCIceCandidate, candidate) { return CANDIDATE->text; }

WEB_GET(RTCIceCandidate, sdpMid) { return CANDIDATE->mid; }

WEB_GET(RTCIceCandidate, sdpMLineIndex) { return CANDIDATE->line; }

WEB_GET(RTCIceCandidate, usernameFragment) { return CANDIDATE->name; }

WEB_OP(RTCIceCandidate, toJSON) {
    JSValue o = js_object(w->cx);
    js_set(w->cx, o, S("candidate"), CANDIDATE->text);
    js_set(w->cx, o, S("sdpMid"), CANDIDATE->mid);
    js_set(w->cx, o, S("sdpMLineIndex"), CANDIDATE->line);
    js_set(w->cx, o, S("usernameFragment"), CANDIDATE->name);
    return o;
}

/**
 * Return a word of a candidate, or the one behind a key such as "typ".
 * @param w (WCall*)
 * @param at (int) number of the word
 * @param key (const char*) or NULL
 * @return (Str) empty when it is not there
 */
static Str word(WCall* w, int at, const char* key) {
    Str s = js_to_str(w->cx, CANDIDATE->text, &w->ar);
    if (!str_starts(s, S("candidate:")) || str_find(s, S(" typ ")) < 0)
        return S("");
    bool next = false;
    for (int i = 0; s.n; i++) {
        const ptrdiff_t end = str_find_ch(s, ' ');
        const Str one       = end < 0 ? s : str_sub(s, 0, (size_t)end);
        s                   = end < 0 ? S("") : str_sub(s, (size_t)end + 1, s.n);
        if (key ? next : i == at)
            return one;
        next = key && i >= 6 && str_eq(one, str_c(key));
    }
    return S("");
}

/**
 * Return a word as a string or a number; null when it is not there.
 * @param w (WCall*)
 * @param s (Str)
 * @param numeric (bool)
 * @return (JSValue)
 */
static JSValue word_js(WCall* w, Str s, bool numeric) {
    f64 v;
    if (!s.n)
        return JS_NULL;
    return !numeric ? web_str(w->w, s) : web_parse_double(s, &v) ? js_number(v) : JS_NULL;
}

WEB_GET(RTCIceCandidate, foundation) {
    const Str s = word(w, 0, NULL);
    return word_js(w, str_starts(s, S("candidate:")) ? str_sub(s, 10, s.n) : S(""), false);
}

WEB_GET(RTCIceCandidate, component) {
    const Str s = word(w, 1, NULL);
    return !s.n ? JS_NULL : web_str(w->w, str_eq(s, S("2")) ? S("rtcp") : S("rtp"));
}

WEB_GET(RTCIceCandidate, protocol) {
    const Str s = word(w, 2, NULL);
    return !s.n ? JS_NULL : web_str(w->w, str_ieq(s, S("tcp")) ? S("tcp") : S("udp"));
}

WEB_GET(RTCIceCandidate, priority) { return word_js(w, word(w, 3, NULL), true); }

WEB_GET(RTCIceCandidate, address) { return word_js(w, word(w, 4, NULL), false); }

WEB_GET(RTCIceCandidate, port) { return word_js(w, word(w, 5, NULL), true); }

WEB_GET(RTCIceCandidate, type) { return word_js(w, word(w, 7, NULL), false); }

WEB_GET(RTCIceCandidate, tcpType) { return word_js(w, word(w, 0, "tcptype"), false); }

WEB_GET(RTCIceCandidate, relatedAddress) { return word_js(w, word(w, 0, "raddr"), false); }

WEB_GET(RTCIceCandidate, relatedPort) { return word_js(w, word(w, 0, "rport"), true); }

WEB_CTOR(RTCPeerConnectionIceEvent) { return web_event_constructor(w); }

WEB_CTOR(RTCPeerConnectionIceErrorEvent) { return web_event_constructor(w); }

WEB_CTOR(RTCTrackEvent) { return web_event_constructor(w); }

WEB_CTOR(RTCErrorEvent) { return web_event_constructor(w); }

WEB_CTOR(RTCDataChannelEvent) { return web_event_constructor(w); }

typedef struct Certificate {
    WebObj o;
    RtcIdentity* identity;
    f64 expires;
} Certificate;

/**
 * Finalizer of RTCCertificate.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void certificate_done(JSRuntime* rt, void* p) {
    rtc_identity_unref(((Certificate*)p)->identity);
}

WEB_CLASS(RTCCertificate, .finalize = certificate_done);

/**
 * Wrap a certificate for script.
 * @param w (Web*)
 * @param c (RtcIdentity*) taken
 * @return (JSValue)
 */
JSValue rtc_certificate_new(Web* w, RtcIdentity* c) {
    Certificate* o = web_obj_new(w, WI_RTCCertificate, sizeof *o);
    o->identity    = c;
    o->expires     = wall_ms() + 30. * 86400000;
    return SELF(o);
}

/**
 * Return the certificate behind an object.
 * @param v (JSValue)
 * @return (RtcIdentity*) with a reference, or NULL
 */
RtcIdentity* rtc_certificate_identity(JSValue v) {
    const Certificate* c = web_unwrap(v, WI_RTCCertificate);
    return c && c->expires > wall_ms() ? rtc_identity_ref(c->identity) : NULL;
}

WEB_GET(RTCCertificate, expires) { return js_number(((Certificate*)w->self)->expires); }

WEB_OP(RTCCertificate, getFingerprints) {
    Buf b     = {0};
    JSValue o = js_object(w->cx), all = js_array(w->cx, NULL, 0);
    rtc_identity_print(((Certificate*)w->self)->identity, &b);
    for (size_t i = 0; i < b.n; i++)
        b.p[i] = (char)ch_lower(b.p[i]);
    js_set(w->cx, o, S("algorithm"), web_str(w->w, S("sha-256")));
    js_set(w->cx, o, S("value"), web_str(w->w, buf_str(&b)));
    js_array_push(w->cx, all, o);
    buf_free(&b);
    return all;
}

WEB_OP(RTCPeerConnection, generateCertificate) {
    Str name = w->a[0].kind == WT_OBJECT ? S("") : w->a[0].s;
    if (w->a[0].kind == WT_OBJECT)
        name = js_to_str(w->cx, js_get(w->cx, w->a[0].v, S("name")), &w->ar);
    if (!str_ieq(name, S("ECDSA")) && !str_ieq(name, S("RSASSA-PKCS1-v1_5")))
        return web_rejected(w->w, web_dom_exception(w->w, S("NotSupportedError"),
                                                    S("The algorithm is not supported.")));
    return web_resolved(w->w, rtc_certificate_new(w->w, rtc_identity_new()));
}

typedef struct Transport {
    WebTarget t;
    JSValue pc;
    u8 told;
} Transport;

/**
 * Tracer of the transports.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void transport_trace(JSTracer* t, void* p) {
    web_listeners_trace(t, &((WebTarget*)p)->ls);
    js_trace(t, ((Transport*)p)->pc);
}

/**
 * Finalizer of the transports.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void transport_done(JSRuntime* rt, void* p) { web_listeners_free(&((WebTarget*)p)->ls); }

WEB_CLASS(RTCIceTransport, .trace = transport_trace, .finalize = transport_done);
WEB_CLASS(RTCDtlsTransport, .trace = transport_trace, .finalize = transport_done);
WEB_CLASS(RTCSctpTransport, .trace = transport_trace, .finalize = transport_done);
#define OF_PC ((Peer*)OP(((Transport*)w->self)->pc))

const char* const rtc_ice_names[]     = {"new",          "checking", "connected",
                                         "disconnected", "failed",   "closed"};
static const char* const dtls_names[] = {"new", "connecting", "connected", "closed", "failed"};

/**
 * Return the object of a transport, made on demand.
 * @param pc (Peer*)
 * @param at (JSValue*) where it is kept
 * @param id (WebIfaceId)
 * @return (JSValue)
 */
static JSValue transport(Peer* pc, JSValue* at, WebIfaceId id) {
    if (!*at) {
        Transport* t = web_obj_new(pc->t.o.w, id, sizeof *t);
        t->pc        = SELF(pc);
        *at          = SELF(t);
    }
    return *at;
}

/**
 * Return RTCDtlsTransport.
 * @param pc (Peer*)
 * @return (JSValue)
 */
JSValue rtc_dtls_object(Peer* pc) { return transport(pc, &pc->dtls, WI_RTCDtlsTransport); }

/**
 * Return RTCIceTransport.
 * @param pc (Peer*)
 * @return (JSValue)
 */
JSValue rtc_ice_object(Peer* pc) { return transport(pc, &pc->ice, WI_RTCIceTransport); }

/**
 * Return RTCSctpTransport.
 * @param pc (Peer*)
 * @return (JSValue)
 */
JSValue rtc_sctp_object(Peer* pc) { return transport(pc, &pc->sctp, WI_RTCSctpTransport); }

/**
 * Tell the listeners of the transports that something has changed.
 * @param pc (Peer*)
 * @return (void)
 */
void rtc_transports_changed(Peer* pc) {
    Web* w              = pc->t.o.w;
    const JSValue all[] = {pc->ice, pc->dtls, pc->sctp};
    for (int i = 0; i < 3; i++) {
        const u8 now = pc->closed ? 9 : i ? (u8)rtc_dtls_state(pc->k) : pc->ice_state;

        Transport* t = all[i] ? OP(all[i]) : NULL;
        if (!t || t->told == now)
            continue;
        t->told = now;
        web_fire(w, all[i], S("statechange"), (EventInit){0});
    }
}

WEB_GET(RTCDtlsTransport, iceTransport) { return rtc_ice_object(OF_PC); }

WEB_GET(RTCDtlsTransport, state) {
    return web_str(w->w, OF_PC->closed ? S("closed") : str_c(dtls_names[rtc_dtls_state(OF_PC->k)]));
}

WEB_OP(RTCDtlsTransport, getRemoteCertificates) { return js_array(w->cx, NULL, 0); }

WEB_GET(RTCIceTransport, state) {
    return web_str(w->w, OF_PC->closed ? S("closed") : str_c(rtc_ice_names[OF_PC->ice_state]));
}

WEB_GET(RTCIceTransport, role) {
    return web_str(w->w, !OF_PC->lead_known ? S("unknown")
                         : OF_PC->lead      ? S("controlling")
                                            : S("controlled"));
}

WEB_GET(RTCIceTransport, component) { return web_str(w->w, S("rtp")); }

WEB_GET(RTCIceTransport, gatheringState) {
    static const char* const names[] = {"new", "gathering", "complete"};
    return web_str(w->w, str_c(names[OF_PC->gathering]));
}

WEB_GET(RTCSctpTransport, transport) { return rtc_dtls_object(OF_PC); }

WEB_GET(RTCSctpTransport, state) {
    const RtcDtlsState s = OF_PC->closed ? RTC_DTLS_CLOSED : rtc_dtls_state(OF_PC->k);
    return web_str(w->w, s >= RTC_DTLS_CLOSED      ? S("closed")
                         : s == RTC_DTLS_CONNECTED ? S("connected")
                                                   : S("connecting"));
}

WEB_GET(RTCSctpTransport, maxMessageSize) {
    return OF_PC->remote_max ? js_number((f64)OF_PC->remote_max) : js_number(INFINITY);
}

WEB_GET(RTCSctpTransport, maxChannels) { return js_int(1024); }
