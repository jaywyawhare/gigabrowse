#ifndef NET_WS_H
#define NET_WS_H
#include "wire.h"

typedef enum { W_CONNECTING, W_OPEN, W_CLOSING, W_CLOSED } WsState;

typedef struct Mark {
    u64 end;
    size_t app;
} Mark;

enum { PINS_MOST = 16, PIN_BYTES = 32 };

struct WsConn {
    Net* net;
    struct Served* served;
    atomic_int refs;
    atomic_size_t buffered, inbound;
    atomic_bool paused;
    WsCallbacks cb;
    bool freed, over, wt;
    WsConn *prev, *next;
    WsConn *nprev, *nnext;
    WsState st;
    Url url;
    bool url_ok;
    Origin origin, top;
    Buf origin_s, top_s;
    Headers protocols;
    Xfer x;
    Xfer* held;
    Conn* c;
    char accept[32];
    f64 deadline;
    WsReach reach;
    u8 pins[PINS_MOST * PIN_BYTES];
    bool at_door;
    bool sent_close, got_close, orphan, deflate, peer_no_context;
    int code;
    Buf reason;
    int msg_op;
    bool msg_deflated;
    Buf msg, window;
    u64 queued;
    VEC(Mark) marks;
    size_t mark0;
    u64 id;
};

void ws_give(WsConn* w, Buf m, bool may_drop);
void ws_end(WsConn* w, int code, bool clean, bool error);

void wt_take(WsConn* w, Xfer* x);
void wt_command(WsConn* w, Str msg);
void wt_close(WsConn* w, u32 code, Str reason);
void wt_leave(WsConn* w);
#endif
