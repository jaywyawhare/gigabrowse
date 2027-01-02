#include "wire.h"

#define ID(T) IPC_NUM(T, id, UINT64_MAX)
#define FLAG(T, m) IPC_NUM(T, m, 1)

// clang-format off
static const IpcMessage messages[WM_COUNT] = {
    [WM_SETUP] = IPC_MESSAGE(WmSetup, IPC_BROKER, FLAG(WmSetup, insecure),
                             IPC_STR(WmSetup, dns, 4096), IPC_BLOB(WmSetup, roots, WIRE_ROOTS)),
    [WM_DNS]   = IPC_MESSAGE(WmText, IPC_BROKER, IPC_STR(WmText, text, 4096)),
    [WM_DNS_PAST] = IPC_MESSAGE(WmText, IPC_BROKER, IPC_STR(WmText, text, 4096)),
    [WM_START] =
        IPC_MESSAGE(WmStart, IPC_BROKER, ID(WmStart), IPC_NUM(WmStart, total, SIZE_MAX),
                    IPC_BLOB(WmStart, method, WIRE_ASK), IPC_BLOB(WmStart, host, WIRE_ASK),
                    IPC_BLOB(WmStart, target, WIRE_ASK), IPC_BLOB(WmStart, authority, WIRE_ASK),
                    IPC_BLOB(WmStart, partition, WIRE_ASK), IPC_BLOB(WmStart, headers, WIRE_ASK),
                    IPC_BLOB(WmStart, known, WIRE_KNOWN * sizeof(OsAddr)),
                    IPC_BLOB(WmStart, pins, 16 * 32),
                    IPC_STR(WmStart, proxy, 255), IPC_NUM(WmStart, proxy_kind, OS_PROXY_HTTPS),
                    IPC_NUM(WmStart, proxy_port, 65535),
                    IPC_NUM(WmStart, port, 65535), IPC_NUM(WmStart, priority, 2 * WIRE_PRIORITY),
                    IPC_NUM(WmStart, urgency, 7), IPC_NUM(WmStart, outside, NEAR_ALL),
                    IPC_NUM(WmStart, decode, DECODE_EARLY), FLAG(WmStart, tls), FLAG(WmStart, cred),
                    FLAG(WmStart, ws), FLAG(WmStart, wt), FLAG(WmStart, no_retry),
                    FLAG(WmStart, incremental),
                    FLAG(WmStart, fresh), FLAG(WmStart, connect)),
    [WM_BODY] = IPC_MESSAGE(WmBytes, IPC_BROKER, ID(WmBytes), IPC_BLOB(WmBytes, bytes, WIRE_PART)),
    [WM_DECODE] =
        IPC_MESSAGE(WmDecode, IPC_BROKER, ID(WmDecode), IPC_NUM(WmDecode, total, MAX_BODY_BUFFER),
                    IPC_BLOB(WmDecode, coding, MAX_HEAD_BYTES)),
    [WM_CANCEL]      = IPC_MESSAGE(WmId, IPC_BROKER, ID(WmId)),
    [WM_PAUSE]       = IPC_MESSAGE(WmPause, IPC_BROKER, ID(WmPause), FLAG(WmPause, on)),
    [WM_FORGET]      = IPC_MESSAGE(WmForget, IPC_BROKER, IPC_STR(WmForget, site, 4096)),
    [WM_SOCKET_TAKE] = IPC_MESSAGE(WmTake, IPC_BROKER, ID(WmTake), FLAG(WmTake, deflate),
                                   FLAG(WmTake, no_context)),
    [WM_SOCKET_SEND] =
        IPC_MESSAGE(WmPart, IPC_BROKER, ID(WmPart), IPC_BLOB(WmPart, bytes, WIRE_PART),
                    FLAG(WmPart, binary), FLAG(WmPart, more)),
    [WM_SOCKET_CLOSE] = IPC_MESSAGE(WmClose, IPC_BROKER, ID(WmClose), IPC_NUM(WmClose, code, 65535),
                                    IPC_BLOB(WmClose, reason, WIRE_REASON), FLAG(WmClose, orphan)),
    [WM_TRUSTED]      = IPC_MESSAGE(WmFlag, IPC_BROKER, FLAG(WmFlag, ok)),
    [WM_PING]         = IPC_MESSAGE(WmFlag, IPC_BROKER, FLAG(WmFlag, ok)),
    [WM_OWN_CERTS]    = IPC_MESSAGE(WmFlag, IPC_BROKER, FLAG(WmFlag, ok)),
    [WM_DNS_PROXY]    = IPC_MESSAGE(WmProxy, IPC_BROKER, IPC_NUM(WmProxy, kind, OS_PROXY_HTTPS),
                                    IPC_NUM(WmProxy, port, 65535), IPC_STR(WmProxy, host, 255)),

    [WM_PROXY_LOGIN] =
        IPC_MESSAGE(WmProxyLogin, IPC_BROKER, IPC_NUM(WmProxyLogin, kind, OS_PROXY_HTTPS),
                    IPC_NUM(WmProxyLogin, port, 65535), IPC_STR(WmProxyLogin, host, 255),
                    IPC_BLOB(WmProxyLogin, user, PROXY_LOGIN_MOST),
                    IPC_BLOB(WmProxyLogin, password, PROXY_LOGIN_MOST)),

    [WM_WAY] =
        IPC_MESSAGE(WmWay, IPC_BROKER, ID(WmWay), IPC_NUM(WmWay, kind, OS_PROXY_HTTPS),
                    IPC_NUM(WmWay, port, 65535), IPC_STR(WmWay, host, 255),
                    IPC_NUM(WmWay, to_port, 65535), IPC_STR(WmWay, to, 255)),

    [WM_TOKEN] = IPC_MESSAGE(WmBytes, IPC_BROKER, ID(WmBytes), IPC_BLOB(WmBytes, bytes, WIRE_PART)),

    [WM_PONG]    = IPC_MESSAGE(WmFlag, IPC_CHILD, FLAG(WmFlag, ok)),
    [WM_REACHED] = IPC_MESSAGE(WmId, IPC_CHILD, ID(WmId)),
    [WM_HEAD]    = IPC_MESSAGE(WmHead, IPC_CHILD, ID(WmHead), IPC_NUM(WmHead, until, 1ull << 52),
                               IPC_NUM(WmHead, status, 999), IPC_NUM(WmHead, reach, NEAR_COMPUTER),
                               IPC_NUM(WmHead, proto, P_H3),
                               IPC_BLOB(WmHead, reason, MAX_HEAD_BYTES),
                               IPC_BLOB(WmHead, headers, 2 * MAX_HEAD_BYTES),
                               IPC_STR(WmHead, issuer, sizeof((NetCert*)0)->issuer - 1)),
    [WM_DATA]  = IPC_MESSAGE(WmBytes, IPC_CHILD, ID(WmBytes), IPC_BLOB(WmBytes, bytes, WIRE_PART)),
    [WM_PLAIN] = IPC_MESSAGE(WmBytes, IPC_CHILD, ID(WmBytes), IPC_BLOB(WmBytes, bytes, WIRE_PART)),
    [WM_SENT]  = IPC_MESSAGE(WmSent, IPC_CHILD, ID(WmSent), IPC_NUM(WmSent, n, SIZE_MAX)),
    [WM_DONE]  = IPC_MESSAGE(WmDone, IPC_CHILD, ID(WmDone), IPC_STR(WmDone, error, WIRE_ERROR)),
    [WM_SOCKET_MESSAGE] =
        IPC_MESSAGE(WmPart, IPC_CHILD, ID(WmPart), IPC_BLOB(WmPart, bytes, WIRE_PART),
                    FLAG(WmPart, binary), FLAG(WmPart, more)),
    [WM_SOCKET_SENT] = IPC_MESSAGE(WmSent, IPC_CHILD, ID(WmSent), IPC_NUM(WmSent, n, SIZE_MAX)),
    [WM_SOCKET_END] =
        IPC_MESSAGE(WmEnd, IPC_CHILD, ID(WmEnd), IPC_NUM(WmEnd, code, 4999),
                    IPC_STR(WmEnd, reason, WIRE_REASON), FLAG(WmEnd, clean), FLAG(WmEnd, error)),
    [WM_TRUST] = IPC_MESSAGE(WmTrust, IPC_CHILD, IPC_STR(WmTrust, host, 300),
                             IPC_BLOB(WmTrust, chain, WIRE_CHAIN)),
    [WM_DNS_GONE] = IPC_MESSAGE(WmProxy, IPC_CHILD, IPC_NUM(WmProxy, kind, OS_PROXY_HTTPS),
                                IPC_NUM(WmProxy, port, 65535), IPC_STR(WmProxy, host, 255)),
    [WM_WAY_ASK] =
        IPC_MESSAGE(WmWay, IPC_CHILD, ID(WmWay), IPC_NUM(WmWay, kind, OS_PROXY_HTTPS),
                    IPC_NUM(WmWay, port, 65535), IPC_STR(WmWay, host, 255),
                    IPC_NUM(WmWay, to_port, 65535), IPC_STR(WmWay, to, 255)),
    [WM_TOKEN_ASK] =
        IPC_MESSAGE(WmBytes, IPC_CHILD, ID(WmBytes), IPC_STR(WmBytes, bytes, 255)),
};
// clang-format on

const IpcProtocol netwire_protocol = {"network", messages, WM_COUNT};

/**
 * Return the proxy that a message names.
 * @param n (Net*)
 * @param kind (u32)
 * @param host (Str)
 * @param port (u32)
 * @return (const Proxy*) NULL: none
 */
const Proxy* netwire_proxy(Net* n, u32 kind, Str host, u32 port) {
    return kind ? proxy_entry(n, &(Proxy){.kind = (u8)kind, .host = host, .port = (int)port})
                : NULL;
}

/**
 * Append headers as bytes, without those that no server or page should have sent.
 * @param h (const Headers*)
 * @param out (Buf*)
 * @return (void)
 */
void netwire_put_headers(const Headers* h, Buf* out) {
    Buf b = {0};
    u32 n = 0;
    for (size_t i = 0; i < h->n && n < MAX_HEADERS; i++) {
        if (!header_name_ok(h->p[i].name) || !header_value_ok(h->p[i].value))
            continue;
        ser_str(&b, h->p[i].name);
        ser_str(&b, h->p[i].value);
        n++;
    }
    ser_u32(out, n);
    buf_puts(out, buf_str(&b));
    buf_free(&b);
}

/**
 * Read headers, each of which has to be one that HTTP allows, up to the last byte.
 * @param bytes (Str)
 * @param out (Headers*) empty when that fails
 * @return (bool)
 */
bool netwire_get_headers(Str bytes, Headers* out) {
    Reader r    = {.s = bytes};
    const u32 n = rd_u32(&r);
    r.bad |= n > MAX_HEADERS;
    for (u32 i = 0; i < n && !r.bad; i++) {
        const Str name = rd_str(&r), value = rd_str(&r);
        r.bad |= !header_name_ok(name) || !header_value_ok(value);
        if (!r.bad)
            headers_add(out, name, value);
    }
    if (!r.bad && !r.s.n)
        return true;
    headers_free(out);
    return false;
}

/**
 * Tell whether an answer can have a body.
 * @param status (int)
 * @param head (bool) the question was HEAD
 * @return (bool)
 */
bool netwire_has_body(int status, bool head) {
    return !head && status != 204 && status != 205 && status != 304;
}

/**
 * Append a message, or an end, to a queue.
 * @param q (WireQueue*)
 * @param p (WirePiece) taken over
 * @return (void)
 */
void netwire_queue_add(WireQueue* q, WirePiece p) {
    if (q->first > q->all.n / 2) {
        memmove(q->all.p, q->all.p + q->first, (q->all.n - q->first) * sizeof *q->all.p);
        q->all.n -= q->first;
        q->first = 0;
    }
    q->bytes += p.data.n;
    vec_push(&q->all, p);
}

/**
 * Drop the first piece of a queue.
 * @param q (WireQueue*)
 * @return (void)
 */
void netwire_queue_next(WireQueue* q) {
    buf_free(&q->all.p[q->first++].data);
    q->at = 0;
    if (q->first == q->all.n)
        q->first = q->all.n = 0;
}

/**
 * Free a queue with all that waits in it.
 * @param q (WireQueue*)
 * @return (void)
 */
void netwire_queue_free(WireQueue* q) {
    while (q->first < q->all.n)
        netwire_queue_next(q);
    vec_free(&q->all);
    *q = (WireQueue){0};
}

/**
 * Send messages in parts for as long as the other side is not behind with reading.
 * @param q (WireQueue*)
 * @param c (IpcChannel*)
 * @param message (u32) WM_SOCKET_SEND or WM_SOCKET_MESSAGE
 * @param id (u64)
 * @param may (f64*)
 * @return (void)
 */
void netwire_queue_send(WireQueue* q, IpcChannel* c, u32 message, u64 id, f64* may) {
    while (q->first < q->all.n && !q->all.p[q->first].close && ipc_unsent(c) < WIRE_WAITING &&
           *may >= 1) {
        *may -= 1;
        const WirePiece* p = &q->all.p[q->first];
        const Str part     = str_sub(buf_str(&p->data), q->at, q->at + WIRE_PART);
        const WmPart m     = {id, part, p->binary, q->at + part.n < p->data.n};
        if (!ipc_send(c, message, 0, &m))
            return;
        q->at += part.n;
        q->bytes -= part.n;
        if (!m.more)
            netwire_queue_next(q);
    }
}
