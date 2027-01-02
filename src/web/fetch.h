#ifndef WEB_FETCH_H
#define WEB_FETCH_H
#include "event.h"

#define HOLD(v) __asm__ volatile("" : : "r"(v))
#define OP(v) js_opaque_any((v), NULL)
#define SELF(p) (((WebObj*)(p))->self)

typedef JSValue (*WebStep)(Web* w, JSValue d, JSValue v);
JSValue web_react(Web* w, JSValue promise, WebStep ok, WebStep err, JSValue d);
void web_handled(Web* w, JSValue promise);
void web_microtask(Web* w, WebStep fn, JSValue d, JSValue v);
JSValue web_resolved(Web* w, JSValue v);
JSValue web_take(Web* w);
JSValue web_type_exception(Web* w, const char* fmt, ...) PRINTF_LIKE(2, 3);

typedef struct WebState {
    void (*trace)(JSTracer* t, void* self);
    void (*free)(void* self);
    JSValue self;
} WebState;

void* web_state_new(Web* w, size_t size, void (*trace)(JSTracer*, void*), void (*fin)(void*));

typedef JSValue (*StreamFn)(Web* w, JSValue data, JSValue a, JSValue b);

typedef struct StreamAlgo {
    StreamFn c;
    JSValue fn, self;
} StreamAlgo;

typedef struct ReadOps {
    void (*chunk)(Web* w, JSValue d, JSValue chunk);
    void (*close)(Web* w, JSValue d, JSValue chunk);
    void (*error)(Web* w, JSValue d, JSValue e);
} ReadOps;

JSValue web_readable(Web* w, StreamFn pull, StreamFn cancel, JSValue data, f64 hwm, bool bytes);
JSValue web_readable_of(Web* w, WebIfaceId iface, StreamFn pull, StreamFn cancel, JSValue data,
                        f64 hwm, bool bytes);
JSValue web_writable_of(Web* w, WebIfaceId iface, StreamFn write, StreamFn close, StreamFn abort,
                        JSValue data);
void web_rs_trace(JSTracer* t, void* p);
void web_ws_trace(JSTracer* t, void* p);
void web_ws_free(JSRuntime* rt, void* p);
JSValue web_readable_transfer(Web* to, void* self, bool check);
JSValue web_writable_transfer(Web* to, void* self, bool check);
bool web_readable_enqueue(Web* w, JSValue stream, JSValue chunk);
void web_readable_close(Web* w, JSValue stream);
void web_readable_error(Web* w, JSValue stream, JSValue e);
f64 web_readable_desired(JSValue stream);
bool web_readable_wants(JSValue stream);
bool web_stream_locked(JSValue stream);
bool web_stream_disturbed(JSValue stream);
JSValue web_readable_reader(Web* w, JSValue stream);
void web_reader_read(Web* w, JSValue reader, const ReadOps* ops, JSValue d);
void web_reader_release(Web* w, JSValue reader);
JSValue web_readable_cancel(Web* w, JSValue stream, JSValue reason);
bool web_readable_tee(Web* w, JSValue stream, bool clone, JSValue out[2]);
JSValue web_stream_pipe(Web* w, JSValue readable, JSValue writable);
bool web_readable_errored(JSValue stream, JSValue* e);
JSValue web_writable(Web* w, StreamFn write, StreamFn close, StreamFn abort, JSValue data);
JSValue web_transform(Web* w, StreamFn transform, StreamFn flush, StreamFn cancel, JSValue data);
bool web_transform_enqueue(Web* w, JSValue controller, JSValue chunk);
JSValue web_transform_side(JSValue ts, bool writable);
JSValue web_u8(Web* w, Str bytes);
void web_read_all(Web* w, JSValue stream, void (*ok)(Web* w, JSValue d, Str bytes),
                  void (*err)(Web* w, JSValue d, JSValue e), JSValue d);

typedef struct Bytes {
    int refs;
    Buf b;
} Bytes;

Bytes* bytes_new(Buf* take);
Bytes* bytes_ref(Bytes* b);
void bytes_unref(Bytes* b);

typedef struct WebBlob {
    WebObj o;
    Bytes* b;
    size_t off, n;
    Str type;
    bool file;
    Str name;
    f64 mtime;
} WebBlob;

/**
 * Return the bytes of a blob, borrowed from its shared buffer; empty for an empty blob.
 * @param b (const WebBlob*)
 * @return (Str)
 */
static inline Str blob_bytes(const WebBlob* b) {
    return b->n ? str_n(b->b->b.p + b->off, b->n) : S("");
}

JSValue web_blob(Web* w, Buf* take, Str type);
JSValue web_blob_typed(Web* w, Buf* take, Str type);
JSValue web_file(Web* w, Buf* take, Str type, Str name, f64 mtime);
JSValue web_file_list(Web* w, const JSValue* files, u32 n);
JSValue web_blob_stream(Web* w, JSValue blob);
bool web_blob_url_get(Str url, Buf* body, Buf* type);
bool web_blob_url_live(Str url);
u64 web_blob_owner(Web* w);
void web_blob_urls_drop(Web* w);
void web_blob_urls_init(Web* w);
Str web_buffer_arg(const WVal* v);
struct evp_pkey_st* web_p256(Str point, Str d);

typedef struct FormEntry {
    Str name;
    Str value;
    JSValue file;
} FormEntry;

typedef struct WebFormData {
    WebObj o;
    VEC(FormEntry) e;
} WebFormData;

WebFormData* web_formdata_new(Web* w);
void web_formdata_add(WebFormData* f, Str name, Str value);
void web_formdata_add_file(WebFormData* f, Str name, JSValue file);
JSValue web_form_entries(Web* w, Element* form, Element* submitter);
void web_multipart_encode(WebFormData* f, const char* charset, Buf* out, Buf* boundary);
void web_put_crlf(Str s, Buf* out);
bool web_multipart_decode(Web* w, Str body, Str boundary, WebFormData* f);

typedef struct Pair {
    Str k, v;
} Pair;

typedef struct UrlParams {
    WebObj o;
    VEC(Pair) l;
    JSValue url;
} UrlParams;

void web_params_string(const UrlParams* p, Buf* out);

typedef struct WebBody WebBody;

struct WebBody {
    WebState s;
    Buf buf;
    size_t given;
    bool complete, used, from_stream;
    JSValue error, stream, pull;
    JSValue wait;
    u8 want;
    Str type;
    void (*cancel)(Web* w, void* ud);
    void* ud;
    void (*eaten)(Web* w, void* ud);
    JSWasmFeed* feed;
};

WebBody* web_body_new(Web* w);
JSValue web_body_extract(WCall* w, const WVal* v, Buf* type);
JSValue web_body_clone(Web* w, JSValue* body);
void web_body_push(Web* w, WebBody* b, Str chunk);
void web_body_finish(Web* w, WebBody* b, JSValue error);
bool web_body_used(const WebBody* b);
bool web_body_unusable(const WebBody* b);
JSValue web_body_stream(Web* w, JSValue body);
void web_decode_utf8(Str s, Buf* out);
void web_decode_utf8_keep(Str s, Buf* out);
JSValue web_text_stream(Web* w, JSValue readable);
JSValue web_byte_str(Web* w, Str latin1);
void web_progress(Web* w, JSValue target, const char* type, bool computable, f64 loaded, f64 total);
void web_base64(Str s, Buf* out);

typedef struct WebOp {
    struct WebOp *next, **at;
    Web* w;
    void (*kill)(struct WebOp* op);
    JSValue* root;
} WebOp;

void web_op_add(Web* w, WebOp* op, JSValue keep, void (*kill)(WebOp*));
void web_op_remove(WebOp* op);
NetRequest* web_fetch_start(Web* w, NetFetch* f, const NetCallbacks* cb);
void web_net_referrer(Web* w, Str referrer, NetFetch* f);

typedef enum {
    GUARD_NONE,
    GUARD_REQUEST,
    GUARD_REQUEST_NO_CORS,
    GUARD_RESPONSE,
    GUARD_IMMUTABLE
} HeaderGuard;

typedef struct WebHeaders {
    WebObj o;
    Headers h;
    u8 guard;
    VEC(u32) order;
    bool sorted;
    Headers view;
} WebHeaders;

WebHeaders* web_headers_new(Web* w, HeaderGuard g);
bool web_url_parse(Web* w, Str in, Url* out);

typedef struct WebHasBody {
    WebObj o;
    JSValue body, headers;
} WebHasBody;

JSValue web_body_buffer(Web* w, WebHasBody* o);
bool web_body_module(Web* w, WebHasBody* o, JSValue promise, bool instantiate, JSValue imports,
                     const char* who);
const char* web_response_wasm(JSValue v, WebHasBody** o);

bool web_headers_fill(WCall* w, WebHeaders* h, const WVal* init);
Net* web_net(Web* w);

typedef struct WebRespInfo {
    int status;
    u8 type;
    bool redirected;
    Str text, url;
    const Headers* h;
} WebRespInfo;

JSValue web_request_from(WCall* w, const WVal* input);
JSValue web_request_make(Web* w, Str method, Str url, const Headers* h);
void web_request_info(const void* request, Str* method, Str* url, const Headers** h);
JSValue web_request_fetch(Web* w, JSValue request);
JSValue web_response_make(Web* w, const WebRespInfo* i, Buf* body);
void web_response_info(const void* response, WebRespInfo* i);
JSValue web_response_inside(JSValue response);
JSValue web_request_of(Web* w, const NetFetch* f, bool reload, bool history);
JSValue web_request_start(Web* w, JSValue request,
                          NetRequest* (*begin)(void* ud, Web* w, const NetCallbacks* cb), void* ud);
void web_request_abort(JSValue request);

typedef struct WebUrl {
    WebObj o;
    Url u;
    JSValue params;
} WebUrl;
struct Json;
bool web_pattern_put(WCall* w, const WVal* in, Str base, Buf* out);
bool web_pattern_fits(const struct Json* p, Str url, bool (*stop)(void*), void* ud);
#endif
