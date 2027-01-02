#ifndef WEB_STREAMS_H
#define WEB_STREAMS_H
#include "fetch.h"

typedef enum { ST_OPEN, ST_CLOSED, ST_ERRORED, ST_ERRORING } StreamState;

typedef struct RS {
    WebObj o;
    u8 state;
    bool disturbed, detached;
    JSValue reader, ctl, error;
} RS;

typedef struct ReadReq {
    const ReadOps* ops;
    JSValue d;
} ReadReq;

typedef struct RD {
    WebObj o;
    bool byob;
    JSValue stream, closed;
    VEC(ReadReq) reqs;
    size_t head;
} RD;

typedef struct QItem {
    JSValue v;
    f64 size;
    size_t off, len;
} QItem;

typedef struct Queue {
    VEC(QItem) q;
    size_t head;
    f64 total;
} Queue;

enum { PI_NONE, PI_DEFAULT, PI_BYOB };

typedef struct PullInto {
    JSValue buffer;
    size_t buflen, off, len, filled, min;
    u8 elem, type, reader;
} PullInto;

typedef struct RC {
    WebObj o;
    JSValue stream;
    bool bytes, started, close_req, pull_again, pulling;
    f64 hwm;
    Queue q;
    StreamAlgo pull, cancel;
    JSValue size;
    u64 auto_chunk;
    JSValue byob;
    VEC(PullInto) pend;
} RC;

typedef struct BR {
    WebObj o;
    JSValue ctl, view;
} BR;

typedef struct WS {
    WebObj o;
    u8 state;
    bool backpressure, detached, abort_erroring;
    JSValue error, writer, ctl;
    VEC(JSValue) reqs;
    JSValue in_write, close_req, in_close, abort_promise, abort_reason;
    JSValue of;
} WS;

typedef struct WW {
    WebObj o;
    JSValue stream, closed, ready;
} WW;

typedef struct WC {
    WebObj o;
    JSValue stream, signal;
    bool started;
    f64 hwm;
    Queue q;
    StreamAlgo write, close, abort;
    JSValue size;
    bool cleared;
} WC;

typedef struct TS {
    WebObj o;
    JSValue readable, writable, ctl, change;
    i8 bp;
} TS;

typedef struct TC {
    WebObj o;
    JSValue stream, finish;
    StreamAlgo transform, flush, cancel;
} TC;

/**
 * Return the native ReadableStream of a wrapper that is known to be one.
 * @param v (JSValue)
 * @return (RS*)
 */
static inline RS* rs_of(JSValue v) { return OP(v); }

/**
 * Return the native controller, default or byte, of a readable stream.
 * @param v (JSValue)
 * @return (RC*)
 */
static inline RC* rc_of(JSValue v) { return OP(v); }

/**
 * Return the native reader, default or BYOB, of a wrapper that is known to be one.
 * @param v (JSValue)
 * @return (RD*)
 */
static inline RD* rd_of(JSValue v) { return OP(v); }

/**
 * Return the native WritableStream of a wrapper that is known to be one.
 * @param v (JSValue)
 * @return (WS*)
 */
static inline WS* ws_of(JSValue v) { return OP(v); }

/**
 * Return the native controller of a writable stream.
 * @param v (JSValue)
 * @return (WC*)
 */
static inline WC* wc_of(JSValue v) { return OP(v); }

/**
 * Return the native writer of a wrapper that is known to be one.
 * @param v (JSValue)
 * @return (WW*)
 */
static inline WW* ww_of(JSValue v) { return OP(v); }

void queue_trace(JSTracer* t, Queue* q);
void queue_reset(Queue* q);
void queue_free(Queue* q);

/**
 * Return the number of items that wait in the queue.
 * @param q (const Queue*)
 * @return (size_t)
 */
static inline size_t queue_n(const Queue* q) { return q->q.n - q->head; }

bool queue_put(Web* w, Queue* q, JSValue v, f64 size);
JSValue queue_take(Queue* q);
void algo_trace(JSTracer* t, StreamAlgo* a);
JSValue algo_call(Web* w, StreamAlgo* a, int argc, const JSValue* argv);
JSValue algo_promise(Web* w, StreamAlgo* a, int argc, const JSValue* argv);
bool algo_get(WCall* w, JSValue obj, const char* name, StreamAlgo* out);
bool strategy(WCall* w, const WVal* dict, f64 dflt, f64* hwm, JSValue* size);
JSValue read_result(Web* w, JSValue v, bool done);
bool pending(JSValue promise);

JSValue rs_create(Web* w, StreamAlgo start, StreamAlgo pull, StreamAlgo cancel, f64 hwm,
                  JSValue size, bool bytes);
RS* rs_new(Web* w);
bool rc_setup(Web* w, JSValue stream, StreamAlgo start, StreamAlgo pull, StreamAlgo cancel, f64 hwm,
              JSValue size, bool bytes, u64 auto_chunk);
JSValue rs_cancel(Web* w, JSValue stream, JSValue reason);
void rs_close(Web* w, RS* s);
void rs_error(Web* w, RS* s, JSValue e);
bool rc_can_enqueue(const RC* c);
bool rc_should_pull(const RC* c);
void rc_call_pull(Web* w, JSValue cv);
bool rc_enqueue(Web* w, JSValue cv, JSValue chunk);
void rc_close(Web* w, JSValue cv);
void rc_error(Web* w, JSValue cv, JSValue e);
f64 rc_desired(const RC* c, bool* null);
bool bc_enqueue(Web* w, JSValue cv, JSValue view);
bool bc_close(Web* w, JSValue cv);
JSValue bc_request(Web* w, JSValue cv);
bool bc_respond(Web* w, JSValue cv, u64 n);
bool bc_respond_view(Web* w, JSValue cv, JSValue view);
void bc_read_into(Web* w, JSValue cv, JSValue view, u64 min, ReadReq r);
JSValue rd_acquire(Web* w, JSValue stream, bool byob);
void rd_release(Web* w, JSValue reader);
void rd_read(Web* w, JSValue reader, ReadReq r);
void rd_read_into(Web* w, JSValue reader, JSValue view, u64 min, ReadReq r);
JSValue clone_u8(Web* w, JSValue view);
JSValue ws_create(Web* w, StreamAlgo start, StreamAlgo write, StreamAlgo close, StreamAlgo abort,
                  f64 hwm, JSValue size);
JSValue ws_abort(Web* w, JSValue stream, JSValue reason);
bool ws_closing(const WS* s);
JSValue ww_acquire(Web* w, JSValue stream);
void ww_release(Web* w, JSValue writer);
JSValue ww_write(Web* w, JSValue writer, JSValue chunk);
JSValue ww_close_propagate(Web* w, JSValue writer);
f64 ww_desired(WW* x, bool* null);
void wc_error_if_needed(Web* w, JSValue cv, JSValue e);
JSValue pipe_to(Web* w, JSValue src, JSValue dst, bool no_close, bool no_abort, bool no_cancel,
                WebSignal* signal);
#endif
