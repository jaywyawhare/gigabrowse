#include "rtc_web.h"
#include "fetch.h"
#include "os.h"

#define BLOCKED_WHY "Calls are blocked while a proxy is set."
#define SILENT_WHY "Calls cannot be made now: the process that opens their connections is silent."

enum { SERVER_UNREACHABLE = 701 };

enum { GATHER_NEW, GATHER_ON, GATHER_DONE };

enum { CONN_NEW, CONN_CONNECTING, CONN_CONNECTED, CONN_DISCONNECTED, CONN_FAILED, CONN_CLOSED };

#define PC ((Peer*)w->self)

/**
 * Tracer of RTCPeerConnection.
 * @param t (JSTracer*)
 * @param p (void*)
 * @return (void)
 */
static void peer_trace(JSTracer* t, void* p) {
    const Peer* pc = p;
    web_listeners_trace(t, &((WebTarget*)p)->ls);
    js_trace(t, pc->config);
    js_trace(t, pc->certificate);
    js_trace(t, pc->transceivers);
    js_trace(t, pc->channels);
    js_trace(t, pc->streams);
    js_trace(t, pc->ice);
    js_trace(t, pc->dtls);
    js_trace(t, pc->sctp);
    for (size_t i = 0; i < ARRAY_LEN(pc->shown); i++)
        js_trace(t, pc->shown[i]);
}

/**
 * Drop a reference to a link.
 * @param link (void*)
 * @return (void)
 */
static void link_unref(void* link) {
    PeerLink* l = link;
    if (__atomic_sub_fetch(&l->refs, 1, __ATOMIC_ACQ_REL))
        return;
    web_inbox_unref(l->in);
    free(l);
}

/**
 * End the connection without a word to script.
 * @param pc (Peer*)
 * @return (void)
 */
static void let_go(Peer* pc) {
    if (pc->op.at)
        web_op_remove(&pc->op);
    rtc_free(pc->k);
    pc->k      = NULL;
    pc->closed = true;
    pc->signal = pc->signal_told = SIGNAL_CLOSED;
    if (pc->link) {
        pc->link->pc = NULL;
        link_unref(pc->link);
    }
    pc->link = NULL;
}

/**
 * WebOp.kill: the window goes.
 * @param op (WebOp*)
 * @return (void)
 */
static void peer_kill(WebOp* op) { let_go((Peer*)((char*)op - offsetof(Peer, op))); }

/**
 * Tell whether a document has a connection to somebody that is not over.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_in_call(const Web* w) {
    for (const WebOp* op = w->ops; op; op = op->next)
        if (op->kill == peer_kill)
            return true;
    return false;
}

/**
 * Finalizer of RTCPeerConnection.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void peer_done(JSRuntime* rt, void* p) {
    Peer* pc = p;
    web_listeners_free(&pc->t.ls);
    let_go(pc);
    rtc_identity_unref(pc->identity);
    lines_free(&pc->lines);
    lines_free(&pc->stable);
    lines_free(&pc->planned);
    free(pc->local_now);
    free(pc->local_next);
    free(pc->remote_now);
    free(pc->remote_next);
    buf_free(&pc->candidates);
}

WEB_CLASS(RTCPeerConnection, .trace = peer_trace, .finalize = peer_done);

/**
 * Return a transceiver of a connection.
 * @param pc (Peer*)
 * @param i (u32)
 * @return (Transceiver*) NULL past the end
 */
Transceiver* peer_transceiver(Peer* pc, u32 i) {
    JSContext* cx = pc->t.o.w->cx;
    return i < (u32)js_length(cx, pc->transceivers)
               ? web_unwrap(js_get_index(cx, pc->transceivers, i), WI_RTCRtpTransceiver)
               : NULL;
}

/**
 * Tell whether the descriptions no longer say what script wants.
 * @param pc (Peer*)
 * @return (bool)
 */
static bool outdated(Peer* pc) {
    bool messages = !pc->messages, any = pc->restart;
    const Transceiver* t;
    any &= pc->local_now != NULL;
    for (size_t i = 0; i < pc->lines.n; i++)
        messages |= pc->lines.p[i].messages;
    for (u32 i = 0; (t = peer_transceiver(pc, i)); i++)
        any |= !t->stopped && (t->stopping || t->slot < 0 || t->way != t->said ||
                               (t->way & WAY_SEND && t->streams != t->streams_said));
    return any || !messages;
}

/**
 * Task: tell script when a new exchange is needed.
 * @param w (Web*)
 * @param data (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void tell_needed(Web* w, JSValue data, void* ud) {
    Peer* pc        = OP(data);
    pc->needed_soon = false;
    UNUSED(ud);
    if (pc->closed || pc->busy || pc->signal != SIGNAL_STABLE)
        return;
    if (!outdated(pc))
        pc->needed_told = false;
    else if (!pc->needed_told) {
        pc->needed_told = true;
        web_fire(w, data, S("negotiationneeded"), (EventInit){0});
    }
}

/**
 * Something has changed that the other end has to know: tell script once all of it is done.
 * @param pc (Peer*)
 * @return (void)
 */
void peer_renegotiate(Peer* pc) {
    if (pc->needed_soon || pc->closed)
        return;
    pc->needed_soon = true;
    web_post_task(pc->t.o.w, tell_needed, SELF(pc), NULL, 0);
}

/**
 * Read the host and the port of a server.
 * @param rest (Str)
 * @param out (RtcServer*)
 * @return (bool)
 */
static bool read_host(Str rest, RtcServer* out) {
    const bool six   = rest.p[0] == '[';
    const size_t end = six ? (size_t)MAX(str_find_ch(rest, ']'), 0) : 0;
    ptrdiff_t port   = str_find_ch(str_sub(rest, end, rest.n), ':');
    if (six && !end)
        return false;
    if (port == 0 && !six)
        return false;
    if (port >= 0) {
        f64 v;
        port += (ptrdiff_t)end;
        if (!web_parse_double(str_sub(rest, (size_t)port + 1, rest.n), &v) || v < 1 || v > 65535)
            return false;
        out->port = (int)v;
        rest      = str_sub(rest, 0, (size_t)port);
    }
    if (six)
        rest = str_sub(rest, 1, end);
    snprintf(out->host, sizeof out->host, STR_FMT, STR_ARG(rest));
    return true;
}

/**
 * Tell whether something can follow the "?" in the address of a relay.
 * @param query (Str)
 * @return (bool)
 */
static bool good_query(Str query) {
    return !query.n || str_eq(query, S("transport=udp")) || str_eq(query, S("transport=tcp"));
}

/**
 * Tell whether a server may be asked at its port; by UDP some use the one of DNS.
 * @param s (const RtcServer*)
 * @return (bool)
 */
static bool port_fine(const RtcServer* s) {
    return !net_port_blocked(s->port) || (s->by == RTC_UDP && s->port == 53);
}

/**
 * Read an address of a server: stun:HOST[:PORT] or turn[s]:HOST[:PORT][?transport=udp|tcp].
 * @param url (Str)
 * @param out (RtcServer*)
 * @return (int) 1: fine, 0: of a kind that is passed over, -1: damaged
 */
static int read_server(Str url, RtcServer* out) {
    const ptrdiff_t colon = str_find_ch(url, ':');
    const Str scheme      = colon < 0 ? S("") : str_sub(url, 0, (size_t)colon);
    Str rest              = str_sub(url, (size_t)(colon + 1), url.n);
    const bool turn = str_ieq(scheme, S("turn")), stun = str_ieq(scheme, S("stun")),
               tls      = str_ieq(scheme, S("turns")) || str_ieq(scheme, S("stuns"));
    const ptrdiff_t ask = str_find_ch(rest, '?');
    const Str query     = ask < 0 ? S("") : str_sub(rest, (size_t)ask + 1, rest.n);
    rest                = ask < 0 ? rest : str_sub(rest, 0, (size_t)ask);
    if ((!turn && !stun && !tls) || !rest.n || rest.n > 255 || str_find_ch(rest, '/') >= 0 ||
        str_find_ch(rest, '@') >= 0 || (stun && ask >= 0) || !good_query(query))
        return -1;
    const bool relay = turn || str_ieq(scheme, S("turns")), udp = str_eq(query, S("transport=udp"));
    *out = (RtcServer){.turn = relay,
                       .port = tls ? 5349 : 3478,
                       .by   = tls               ? RTC_TLS
                               : query.n && !udp ? RTC_TCP
                                                 : RTC_UDP};
    if (!read_host(rest, out))
        return -1;
    return (!tls || (relay && !udp)) && port_fine(out);
}

/**
 * Read the servers of a configuration.
 * @param w (WCall*)
 * @param d (const WVal*) of RTCConfiguration
 * @param g (RtcGather*)
 * @return (JSValue) JS_EXCEPTION when one is wrong
 */
static JSValue read_servers(WCall* w, const WVal* d, RtcGather* g) {
    const WSeq* s = &d[WD_RTCConfiguration_iceServers].seq;
    g->relay_only = d[WD_RTCConfiguration_iceTransportPolicy].e == WE_RTCIceTransportPolicy_relay;
    for (u32 i = 0; i < s->n; i++) {
        const WVal *one = s->v[i].dict, *urls = &one[WD_RTCIceServer_urls],
                   *user = &one[WD_RTCIceServer_username], *pass = &one[WD_RTCIceServer_credential];
        const WVal* list = urls->kind == WT_SEQ ? urls->seq.v : urls;
        const u32 n      = urls->kind == WT_SEQ ? urls->seq.n : 1;
        if (!n)
            return web_fail(w, "SyntaxError", "An ICE server has no URL.");
        for (u32 k = 0; k < n; k++) {
            RtcServer x;
            const int fine = read_server(list[k].s, &x);
            if (fine < 0)
                return web_fail(w, "SyntaxError", "'" STR_FMT "' is not a valid URL of a server.",
                                STR_ARG(list[k].s));
            if (x.turn && (!user->has || !pass->has))
                return web_fail(w, "InvalidAccessError",
                                "Both username and credential are required for TURN.");
            snprintf(x.url, sizeof x.url, STR_FMT, STR_ARG(list[k].s));
            if (x.turn) {
                snprintf(x.user, sizeof x.user, STR_FMT, STR_ARG(user->s));
                snprintf(x.password, sizeof x.password, STR_FMT, STR_ARG(pass->s));
            }
            if (fine && g->nservers < RTC_SERVERS)
                g->servers[g->nservers++] = x;
        }
    }
    return JS_UNDEFINED;
}

/**
 * All candidates are found.
 * @param pc (Peer*)
 * @return (void)
 */
static void gathering_over(Peer* pc) {
    Web* w = pc->t.o.w;
    if (pc->gathering == GATHER_DONE)
        return;
    pc->gathering = GATHER_DONE;
    web_fire(w, SELF(pc), S("icegatheringstatechange"), (EventInit){0});
    WebEvent* e = web_event_new(w, WI_RTCPeerConnectionIceEvent, S("icecandidate"), (EventInit){0});
    web_event_set(e, "candidate", JS_NULL);
    web_dispatch(w, SELF(pc), e);
}

/**
 * Say why no way is looked for: an error for each server, and a line in the console.
 * @param pc (Peer*)
 * @param why (Str)
 * @return (void)
 */
static void say_shut(Peer* pc, Str why) {
    Web* w = pc->t.o.w;
    web_console_error(w, why, web_url(w), 0);
    for (int i = 0; i < pc->g.nservers && !pc->closed; i++) {
        WebEvent* e = web_event_new(w, WI_RTCPeerConnectionIceErrorEvent, S("icecandidateerror"),
                                    (EventInit){0});
        web_event_set(e, "url", web_str(w, str_c(pc->g.servers[i].url)));
        web_event_set(e, "errorCode", js_number(SERVER_UNREACHABLE));
        web_event_set(e, "errorText", web_str(w, why));
        web_event_set(e, "address", JS_NULL);
        web_event_set(e, "port", JS_NULL);
        web_dispatch(w, SELF(pc), e);
    }
}

/**
 * Tell the call which addresses of this computer and its network the page may not reach.
 * @param pc (Peer*)
 * @return (void)
 */
static void near_apply(Peer* pc) {
    const Web* w = pc->t.o.w;
    if (pc->closed || !w->page || w->dead)
        return;
    const WsReach r = page_reach(w->page);
    rtc_shut(pc->k, r.outside, r.near_ask & (u8)~pc->near_done);
}

/**
 * WebAskFn: the user has answered whether the call may reach such addresses.
 * @param w (Web*)
 * @param data (JSValue)
 * @param granted (u32)
 * @return (void)
 */
static void near_answer(Web* w, JSValue data, u32 granted) {
    Peer* pc      = OP(data);
    pc->near_done = pc->near_asked;
    near_apply(pc);
}

/**
 * Ask the user about the addresses that a call was given and that only the user may open to it.
 * @param pc (Peer*)
 * @return (void)
 */
static void near_check(Peer* pc) {
    Web* w = pc->t.o.w;
    if (pc->closed || !w->page || w->dead)
        return;
    const u8 ask = rtc_wanted(pc->k) & page_reach(w->page).near_ask & (u8)~pc->near_asked;
    near_apply(pc);
    if (!ask)
        return;
    pc->near_asked |= ask;
    web_keep(w, pc);
    web_ask(w,
            (ask & NEAR_NETWORK ? PERM_BIT(PERM_DEVICES) : 0) |
                (ask & NEAR_COMPUTER ? PERM_BIT(PERM_PROGRAMS) : 0),
            near_answer, SELF(pc));
}

/**
 * Look for a way now: this opens sockets and asks servers.
 * @param pc (Peer*)
 * @return (void)
 */
static void gather(Peer* pc) {
    Web* w      = pc->t.o.w;
    Url u       = {0};
    pc->waiting = false;
    web_unask(w, SELF(pc));
    if (pc->closed || !w->page || w->dead)
        return;
    pc->near_asked = pc->near_done;
    near_check(pc);
    if (url_parse(web_url(w), NULL, &u))
        snprintf(pc->g.toward, sizeof pc->g.toward, STR_FMT, STR_ARG(u.host));
    url_free(&u);
    if (!pc->op.at)
        web_op_add(w, &pc->op, SELF(pc), peer_kill);
    pc->gathered = true;
    for (int i = 0; i < pc->g.nservers && !pc->g.tls; i++)
        if (pc->g.servers[i].by == RTC_TLS)
            pc->g.tls = net_tls_context(web_net(w));
    NetGate* gate      = net_is_elsewhere(web_net(w)) ? NULL : net_gate(web_net(w));
    const RtcShut shut = rtc_blocked(gate);
    if (shut) {
        net_gate_drop(gate);
        say_shut(pc, shut == RTC_SHUT_PROXY ? S(BLOCKED_WHY) : S(SILENT_WHY));
        if (!pc->closed)
            gathering_over(pc);
        return;
    }
    RtcGather g = pc->g;
    g.gate      = gate;
    g.nservers  = 0;
    for (int i = 0; i < pc->g.nservers; i++) {
        OsAddr a;
        const char* host = pc->g.servers[i].host;
        if (os_addr_parse(host, &a) || !net_dns_hides(web_net(w), str_c(host)))
            g.servers[g.nservers++] = pc->g.servers[i];
    }
    rtc_gather(pc->k, &g);
    if (pc->gathering != GATHER_ON) {
        pc->gathering = GATHER_ON;
        web_fire(w, SELF(pc), S("icegatheringstatechange"), (EventInit){0});
    }
}

/**
 * WebAskFn: the user has answered about direct connections, or nobody asked him yet.
 * @param w (Web*)
 * @param data (JSValue)
 * @param granted (u32)
 * @return (void)
 */
static void direct_answer(Web* w, JSValue data, u32 granted) {
    Peer* pc = OP(data);
    if (!pc->waiting || pc->closed)
        return;
    if (granted || web_records(w))
        gather(pc);
    else if (web_permission(w, PERM_DIRECT) == PERM_BLOCK) {
        pc->waiting = false;
        gathering_over(pc);
    }
}

/**
 * Look for a way once the user allows it.
 * @param pc (Peer*)
 * @return (void)
 */
void peer_connect(Peer* pc) {
    Web* w = pc->t.o.w;
    if (pc->waiting || pc->closed)
        return;
    pc->waiting = true;
    vec_push(&web_grants(w)->peers, pc);
    web_keep(w, pc);
    web_ask(w, web_records(w) ? 0 : PERM_BIT(PERM_DIRECT), direct_answer, SELF(pc));
}

/**
 * The user has changed what sites may do, or a page has begun to record: connections that wait
 * may begin.
 * @param w (Web*)
 * @return (void)
 */
void web_rtc_permitted(Web* w) {
    WebGrants* g = web_grants(w);
    for (size_t i = g->peers.n; i-- > 0;) {
        Peer* pc     = g->peers.p[i];
        JSValue self = SELF(pc);
        if (pc->waiting && !pc->closed)
            direct_answer(w, self, web_permission(w, PERM_DIRECT) == PERM_ALLOW);
        if (pc->waiting && !pc->closed)
            continue;
        if (i < g->peers.n && g->peers.p[i] == pc) {
            vec_remove(&g->peers, i);
            web_unkeep(w, pc);
        }
        HOLD(self);
    }
}

/**
 * Return the first section that is in use: its way serves all.
 * @param pc (const Peer*)
 * @return (int)
 */
static int first_line(const Peer* pc) {
    for (size_t i = 0; i < pc->lines.n; i++)
        if (!pc->lines.p[i].refused)
            return (int)i;
    return 0;
}

/**
 * A candidate was found: tell script, which tells the other end.
 * @param pc (Peer*)
 * @param text (Str)
 * @return (void)
 */
static void on_candidate(Peer* pc, Str text) {
    Web* w         = pc->t.o.w;
    const int line = first_line(pc);
    const Str mid  = str_c(line < (int)pc->lines.n ? pc->lines.p[line].mid : "0");
    Buf name = {0}, password = {0}, full = {0};
    rtc_credentials(pc->k, &name, &password);
    buf_printf(&full, STR_FMT " generation 0 ufrag " STR_FMT, STR_ARG(text),
               STR_ARG(buf_str(&name)));
    buf_printf(&pc->candidates, "a=" STR_FMT "\r\n", STR_ARG(buf_str(&full)));
    WebEvent* e = web_event_new(w, WI_RTCPeerConnectionIceEvent, S("icecandidate"), (EventInit){0});
    web_event_set(e, "candidate", rtc_candidate_new(w, buf_str(&full), mid, line, buf_str(&name)));
    web_dispatch(w, SELF(pc), e);
    buf_free(&name);
    buf_free(&password);
    buf_free(&full);
}

/**
 * Work out connectionState.
 * @param pc (Peer*)
 * @return (u8)
 */
static u8 whole_state(Peer* pc) {
    const RtcDtlsState d = rtc_dtls_state(pc->k);
    const u8 ice         = pc->ice_state;
    return ice == RTC_ICE_FAILED || d == RTC_DTLS_FAILED         ? CONN_FAILED
           : ice == RTC_ICE_DISCONNECTED || d == RTC_DTLS_CLOSED ? CONN_DISCONNECTED
           : ice == RTC_ICE_CONNECTED && d == RTC_DTLS_CONNECTED ? CONN_CONNECTED
           : ice == RTC_ICE_NEW && d == RTC_DTLS_NEW             ? CONN_NEW
                                                                 : CONN_CONNECTING;
}

/**
 * Tell whether a connection of a window stands.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_rtc_calls(const Web* w) {
    for (size_t i = 0; w->grants && i < w->grants->peers.n; i++) {
        const Peer* pc = w->grants->peers.p[i];
        if (!pc->closed && pc->state == CONN_CONNECTED)
            return true;
    }
    return false;
}

/**
 * ICE or DTLS stand otherwise than before.
 * @param pc (Peer*)
 * @return (void)
 */
static void on_state(Peer* pc) {
    Web* w       = pc->t.o.w;
    const u8 ice = (u8)rtc_ice_state(pc->k);
    if (ice != pc->ice_state) {
        pc->ice_state = ice;
        web_fire(w, SELF(pc), S("iceconnectionstatechange"), (EventInit){0});
    }
    if (pc->closed)
        return;
    rtc_transports_changed(pc);
    const u8 now = pc->closed ? pc->state : whole_state(pc);
    if (now != pc->state) {
        pc->state = now;
        if (w->page)
            page_media_changed(w->page);
        web_fire(w, SELF(pc), S("connectionstatechange"), (EventInit){0});
    }
    if (pc->closed || rtc_dtls_state(pc->k) != RTC_DTLS_CLOSED)
        return;
    const Transceiver* t;
    for (u32 i = 0; !pc->closed && (t = peer_transceiver(pc, i)); i++)
        web_track_mute(w, web_unwrap(t->track, WI_MediaStreamTrack), true);
    if (!pc->closed)
        channels_over(pc, true);
}

/**
 * Task: something has happened to the connection.
 * @param w (Web*)
 * @param data (void*) PeerLink
 * @return (void)
 */
static void on_news(Web* w, void* data) {
    PeerLink* l = data;
    RtcNews n;
    JSValue self = l->pc ? SELF(l->pc) : JS_NULL;
    web_enter(w);
    while (l->pc && !l->pc->closed && rtc_next(l->pc->k, &n)) {
        Peer* pc = l->pc;
        switch (n.what) {
        case RTC_CANDIDATE:
            on_candidate(pc, buf_str(&n.text));
            break;
        case RTC_GATHERED:
            gathering_over(pc);
            break;
        case RTC_STATE:
            on_state(pc);
            break;
        case RTC_CHANNELS:
            if (!n.flag)
                channels_over(pc, true);
            break;
        case RTC_ARRIVING:
            break;
        case RTC_NEAR:
            near_check(pc);
            break;
        default:
            channel_news(pc, &n);
        }
        buf_free(&n.text);
        if (w->rt->depth == 1) {
            web_leave(w);
            web_enter(w);
        }
    }
    web_leave(w);
    HOLD(self);
    link_unref(l);
}

/**
 * rtc_new's news, from any thread.
 * @param ud (void*) PeerLink
 * @return (void)
 */
static void news(void* ud) {
    PeerLink* l = ud;
    __atomic_add_fetch(&l->refs, 1, __ATOMIC_ACQ_REL);
    web_inbox_post(l->in, 0, on_news, link_unref, l);
}

WEB_CTOR(RTCPeerConnection) {
    const WVal* d = w->a[0].dict;
    RtcGather g   = {0};
    if (js_is_exception(read_servers(w, d, &g)))
        return JS_EXCEPTION;
    const WSeq* c         = &d[WD_RTCConfiguration_certificates].seq;
    RtcIdentity* identity = c->n ? rtc_certificate_identity(c->v[0].v) : rtc_identity_new();
    if (!identity)
        return web_fail(w, "InvalidAccessError", "The certificate has expired.");
    Peer* pc = web_obj_new_ctor(w, sizeof *pc);
    if (!pc) {
        rtc_identity_unref(identity);
        return JS_EXCEPTION;
    }
    pc->config = pc->certificate = pc->transceivers = pc->channels = pc->streams = 0;
    pc->ice = pc->dtls = pc->sctp = 0;
    memset(pc->shown, 0, sizeof pc->shown);
    pc->identity = identity;
    pc->g        = g;
    pc->link     = xcalloc(1, sizeof *pc->link);
    *pc->link    = (PeerLink){.refs = 1, .in = web_inbox_ref(web_inbox(w->w)), .pc = pc};
    pc->k        = rtc_new(identity, news, pc->link);
    near_apply(pc);
    pc->config       = w->a[0].kind == WT_DICT && js_is_object(w->a[0].v) ? w->a[0].v : 0;
    pc->transceivers = js_array(w->cx, NULL, 0);
    pc->channels     = js_array(w->cx, NULL, 0);
    pc->streams      = js_array(w->cx, NULL, 0);
    RAND_bytes((u8*)&pc->session, sizeof pc->session);
    pc->session >>= 2;
    return SELF(pc);
}

/**
 * Task: look for a way, now that script knows of the description that asks for one.
 * @param w (Web*)
 * @param data (JSValue) connection
 * @param ud (void*)
 * @return (void)
 */
static void begin_way(Web* w, JSValue data, void* ud) {
    UNUSED(w);
    UNUSED(ud);
    if (!((Peer*)OP(data))->gathered && ((Peer*)OP(data))->lines.n)
        peer_connect(OP(data));
}

/**
 * Task: an operation is over: tell what it has changed, then settle its promise.
 * @param w (Web*)
 * @param data (JSValue) [connection, promise, events, the signaling state]; an event is a pair of
 * its target and itself
 * @param ud (void*)
 * @return (void)
 */
static void op_over(Web* w, JSValue data, void* ud) {
    JSValue self = js_get_index(w->cx, data, 0), all = js_get_index(w->cx, data, 2);
    Peer* pc = OP(self);
    pc->busy--;
    UNUSED(ud);
    const RtcSignal now = (RtcSignal)js_as_int(js_get_index(w->cx, data, 3));
    if (!pc->closed && now != pc->signal_told) {
        pc->signal_told = now;
        web_fire(w, self, S("signalingstatechange"), (EventInit){0});
    }
    for (u32 i = 0; i < (u32)js_length(w->cx, all) && !pc->closed && !w->dead; i++) {
        JSValue one = js_get_index(w->cx, all, i);
        web_dispatch(w, js_get_index(w->cx, one, 0), OP(js_get_index(w->cx, one, 1)));
    }
    if (!pc->closed)
        js_resolve(w->cx, js_get_index(w->cx, data, 1), JS_UNDEFINED);
    if (!pc->busy && pc->signal == SIGNAL_STABLE) {
        pc->needed_told = false;
        peer_renegotiate(pc);
    }
    if (pc->look) {
        pc->look = false;
        web_post_task(w, begin_way, self, NULL, 0);
    }
}

typedef struct Op {
    Peer* pc;
    JSValue events;
} Op;

/**
 * Begin an operation.
 * @param pc (Peer*)
 * @return (Op)
 */
static Op op_begin(Peer* pc) { return (Op){pc, js_array(pc->t.o.w->cx, NULL, 0)}; }

/**
 * Remember an event for later.
 * @param o (Op*)
 * @param target (JSValue)
 * @param e (WebEvent*)
 * @return (void)
 */
static void op_event(Op* o, JSValue target, WebEvent* e) {
    JSContext* cx        = o->pc->t.o.w->cx;
    const JSValue pair[] = {target, SELF(e)};
    js_array_push(cx, o->events, js_array(cx, pair, 2));
}

/**
 * End an operation that went well.
 * @param o (const Op*)
 * @return (JSValue) its promise
 */
static JSValue op_end(const Op* o) {
    Web* w         = o->pc->t.o.w;
    JSValue data[] = {SELF(o->pc), js_promise_new(w->cx), o->events, js_int((int)o->pc->signal)};
    o->pc->busy++;
    web_post_task(w, op_over, js_array(w->cx, data, 4), NULL, 0);
    return data[1];
}

/**
 * Return a promise that is rejected.
 * @param w (WCall*)
 * @param name (const char*)
 * @param why (const char*)
 * @return (JSValue)
 */
static JSValue refuse(WCall* w, const char* name, const char* why) {
    return web_rejected(w->w, web_dom_exception(w->w, str_c(name), str_c(why)));
}

/**
 * Replace an owned string.
 * @param at (char**)
 * @param to (char*) taken
 * @return (void)
 */
static void put(char** at, char* to) {
    free(*at);
    *at = to;
}

/**
 * Return the stream of the other end with a name, made when it is new.
 * @param pc (Peer*)
 * @param id (Str)
 * @return (Stream*)
 */
static Stream* stream_of(Peer* pc, Str id) {
    Web* w      = pc->t.o.w;
    const u32 n = (u32)js_length(w->cx, pc->streams);
    for (u32 i = 0; i < n; i++) {
        Stream* s = web_unwrap(js_get_index(w->cx, pc->streams, i), WI_MediaStream);
        if (s && str_eq(str_c(s->id), str_sub(id, 0, sizeof s->id - 1)))
            return s;
    }
    Stream* s = web_stream_new(w);
    snprintf(s->id, sizeof s->id, STR_FMT, STR_ARG(id));
    js_array_push(w->cx, pc->streams, SELF(s));
    return s;
}

/**
 * Tell whether a stream has a track.
 * @param w (Web*)
 * @param s (const Stream*)
 * @param track (const Track*)
 * @return (bool)
 */
static bool in_stream(Web* w, const Stream* s, const Track* track) {
    const Track* t;
    for (u32 i = 0; (t = web_stream_track(w, s, i)); i++)
        if (t == track)
            return true;
    return false;
}

/**
 * Tell whether a description puts a track that is there already into another stream.
 * @param w (Web*)
 * @param t (const Transceiver*)
 * @param s (const SdpSection*)
 * @return (bool)
 */
static bool adds_streams(Web* w, const Transceiver* t, const SdpSection* s) {
    size_t known = 0;
    for (size_t i = 0; i < s->streams.n; i++) {
        bool shown = str_eq(s->streams.p[i], S("-"));
        for (u32 k = 0; k < (u32)js_length(w->cx, t->shown) && !shown; k++) {
            const Stream* x = web_unwrap(js_get_index(w->cx, t->shown, k), WI_MediaStream);
            shown           = str_eq(str_c(x->id), str_sub(s->streams.p[i], 0, sizeof x->id - 1));
        }
        known += shown;
    }
    return known < s->streams.n;
}

/**
 * The other end sends a track now, or no longer: tell script and see to the streams.
 * @param o (Op*)
 * @param t (Transceiver*)
 * @param s (const SdpSection*)
 * @param on (bool)
 * @return (void)
 */
static void track_there(Op* o, Transceiver* t, const SdpSection* s, bool on) {
    Web* w          = o->pc->t.o.w;
    Track* track    = web_unwrap(t->track, WI_MediaStreamTrack);
    const bool more = on && t->there && adds_streams(w, t, s);
    if (on == t->there && !more)
        return;
    t->there = on;
    __atomic_store_n(&track->link->withdrawn, !on, __ATOMIC_RELEASE);
    if (!on) {
        for (u32 i = 0; i < (u32)js_length(w->cx, t->shown); i++) {
            JSValue stream = js_get_index(w->cx, t->shown, i);
            WebEvent* e =
                web_event_new(w, WI_MediaStreamTrackEvent, S("removetrack"), (EventInit){0});
            web_event_set(e, "track", t->track);
            web_stream_remove(w, web_unwrap(stream, WI_MediaStream), track);
            op_event(o, stream, e);
        }
        t->shown = js_array(w->cx, NULL, 0);
        if (!track->ended && !track->muted) {
            track->muted = true;
            track->live  = false;
            __atomic_store_n(&track->link->told, false, __ATOMIC_RELEASE);
            op_event(o, t->track, web_event_new(w, WI_Event, S("mute"), (EventInit){0}));
        }
        return;
    }
    char lone[40];
    web_media_id(lone);
    if (s->track.n)
        snprintf(track->id, sizeof track->id, STR_FMT, STR_ARG(str_sub(s->track, 0, 39)));
    for (size_t i = 0; i < MAX(s->streams.n, 1); i++) {
        const Str id   = i < s->streams.n ? s->streams.p[i] : str_c(lone);
        Stream* stream = str_eq(id, S("-")) ? NULL : stream_of(o->pc, id);
        if (!stream || in_stream(w, stream, track))
            continue;
        web_stream_add(w, stream, track);
        js_array_push(w->cx, t->shown, SELF(stream));
        WebEvent* a = web_event_new(w, WI_MediaStreamTrackEvent, S("addtrack"), (EventInit){0});
        web_event_set(a, "track", t->track);
        op_event(o, SELF(stream), a);
    }
    WebEvent* e = web_event_new(w, WI_RTCTrackEvent, S("track"), (EventInit){0});
    const u32 n = (u32)js_length(w->cx, t->shown);
    JSValue all = js_array(w->cx, NULL, 0);
    for (u32 i = 0; i < n; i++)
        js_array_push(w->cx, all, js_get_index(w->cx, t->shown, i));
    web_event_set(e, "receiver", t->receiver);
    web_event_set(e, "track", t->track);
    web_event_set(e, "streams", web_frozen(w, all));
    web_event_set(e, "transceiver", SELF(t));
    op_event(o, SELF(o->pc), e);
}

/**
 * Go back to what was agreed on last.
 * @param o (Op*)
 * @return (void)
 */
static void roll_back(Op* o) {
    Peer* pc = o->pc;
    Transceiver* t;
    lines_copy(&pc->lines, &pc->stable);
    for (u32 i = 0; (t = peer_transceiver(pc, i)); i++) {
        bool placed = false;
        for (size_t k = 0; k < pc->lines.n; k++)
            placed |= pc->lines.p[k].transceiver == (int)i;
        if (placed)
            continue;
        t->slot = -1;
        if (!t->made_by_track && pc->signal == SIGNAL_REMOTE_OFFER && js_is_null(t->sent))
            transceiver_stop(t);
        t->mid[0] = 0;
    }
    if (!pc->begun)
        pc->lead_known = false;
    pc->restart |= pc->restarted;
    pc->restarted = false;
    for (u32 i = 0; (t = peer_transceiver(pc, i)); i++)
        if (t->there && !t->was_there)
            track_there(o, t, NULL, false);
    put(&pc->local_next, NULL);
    put(&pc->remote_next, NULL);
    pc->signal = SIGNAL_STABLE;
}

/**
 * Both ends have agreed: put it into effect.
 * @param o (Op*)
 * @return (void)
 */
static void agree(Op* o) {
    Peer* pc = o->pc;
    for (size_t i = 0; i < pc->lines.n; i++) {
        RtcLine* l     = &pc->lines.p[i];
        Transceiver* t = l->transceiver >= 0 ? peer_transceiver(pc, (u32)l->transceiver) : NULL;
        if (t && l->refused) {
            transceiver_stop(t);
            l->transceiver = t->slot = -1;
            t->mid[0]                = 0;
        } else if (t)
            transceiver_apply(t, l, true);
        if (l->messages && !l->refused) {
            pc->messages = true;
            rtc_messages(pc->k, pc->remote_port);
        }
    }
    Transceiver* t;
    for (u32 i = 0; (t = peer_transceiver(pc, i)); i++)
        t->was_there = t->there;
    lines_copy(&pc->stable, &pc->lines);
    if (!pc->begun)
        rtc_begin(pc->k, pc->client);
    pc->begun = true;
    if (pc->remote_port)
        channels_begin(pc);
    put(&pc->local_now, pc->local_next);
    put(&pc->remote_now, pc->remote_next);
    pc->local_now_type  = pc->local_offers ? "offer" : "answer";
    pc->remote_now_type = pc->remote_offers ? "offer" : "answer";
    pc->local_next = pc->remote_next = NULL;
    pc->restarted                    = false;
    pc->signal                       = SIGNAL_STABLE;
}

/**
 * Note in the transceivers what our description says of them.
 * @param pc (Peer*)
 * @return (void)
 */
static void said(Peer* pc) {
    for (size_t i = 0; i < pc->lines.n; i++) {
        const RtcLine* l = &pc->lines.p[i];
        Transceiver* t   = l->transceiver >= 0 ? peer_transceiver(pc, (u32)l->transceiver) : NULL;
        if (!t)
            continue;
        t->said         = t->way;
        t->streams_said = t->streams;
        if (t->slot != (int)i)
            transceiver_place(t, (int)i, l->mid);
    }
}

/**
 * Decide who chooses the way, once.
 * @param pc (Peer*)
 * @param lead (bool)
 * @return (void)
 */
static void decide_lead(Peer* pc, bool lead) {
    if (pc->lead_known)
        return;
    pc->lead       = lead;
    pc->lead_known = true;
    rtc_lead(pc->k, lead);
}

/**
 * Return a description as createOffer gives it.
 * @param w (Web*)
 * @param type (const char*)
 * @param sdp (Str)
 * @return (JSValue)
 */
static JSValue init_object(Web* w, const char* type, Str sdp) {
    JSValue o = js_object(w->cx);
    js_set(w->cx, o, S("type"), web_str(w, str_c(type)));
    js_set(w->cx, o, S("sdp"), web_str(w, sdp));
    return o;
}

/**
 * Serve the old form with two callbacks: hand the result of a promise to them.
 * @param w (WCall*)
 * @param promise (JSValue)
 * @param at (int) argument with the first callback
 * @return (JSValue) another promise
 */
static JSValue with_callbacks(WCall* w, JSValue promise, int at) {
    const JSValue fns[] = {w->a[at].v, w->a[at + 1].v};
    js_call(w->cx, js_get(w->cx, promise, S("then")), promise, 2, fns);
    return web_resolved(w->w, JS_UNDEFINED);
}

/**
 * See to offerToReceiveAudio and offerToReceiveVideo.
 * @param pc (Peer*)
 * @param o (const WVal*) the option
 * @param video (bool)
 * @return (void)
 */
static void offer_to_receive(Peer* pc, const WVal* o, bool video) {
    Transceiver* t;
    if (!o->has)
        return;
    for (u32 i = 0; (t = peer_transceiver(pc, i)); i++) {
        if (t->video != video || t->stopping)
            continue;
        t->way = o->b ? t->way | WAY_RECEIVE : t->way & WAY_SEND;
        if (o->b)
            return;
    }
    if (o->b)
        transceiver_new(pc, video, WAY_RECEIVE);
}

/**
 * Write the next offer.
 * @param pc (Peer*)
 * @param out (Buf*)
 * @return (void)
 */
static void write_offer(Peer* pc, Buf* out) {
    lines_free(&pc->planned);
    peer_plan(pc, &pc->planned);
    if (pc->restart && pc->local_now) {
        rtc_restart(pc->k);
        pc->candidates.n = 0;
        pc->restart      = false;
        pc->restarted    = true;
        pc->gathered     = false;
    }
    peer_write(pc, &pc->planned, true, out);
}

/**
 * Write the answer to the offer that waits for one.
 * @param pc (Peer*)
 * @param out (Buf*)
 * @return (void)
 */
static void write_answer(Peer* pc, Buf* out) {
    for (size_t i = 0; i < pc->lines.n; i++) {
        RtcLine* l = &pc->lines.p[i];
        const Transceiver* t =
            l->transceiver >= 0 ? peer_transceiver(pc, (u32)l->transceiver) : NULL;
        if (t && !t->video && !l->refused)
            line_prefer(l, t);
    }
    peer_write(pc, &pc->lines, false, out);
}

WEB_OP(RTCPeerConnection, createOffer) {
    const bool old = w->overload == 1;
    const WVal* d  = w->a[old ? 2 : 0].dict;
    JSValue p;
    if (PC->closed)
        p = refuse(w, "InvalidStateError", "The connection is closed.");
    else if (PC->signal != SIGNAL_STABLE && PC->signal != SIGNAL_LOCAL_OFFER)
        p = refuse(w, "InvalidStateError", "An offer of the other end waits for its answer.");
    else {
        Buf b = {0};
        if (d) {
            offer_to_receive(PC, &d[WD_RTCOfferOptions_offerToReceiveAudio], false);
            offer_to_receive(PC, &d[WD_RTCOfferOptions_offerToReceiveVideo], true);
            PC->restart |= d[WD_RTCOfferOptions_iceRestart].b;
        }
        write_offer(PC, &b);
        p = web_resolved(w->w, init_object(w->w, "offer", buf_str(&b)));
        buf_free(&b);
    }
    return old ? with_callbacks(w, p, 0) : p;
}

WEB_OP(RTCPeerConnection, createAnswer) {
    const bool old = w->overload == 1;
    JSValue p;
    if (PC->signal != SIGNAL_REMOTE_OFFER && PC->signal != SIGNAL_LOCAL_PRANSWER)
        p = refuse(w, "InvalidStateError", "There is no offer to answer.");
    else {
        Buf b = {0};
        write_answer(PC, &b);
        p = web_resolved(w->w, init_object(w->w, "answer", buf_str(&b)));
        buf_free(&b);
    }
    return old ? with_callbacks(w, p, 0) : p;
}

/**
 * Take our own offer into effect.
 * @param o (Op*)
 * @param sdp (Str) as script gives it; empty: made now
 * @return (void)
 */
static void local_offer(Op* o, Str sdp) {
    Peer* pc = o->pc;
    Buf b    = {0};
    if (sdp.n && pc->planned.n)
        buf_puts(&b, sdp);
    else
        write_offer(pc, &b);
    lines_copy(&pc->lines, &pc->planned);
    said(pc);
    put(&pc->local_next, str_dupz(buf_str(&b)));
    pc->local_offers  = true;
    pc->remote_offers = false;
    buf_free(&b);
    decide_lead(pc, true);
    pc->signal = SIGNAL_LOCAL_OFFER;
}

/**
 * Take our own answer into effect.
 * @param o (Op*)
 * @param sdp (Str) empty: made now
 * @param last (bool) false: a pranswer
 * @return (void)
 */
static void local_answer(Op* o, Str sdp, bool last) {
    Peer* pc = o->pc;
    Buf b    = {0};
    if (sdp.n)
        buf_puts(&b, sdp);
    else
        write_answer(pc, &b);
    said(pc);
    put(&pc->local_next, str_dupz(buf_str(&b)));
    pc->local_offers = false;
    buf_free(&b);
    if (last)
        agree(o);
    else
        pc->signal = SIGNAL_LOCAL_PRANSWER;
}

/**
 * setLocalDescription.
 * @param w (WCall*)
 * @param d (const WVal*) of RTCLocalSessionDescriptionInit
 * @return (JSValue)
 */
static JSValue set_local(WCall* w, const WVal* d) {
    Peer* pc          = PC;
    const RtcSignal s = pc->signal;
    const bool offers =
        s == SIGNAL_STABLE || s == SIGNAL_LOCAL_OFFER || s == SIGNAL_REMOTE_PRANSWER;
    const WVal *type = &d[WD_RTCLocalSessionDescriptionInit_type],
               *sdp  = &d[WD_RTCLocalSessionDescriptionInit_sdp];
    const int t      = type->has ? type->e : offers ? WE_RTCSdpType_offer : WE_RTCSdpType_answer;
    if (pc->closed)
        return refuse(w, "InvalidStateError", "The connection is closed.");
    Op o = op_begin(pc);
    if (t == WE_RTCSdpType_rollback) {
        if (s != SIGNAL_LOCAL_OFFER && s != SIGNAL_LOCAL_PRANSWER)
            return refuse(w, "InvalidStateError", "There is nothing to roll back.");
        roll_back(&o);
        return op_end(&o);
    }
    if (t == WE_RTCSdpType_offer ? s != SIGNAL_STABLE && s != SIGNAL_LOCAL_OFFER
                                 : s != SIGNAL_REMOTE_OFFER && s != SIGNAL_LOCAL_PRANSWER)
        return refuse(w, "InvalidStateError", "The description does not fit the state.");
    if (t == WE_RTCSdpType_offer)
        local_offer(&o, sdp->has ? sdp->s : S(""));
    else
        local_answer(&o, sdp->has ? sdp->s : S(""), t == WE_RTCSdpType_answer);
    pc->look = !pc->gathered && pc->lines.n;
    return op_end(&o);
}

WEB_OP(RTCPeerConnection, setLocalDescription) {
    JSValue p = set_local(w, w->a[0].dict);
    return w->overload == 1 ? with_callbacks(w, p, 1) : p;
}

/**
 * Find the transceiver for a section of an offer: the one it has, one of ours that waits to send
 * the same kind, or a new one.
 * @param pc (Peer*)
 * @param i (size_t)
 * @param video (bool)
 * @return (int) index
 */
static int transceiver_for(Peer* pc, size_t i, bool video) {
    Transceiver* t;
    if (i < pc->lines.n && pc->lines.p[i].transceiver >= 0)
        return pc->lines.p[i].transceiver;
    u32 k = 0;
    for (; (t = peer_transceiver(pc, k)); k++)
        if (t->slot < 0 && !t->stopping && t->video == video && t->made_by_track &&
            t->way & WAY_SEND)
            return (int)k;
    transceiver_new(pc, video, WAY_RECEIVE);
    return (int)k;
}

/**
 * Tell whether a section shares the way of the first one.
 * @param d (const Sdp*)
 * @param s (const SdpSection*)
 * @return (bool)
 */
static bool bundled(const Sdp* d, const SdpSection* s) {
    for (size_t i = 0; i < d->bundle.n; i++)
        if (str_eq(d->bundle.p[i], s->mid))
            return true;
    return false;
}

/**
 * Take what the other end says about the way.
 * @param pc (Peer*)
 * @param d (const Sdp*)
 * @param offer (bool)
 * @return (void)
 */
static void take_way(Peer* pc, const Sdp* d, bool offer) {
    for (size_t i = 0; i < d->sections.n; i++) {
        const SdpSection* s = &d->sections.p[i];
        if (i >= pc->lines.n || pc->lines.p[i].refused || !s->name.n)
            continue;
        const bool other = pc->remote_name[0] && !str_eq(str_c(pc->remote_name), s->name);
        if (other && offer) {
            rtc_restart(pc->k);
            pc->candidates.n = 0;
            pc->gathered     = false;
            pc->restart      = false;
        }
        snprintf(pc->remote_name, sizeof pc->remote_name, STR_FMT, STR_ARG(s->name));
        rtc_peer(pc->k, s->name, s->password, d->lite);
        if (!pc->begun)
            pc->client = offer ? !str_eq(s->setup, S("active")) : !str_eq(s->setup, S("active"));
        break;
    }
    for (size_t i = 0; i < d->sections.n && i < pc->lines.n; i++) {
        const SdpSection* s = &d->sections.p[i];
        if (pc->lines.p[i].refused)
            continue;
        rtc_fingerprint(pc->k, s->algorithm, s->fingerprint);
        for (size_t k = 0; k < s->candidates.n; k++)
            rtc_candidate(pc->k, s->candidates.p[k]);
        if (s->end_of_candidates)
            rtc_peer_done(pc->k);
        if (pc->lines.p[i].messages) {
            pc->remote_port = s->sctp_port;
            pc->remote_max  = s->max_message;
        }
    }
}

/**
 * Take an offer of the other end.
 * @param o (Op*)
 * @param d (const Sdp*)
 * @return (void)
 */
static void remote_offer(Op* o, const Sdp* d) {
    Peer* pc      = o->pc;
    bool first    = true;
    RtcLines made = {0};
    pc->bundled   = d->bundle.n > 0;
    for (size_t i = 0; i < d->sections.n && i < RTC_SLOTS; i++) {
        const SdpSection* s = &d->sections.p[i];
        RtcLine l           = {0};
        const bool known    = peer_match(pc, s, true, &l);
        l.refused           = !known || (!first && !bundled(d, s));
        const bool media    = str_eq(s->kind, S("audio")) || str_eq(s->kind, S("video"));
        if (!l.mid[0])
            snprintf(l.mid, sizeof l.mid, "%zu", i);
        if (media && (!l.refused || (i < pc->lines.n && pc->lines.p[i].transceiver >= 0)))
            l.transceiver = transceiver_for(pc, i, str_eq(s->kind, S("video")));
        Transceiver* t = l.transceiver >= 0 ? peer_transceiver(pc, (u32)l.transceiver) : NULL;
        l.refused |= t && t->stopping;
        if (t && !l.refused) {
            if (t->slot != (int)i)
                transceiver_place(t, (int)i, l.mid);
        }
        if (t)
            track_there(o, t, s, !l.refused && s->sends);
        if (t && !s->port && !s->bundle_only)
            transceiver_stop(t);
        first &= l.refused;
        vec_push(&made, l);
    }
    lines_free(&pc->lines);
    pc->lines = made;
    take_way(pc, d, true);
    decide_lead(pc, d->lite);
    pc->remote_offers = true;
    pc->signal        = SIGNAL_REMOTE_OFFER;
}

/**
 * Take the answer of the other end to our offer.
 * @param o (Op*)
 * @param d (const Sdp*)
 * @param last (bool) false: a pranswer
 * @return (void)
 */
static void remote_answer(Op* o, const Sdp* d, bool last) {
    Peer* pc    = o->pc;
    pc->bundled = true;
    bool first  = true;
    for (size_t i = 0; i < pc->lines.n; i++) {
        const SdpSection* s = i < d->sections.n ? &d->sections.p[i] : NULL;
        RtcLine *was = &pc->lines.p[i], l = {0};
        const bool ours = was->refused;
        l.refused       = !s || !peer_match(pc, s, false, &l) || ours;
        if (s && !l.refused && !first && d->bundle.n && !bundled(d, s))
            l.refused = true;
        l.transceiver = was->transceiver;
        l.messages    = was->messages;
        memcpy(l.mid, was->mid, sizeof l.mid);
        const bool again = was->noffered > 0;
        l.noffered       = again ? was->noffered : was->n;
        memcpy(l.offered, again ? was->offered : was->payload, sizeof l.offered);
        memcpy(l.offered_as, again ? was->offered_as : was->codec, sizeof l.offered_as);
        for (int k = 0; k < was->n; k++)
            free((char*)was->fmtp[k].p);
        *was           = l;
        Transceiver* t = l.transceiver >= 0 ? peer_transceiver(pc, (u32)l.transceiver) : NULL;
        if (t && s)
            track_there(o, t, s, !l.refused && s->sends && t->way & WAY_RECEIVE);
        first &= l.refused;
    }
    take_way(pc, d, false);
    pc->remote_offers = false;
    if (last)
        agree(o);
    else
        pc->signal = SIGNAL_REMOTE_PRANSWER;
}

/**
 * setRemoteDescription.
 * @param w (WCall*)
 * @param i (const WVal*) of RTCSessionDescriptionInit
 * @return (JSValue)
 */
static JSValue set_remote(WCall* w, const WVal* i) {
    Peer* pc          = PC;
    const int t       = i[WD_RTCSessionDescriptionInit_type].e;
    const Str sdp     = i[WD_RTCSessionDescriptionInit_sdp].s;
    const RtcSignal s = pc->signal;
    const bool offer  = t == WE_RTCSdpType_offer;
    if (pc->closed)
        return refuse(w, "InvalidStateError", "The connection is closed.");
    Op o = op_begin(pc);
    if (t == WE_RTCSdpType_rollback) {
        if (s != SIGNAL_REMOTE_OFFER && s != SIGNAL_REMOTE_PRANSWER)
            return refuse(w, "InvalidStateError", "There is nothing to roll back.");
        roll_back(&o);
        return op_end(&o);
    }
    if (offer ? s == SIGNAL_LOCAL_PRANSWER || s == SIGNAL_REMOTE_PRANSWER
              : s != SIGNAL_LOCAL_OFFER && s != SIGNAL_REMOTE_PRANSWER)
        return refuse(w, "InvalidStateError", "The description does not fit the state.");
    Sdp d;
    if (!sdp_parse(sdp, &d)) {
        JSValue p = refuse(w, "OperationError", d.error);
        sdp_free(&d);
        return p;
    }
    if (offer && s == SIGNAL_LOCAL_OFFER)
        roll_back(&o);
    char* text = str_dupz(sdp);
    if (offer)
        remote_offer(&o, &d);
    put(&pc->remote_next, text);
    if (!offer)
        remote_answer(&o, &d, t == WE_RTCSdpType_answer);
    sdp_free(&d);
    return op_end(&o);
}

WEB_OP(RTCPeerConnection, setRemoteDescription) {
    JSValue p = set_remote(w, w->a[0].dict);
    return w->overload == 1 ? with_callbacks(w, p, 1) : p;
}

/**
 * Tell whether a candidate names a section that there is.
 * @param pc (const Peer*)
 * @param mid (const WVal*)
 * @param line (const WVal*)
 * @return (bool)
 */
static bool names_line(const Peer* pc, const WVal* mid, const WVal* line) {
    if (mid->kind == WT_UNDEF)
        return line->kind != WT_UNDEF && line->u < pc->lines.n;
    for (size_t i = 0; i < pc->lines.n; i++)
        if (str_eq(str_c(pc->lines.p[i].mid), mid->s))
            return true;
    return false;
}

WEB_OP(RTCPeerConnection, addIceCandidate) {
    static const WVal none;
    const WVal* d    = w->a[0].kind == WT_DICT ? w->a[0].dict : NULL;
    const Str c      = d ? d[WD_RTCIceCandidateInit_candidate].s : S("");
    const WVal *mid  = d ? &d[WD_RTCIceCandidateInit_sdpMid] : &none,
               *line = d ? &d[WD_RTCIceCandidateInit_sdpMLineIndex] : &none,
               *name = d ? &d[WD_RTCIceCandidateInit_usernameFragment] : &none;
    const bool all   = mid->kind == WT_UNDEF && line->kind == WT_UNDEF;
    if (PC->closed)
        return refuse(w, "InvalidStateError", "The connection is closed.");
    if (c.n && all)
        return web_type_error(w, "sdpMid and sdpMLineIndex are both null.");
    if (!PC->remote_now && !PC->remote_next)
        return refuse(w, "InvalidStateError", "There is no remote description.");
    if (!all && !names_line(PC, mid, line))
        return refuse(w, "OperationError", "There is no such section.");
    const bool past =
        name->kind != WT_UNDEF && name->s.n && !str_eq(name->s, str_c(PC->remote_name));
    if (!c.n && !past)
        rtc_peer_done(PC->k);
    else if (c.n && !str_starts(c, S("candidate:")) && !str_starts(c, S("a=candidate:")))
        return refuse(w, "OperationError", "The candidate cannot be read.");
    else if (!past)
        rtc_candidate(PC->k, c);
    JSValue p = web_resolved(w->w, JS_UNDEFINED);
    return w->overload == 1 ? with_callbacks(w, p, 1) : p;
}

/**
 * Return a description as an object, the same one as long as it says the same.
 * @param pc (Peer*)
 * @param sdp (const char*) or NULL
 * @param type (const char*)
 * @param ours (bool) with the candidates that were found
 * @return (JSValue)
 */
static JSValue described(Peer* pc, const char* sdp, const char* type, bool ours) {
    Buf b = {0};
    if (!sdp)
        return JS_NULL;
    if (ours)
        peer_text(pc, sdp, &b);
    else
        buf_puts(&b, str_c(sdp));
    JSValue *of = &pc->shown[ours ? 0 : 2], v = 0;
    for (int i = 0; i < 2 && !v; i++)
        if (of[i] && rtc_description_is(of[i], type, buf_str(&b)))
            v = of[i];
    if (!v) {
        v     = rtc_description(pc->t.o.w, type, buf_str(&b));
        of[1] = of[0];
        of[0] = v;
    }
    buf_free(&b);
    return v;
}

/**
 * Name the type of a description that is not in effect yet.
 * @param pc (const Peer*)
 * @param ours (bool)
 * @return (const char*)
 */
static const char* pending_type(const Peer* pc, bool ours) {
    if (ours ? pc->local_offers : pc->remote_offers)
        return "offer";
    return pc->signal == (ours ? SIGNAL_LOCAL_PRANSWER : SIGNAL_REMOTE_PRANSWER) ? "pranswer"
                                                                                 : "answer";
}

WEB_GET(RTCPeerConnection, currentLocalDescription) {
    return described(PC, PC->local_now, PC->local_now_type, true);
}

WEB_GET(RTCPeerConnection, pendingLocalDescription) {
    return described(PC, PC->local_next, pending_type(PC, true), true);
}

WEB_GET(RTCPeerConnection, localDescription) {
    return PC->local_next ? wi_RTCPeerConnection_pendingLocalDescription_get(w)
                          : wi_RTCPeerConnection_currentLocalDescription_get(w);
}

WEB_GET(RTCPeerConnection, currentRemoteDescription) {
    return described(PC, PC->remote_now, PC->remote_now_type, false);
}

WEB_GET(RTCPeerConnection, pendingRemoteDescription) {
    return described(PC, PC->remote_next, pending_type(PC, false), false);
}

WEB_GET(RTCPeerConnection, remoteDescription) {
    return PC->remote_next ? wi_RTCPeerConnection_pendingRemoteDescription_get(w)
                           : wi_RTCPeerConnection_currentRemoteDescription_get(w);
}

WEB_GET(RTCPeerConnection, signalingState) {
    static const char* const names[] = {"stable",
                                        "have-local-offer",
                                        "have-remote-offer",
                                        "have-local-pranswer",
                                        "have-remote-pranswer",
                                        "closed"};
    return web_str(w->w, str_c(names[PC->signal_told]));
}

WEB_GET(RTCPeerConnection, iceGatheringState) {
    static const char* const names[] = {"new", "gathering", "complete"};
    return web_str(w->w, str_c(names[PC->gathering]));
}

WEB_GET(RTCPeerConnection, iceConnectionState) {
    return web_str(w->w, PC->closed ? S("closed") : str_c(rtc_ice_names[PC->ice_state]));
}

WEB_GET(RTCPeerConnection, connectionState) {
    static const char* const names[] = {"new",          "connecting", "connected",
                                        "disconnected", "failed",     "closed"};
    return web_str(w->w, str_c(names[PC->closed ? CONN_CLOSED : PC->state]));
}

WEB_GET(RTCPeerConnection, canTrickleIceCandidates) {
    const char* sdp = PC->remote_next ? PC->remote_next : PC->remote_now;
    return sdp ? js_bool(str_find(str_c(sdp), S("trickle")) >= 0) : JS_NULL;
}

WEB_GET(RTCPeerConnection, sctp) {
    bool on = false;
    for (size_t i = 0; i < PC->lines.n; i++)
        on |= PC->lines.p[i].messages && !PC->lines.p[i].refused;
    return on ? rtc_sctp_object(PC) : JS_NULL;
}

WEB_OP(RTCPeerConnection, restartIce) {
    if (!PC->closed) {
        PC->restart = true;
        peer_renegotiate(PC);
    }
    return JS_UNDEFINED;
}

WEB_OP(RTCPeerConnection, getConfiguration) {
    JSValue o                        = js_object(w->cx);
    static const char* const names[] = {"iceServers", "certificates"};
    for (int i = 0; i < 2; i++) {
        JSValue v = PC->config ? js_get(w->cx, PC->config, str_c(names[i])) : JS_UNDEFINED;
        js_set(w->cx, o, str_c(names[i]), js_is_object(v) ? v : js_array(w->cx, NULL, 0));
    }
    js_set(w->cx, o, S("iceTransportPolicy"),
           web_str(w->w, PC->g.relay_only ? S("relay") : S("all")));
    js_set(w->cx, o, S("bundlePolicy"), web_str(w->w, S("max-bundle")));
    js_set(w->cx, o, S("rtcpMuxPolicy"), web_str(w->w, S("require")));
    js_set(w->cx, o, S("iceCandidatePoolSize"), js_int(0));
    return o;
}

WEB_OP(RTCPeerConnection, setConfiguration) {
    RtcGather g = {0};
    if (PC->closed)
        return web_fail(w, "InvalidStateError", "The connection is closed.");
    if (js_is_exception(read_servers(w, w->a[0].dict, &g)))
        return JS_EXCEPTION;
    PC->g      = g;
    PC->config = js_is_object(w->a[0].v) ? w->a[0].v : 0;
    return JS_UNDEFINED;
}

WEB_OP(RTCPeerConnection, getStats) {
    const Track* track = w->argc && w->a[0].kind == WT_IFACE ? w->a[0].p : NULL;
    const Transceiver *t, *only = NULL;
    int half = 0;
    for (u32 i = 0; track && (t = peer_transceiver(PC, i)); i++) {
        if (t->sent != w->a[0].v && t->track != w->a[0].v)
            continue;
        if (only)
            return refuse(w, "InvalidAccessError", "There are several senders or receivers.");
        only = t;
        half = t->sent == w->a[0].v ? WAY_SEND : WAY_RECEIVE;
    }
    if (track && !only)
        return refuse(w, "InvalidAccessError", "There is no sender or receiver for the track.");
    return web_resolved(w->w, rtc_stats_report(PC, only, half));
}

WEB_OP(RTCPeerConnection, close) {
    Peer* pc = PC;
    Transceiver* t;
    if (pc->closed)
        return JS_UNDEFINED;
    web_unask(w->w, SELF(pc));
    channels_silence(pc);
    for (u32 i = 0; (t = peer_transceiver(pc, i)); i++)
        transceiver_stop(t);
    let_go(pc);
    if (w->w->page)
        page_media_changed(w->w->page);
    return JS_UNDEFINED;
}
