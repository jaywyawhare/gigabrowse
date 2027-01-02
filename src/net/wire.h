#ifndef NET_WIRE_H
#define NET_WIRE_H
#include "http.h"
#include "ipc.h"

enum {
    WIRE_PART     = 256 << 10,
    WIRE_ASK      = 900 << 10,
    WIRE_WAITING  = 1 << 20,
    WIRE_HELD     = 512 << 10,
    WIRE_PRIORITY = 1 << 24,
    WIRE_ERROR    = 300,
    WIRE_CHAIN    = 512 << 10,
    WIRE_REASON   = 123,
    WIRE_ROOTS    = 900 << 10,
    WIRE_KNOWN    = 2
};

typedef enum WireMessage {
    WM_SETUP,
    WM_DNS,
    WM_DNS_PAST,
    WM_START,
    WM_BODY,
    WM_DECODE,
    WM_CANCEL,
    WM_PAUSE,
    WM_FORGET,
    WM_SOCKET_TAKE,
    WM_SOCKET_SEND,
    WM_SOCKET_CLOSE,
    WM_TRUSTED,
    WM_PING,
    WM_OWN_CERTS,
    WM_DNS_PROXY,
    WM_PROXY_LOGIN,
    WM_WAY,
    WM_TOKEN,
    WM_PONG,
    WM_REACHED,
    WM_HEAD,
    WM_DATA,
    WM_PLAIN,
    WM_SENT,
    WM_DONE,
    WM_SOCKET_MESSAGE,
    WM_SOCKET_SENT,
    WM_SOCKET_END,
    WM_TRUST,
    WM_DNS_GONE,
    WM_WAY_ASK,
    WM_TOKEN_ASK,
    WM_COUNT
} WireMessage;

typedef struct WmSetup {
    bool insecure;
    Str dns;
    Str roots;
} WmSetup;

typedef struct WmText {
    Str text;
} WmText;

typedef struct WmProxy {
    u32 kind, port;
    Str host;
} WmProxy;

typedef struct WmWay {
    u64 id;
    u32 kind, port;
    Str host;
    u32 to_port;
    Str to;
} WmWay;

typedef struct WmProxyLogin {
    u32 kind, port;
    Str host, user, password;
} WmProxyLogin;

typedef struct WmForget {
    Str site;
} WmForget;

typedef struct WmStart {
    u64 id, total;
    Str method, host, target, authority, partition, headers, proxy;
    Str known, pins;
    u32 proxy_kind, proxy_port;
    u32 port, priority, urgency, outside, decode;
    bool tls, cred, ws, wt, no_retry, incremental, fresh, connect;
} WmStart;

typedef struct WmBytes {
    u64 id;
    Str bytes;
} WmBytes;

typedef struct WmDecode {
    u64 id, total;
    Str coding;
} WmDecode;

typedef struct WmPause {
    u64 id;
    bool on;
} WmPause;

typedef struct WmId {
    u64 id;
} WmId;

typedef struct WmSent {
    u64 id, n;
} WmSent;

typedef struct WmTake {
    u64 id;
    bool deflate, no_context;
} WmTake;

typedef struct WmPart {
    u64 id;
    Str bytes;
    bool binary, more;
} WmPart;

typedef struct WmClose {
    u64 id;
    u32 code;
    Str reason;
    bool orphan;
} WmClose;

typedef struct WmFlag {
    bool ok;
} WmFlag;

typedef struct WmHead {
    u64 id, until;
    u32 status, reach, proto;
    Str reason, headers, issuer;
} WmHead;

typedef struct WmDone {
    u64 id;
    Str error;
} WmDone;

typedef struct WmEnd {
    u64 id;
    u32 code;
    Str reason;
    bool clean, error;
} WmEnd;

typedef struct WmTrust {
    Str host, chain;
} WmTrust;

extern const IpcProtocol netwire_protocol;

const Proxy* netwire_proxy(Net* n, u32 kind, Str host, u32 port);
void netwire_put_headers(const Headers* h, Buf* out);
bool netwire_get_headers(Str bytes, Headers* out);
bool netwire_has_body(int status, bool head);

typedef struct WirePiece {
    Buf data;
    bool binary, close, orphan;
    int code;
} WirePiece;

typedef struct WireQueue {
    VEC(WirePiece) all;
    size_t first, at;
    size_t bytes;
} WireQueue;

void netwire_queue_add(WireQueue* q, WirePiece p);
void netwire_queue_next(WireQueue* q);
void netwire_queue_free(WireQueue* q);
void netwire_queue_send(WireQueue* q, IpcChannel* c, u32 message, u64 id, f64* may);

typedef struct Served Served;
size_t serve_known(const Net* n, Str host, OsAddr* a);
void serve_socket(Served* s, EvType what, Buf data, int code, bool flag);
void serve_socket_sent(Served* s, size_t n);
WsConn* ws_serve(Net* n, Xfer* x, Served* to);
void ws_serve_open(WsConn* w, bool deflate, bool no_context);
void ws_serve_send(WsConn* w, CmdType what, Str data, int code, bool flag);
void ws_serve_pause(WsConn* w, bool on);
void ws_serve_drop(WsConn* w);

bool ws_wire_message(WsConn* w, Str part, bool binary, bool more);
void ws_wire_sent(WsConn* w, u64 n);
void ws_wire_end(WsConn* w, u32 code, Str reason, bool clean, bool error);
#endif
