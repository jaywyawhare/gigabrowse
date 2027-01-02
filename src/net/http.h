#ifndef NET_HTTP_H
#define NET_HTTP_H
#include "internal.h"
#include "os.h"
#include <math.h>
#include <stdatomic.h>
#include <openssl/ssl.h>

typedef struct Conn Conn;
typedef struct Group Group;
typedef struct Xfer Xfer;
typedef struct Proxy Proxy;
typedef struct Fetch Fetch;
typedef struct Workers Workers;
typedef struct HttpCache HttpCache;
typedef struct Hsts Hsts;
typedef struct H2 H2;
typedef struct H3 H3;
typedef struct Quic Quic;
typedef struct Wt Wt;
typedef struct WireEnd WireEnd;
struct Served;

/**
 * Return a malloc'd, NUL-terminated copy of s; release it with str_free.
 * @param s (Str)
 * @return (Str)
 */
static inline Str str_own(Str s) { return (Str){str_dupz(s), s.n}; }

/**
 * Free a string made by str_own and empty it.
 * @param s (Str*)
 * @return (void)
 */
static inline void str_free(Str* s) {
    free((char*)s->p);
    *s = (Str){0};
}

/**
 * Append copies of all headers of s to d, keeping what d already holds.
 * @param d (Headers*)
 * @param s (const Headers*)
 * @return (void)
 */
static inline void headers_copy(Headers* d, const Headers* s) {
    for (size_t i = 0; i < s->n; i++)
        headers_add(d, s->p[i].name, s->p[i].value);
}

enum {
    MAX_HEAD_BYTES  = 256 * 1024,
    MAX_HEADERS     = 2000,
    MAX_REDIRECTS   = 20,
    CONNS_PER_GROUP = 6,
    MAX_CONNS       = 256,
    PAUSE_HIGH      = 8 << 20,
    PAUSE_LOW       = 2 << 20
};

#define MAX_BODY_BUFFER ((size_t)512 << 20)
#define CONNECT_TIMEOUT_MS 30000.0
#define ALT_TIMEOUT_MS 8000.0
#define ISSUER_ASK_MS 8000.0
#define IDLE_READ_TIMEOUT_MS 300000.0
#define KEEPALIVE_MS 90000.0
#define H2_IDLE_MS 240000.0

typedef struct H1Head {
    int major, minor, status;
    Str reason;
    Headers h;
} H1Head;

ptrdiff_t h1_parse_head(Str in, size_t* scan, H1Head* out);
void h1_head_free(H1Head* h);

enum { LEN_NONE = -1, LEN_BAD = -2 };

i64 h1_content_length(const Headers* h);

typedef struct Chunked {
    int st;
    u64 left;
    size_t aux;
} Chunked;

int chunked_next(Chunked* c, Str in, size_t* off, Str* out);

typedef struct HpEntry {
    Str name, value;
} HpEntry;

typedef struct HpTable {
    HpEntry* ring;
    size_t cap, head, n, size, max;
} HpTable;

typedef struct HpDecoder {
    HpTable t;
    size_t limit;
} HpDecoder;

typedef struct HpEncoder {
    HpTable t;
    bool resize;
    size_t min_resize;
} HpEncoder;

void hp_table_free(HpTable* t);
void hp_table_resize(HpTable* t, size_t max);
void hpack_decoder_init(HpDecoder* d, size_t limit);
void hpack_encoder_init(HpEncoder* e);
void hpack_encoder_limit(HpEncoder* e, size_t peer_max);
bool hpack_decode(HpDecoder* d, Str block, Headers* out, bool* too_big);
void hpack_encode(HpEncoder* e, Str name, Str value, bool sensitive, Buf* out);
bool huffman_decode(Str in, Buf* out);
void huffman_encode(Str in, Buf* out);
size_t huffman_length(Str in);
HpEntry* hp_table_at(const HpTable* t, size_t i);
void hp_table_add(HpTable* t, Str name, Str value);
bool hp_get_int(const u8** p, const u8* e, int prefix, u64* out);
bool hp_get_str(const u8** p, const u8* e, int prefix, Buf* tmp, Str* out);
void hp_put_int(Buf* o, u8 first, int prefix, u64 v);
void hp_put_str(Buf* o, u8 first, int prefix, Str s);

typedef struct XferOps {
    void (*headers)(Xfer* x, int status, Str reason, Headers* h);
    void (*data)(Xfer* x, Str chunk);
    void (*done)(Xfer* x, const char* err);
    void (*sent)(Xfer* x);
    void (*plain)(Xfer* x, Str chunk);
} XferOps;

typedef enum { DECODE_NOT, DECODE_WHOLE, DECODE_EARLY } XferDecode;

struct Xfer {
    const XferOps* ops;
    void* owner;
    Str method, scheme, host, target, authority, partition;
    Str pins;
    int port;
    Headers h;
    Str body;
    bool cred, ws, wt, no_retry;
    bool unused;
    u8 outside;
    u8 decode;
    const Proxy* proxy;
    bool kept;
    int priority;
    int urgency;
    bool incremental;
    Net* net;
    Group* g;
    Conn* c;
    Xfer* next;
    WireEnd* wire;
    bool waits;
    bool active, retried, fresh, paused, got_head, head_only;
    bool reached;
    u8 reach, proto;
    u32 sid;
    size_t body_off;
    u64 seq;
    i64 expect, received;
};

void xfer_start(Net* n, Xfer* x);
void xfer_connect(Net* n, Xfer* x);
void xfer_cancel(Xfer* x);
void xfer_pause(Xfer* x, bool pause);
void xfer_free(Xfer* x);

enum { MAX_ATTEMPTS = 8 };

typedef enum { CS_DNS, CS_CONNECT, CS_PROXY_TLS, CS_PROXY, CS_TLS, CS_OPEN } ConnState;

typedef enum { OFFER_WEB, OFFER_WS, OFFER_QUIC, OFFER_KINDS } OfferKind;

typedef enum { P_H1, P_H2, P_WS, P_H3 } Proto;

typedef enum {
    LOGIN_NONE,
    LOGIN_BASIC,
    LOGIN_DIGEST,
    LOGIN_NTLM,
    LOGIN_NEGOTIATE,
    LOGIN_SCHEMES
} LoginScheme;

typedef struct ConnLogin {
    u64 id;
    Buf next;
    u8 sent, leg, tries;
    bool waiting, unsent, again, redial, chunked;
    i64 drain;
} ConnLogin;

struct Conn {
    bool small_hello;
    bool moved;
    bool fallback;
    bool ech;
    bool ech_refused;
    u32 ech_round;
    bool again;
    bool retired;
    Net* net;
    Group* g;
    Conn* next;
    ConnState st;
    Proto proto;
    bool dead, tls, used, reused, rd_ready, wr_ready, tls_want_write, eof;
    int fd;
    SSL* ssl;
    SSL* outer;
    OsAddr* addrs;
    size_t naddrs, next_addr;
    int att[MAX_ATTEMPTS];
    bool att_v6[MAX_ATTEMPTS];
    bool v6;
    int natt, last_errno;
    f64 next_attempt;
    f64 deadline, idle_since, last_rx;
    Buf in;
    size_t in_off;
    Buf out;
    size_t out_off;
    Xfer* x;
    size_t scan;
    bool keep, req_sent;
    u8 step;
    int interim;
    i64 body_left;
    Chunked ch;

    enum { B_HEAD, B_LEN, B_CHUNKED, B_EOF } body;

    H2* h2;
    WsConn* ws;
    bool quic;
    Quic* q;
    H3* h3;
    Wt* wt;
    ConnLogin login;
};

typedef struct QuicLimits {
    u64 data, bidi_data, uni_data, bidi, uni, bidi_theirs;
} QuicLimits;

struct Proxy {
    Proxy* next;
    u32 number;
    u8 kind;
    int port;
    Str host;
    Str user, password;
    f64 bad_until;
    u8 scheme;
    bool no_gss;
    u32 nc;
    struct DigestAsk* digest;
};

typedef enum { WAY_DIRECT, WAY_PROXY, WAY_UNKNOWN, WAY_WAITS } NetWay;

enum { PROXY_LOGIN_MOST = 1000 };

Proxy* proxy_entry(Net* n, const Proxy* p);
void proxy_login(Net* n, Proxy* p, Str user, Str password);
void proxy_login_text(Net* n, Str text);
void basic_put(Str user, Str password, Buf* out);
void proxy_asked(Net* n, const Proxy* p);
void proxy_address(const Proxy* p, Buf* out);
bool basic_wanted(const Headers* h, Str name);
bool proxy_login_waits(Conn* c);
void proxy_login_token(Net* n, u64 id, Str token);
void proxy_token_make(Net* n, u64 id, Str host);
void proxy_login_put(Conn* c, Str method, Str uri, Buf* out);
const char* proxy_login_answer(Conn* c, const Headers* h);
void proxy_login_ok(Conn* c);
void proxy_login_free(Conn* c);
const Proxy* proxy_for(Net* n, bool tls, Str host, int port);
bool proxy_waits(Net* n, bool tls, Str host, int port);
bool proxy_scripted(Net* n, bool tls, Str host);
bool proxy_next(Xfer* x, const char* err);
bool proxy_gone(const Xfer* x, const char* err);
void proxy_bad(Net* n, const Proxy* p);
const Proxy* proxy_after(Net* n, const Proxy* gone, bool tls, Str host, int port);
bool proxy_parse(Str text, Proxy* p);
void proxy_go_on(Net* n);
bool proxy_has_names(Net* n, Str host);
void proxy_use(Net* n, Str how);
void proxy_turn(Net* n);
void proxy_begin(Net* n);
void proxy_free(Net* n);
NetWay find_way(Net* n, Str script, bool tls, Str host, int port, const Proxy** out);
void find_forget(const Net* n);
#define NET_PROXY_GONE "proxy: it cannot be reached"
#define NET_PROXY_NAMELESS "proxy: its name was not found"
#define NET_PROXY_SILENT "proxy: it did not answer in time"
#define NET_PROXY_UNTRUSTED "proxy: its certificate cannot be trusted"
#define NET_PROXY_REFUSES "proxy: it does not let us connect to this server"
bool tunnel_wanted(const Group* g);
void tunnel_begin(Conn* c);
int tunnel_run(Conn* c, const char** err);

struct Group {
    Str key;
    Str host;
    Str pins;
    const Proxy* proxy;
    Str dns_key;
    int port;
    bool tls, ws, wt;
    u8 outside;
    bool small_hello;
    bool large_hello;
    f64 hold;
    int rounds;
    bool ech_retried;
    u32 ech_round;
    OSSL_ECHSTORE* ech;
    f64 ech_until;
    f64 ech_off_until;
    f64 alt_off_until;
    int nconns, nconnecting;

    enum { ALPN_UNKNOWN, ALPN_H1, ALPN_H2 } alpn;

    int h3_port, h3_fails;
    f64 h3_until;
    f64 h3_off_until;
    f64 tcp_at;
    QuicLimits h3_limits;

    struct Issuer* issuers;

    Xfer* q;
    int redials;
};

bool issuer_ask(Conn* c);
bool issuer_waits(const Group* g);
size_t issuer_add(const Group* g, Str* chain, size_t n, size_t most);
void issuer_timers(Net* n, f64 now, f64* wake);
void issuer_forget(Group* g);

Str host_bare(Str h);
bool host_addr(Str h, OsAddr* out);
bool addr_is_inside(const OsAddr* a);
u8 addr_near(const OsAddr* a);
bool addr_nowhere(const OsAddr* a);
u8 conn_near(const Conn* c);
const char* near_error(u8 bit);
u8 near_refused(const char* err);
bool near_surely(Str host);
void near_note(Headers* h, u8 reach);
u8 near_noted(const Headers* h);
#define NEAR_NOTE S(":near")
int conn_port(const Conn* c);
void conn_opened(Conn* c);
void conn_event(Conn* c, const OsEvent* ev);
void conn_run(Conn* c);
void conn_flush(Conn* c);
void conn_fail(Conn* c, const char* err);
void conn_h1_idle(Conn* c);
void conns_timers(Net* n, f64 now, f64* wake);
void groups_pump(Net* n);
void conns_reap(Net* n);
void conns_free_all(Net* n);
void conns_forget(Net* n);
void conns_forget_site(Net* n, Str site);
bool conns_of_site(Str key, Str site);
void xfer_finish(Xfer* x, const char* err);
void xfer_requeue(Xfer* x);
void h1_send(Conn* c, Xfer* x);
void h1_fill(Conn* c);
void h1_input(Conn* c);
void h1_eof(Conn* c);
bool conn_tls_setup(Conn* c, const char** err);
void conn_tls_prepare(Net* n);
void conn_tls_free(Net* n);
bool ssl_really_blocked(void);
int conn_tls_handshake(Conn* c, char* err, size_t errn);
bool conn_proxy_tls_setup(Conn* c);
int conn_proxy_tls_handshake(Conn* c, const char** err);
ptrdiff_t conn_recv(Conn* c, char* p, size_t n);
ptrdiff_t conn_send(Conn* c, const char* p, size_t n);
void cert_keep(Net* n, Str host, const NetCert* cert);
void conn_tls_forget(Net* n, Str site);
Conn* conn_of(const SSL* s);
bool offer_set(SSL_CTX* ctx, OfferKind kind);
void offer_connection(Conn* c);
bool offer_refused(Conn* c);
void offer_forget(Group* g);
bool alt_parse(Str v, Str host, int* port, f64* age_ms);
void alt_learn(Conn* c, const Headers* h);
bool alt_wanted(Net* n, Group* g);
void alt_worked(Net* n, Group* g);
void alt_failed(Group* g, bool tried);
void alt_forget(Group* g);
bool response_split(Headers* in, int* status, Headers* out);
void h2_open(Conn* c);
bool h2_can_start(Conn* c);
bool h2_draining(const Conn* c);
void h2_start(Conn* c, Xfer* x);
void h2_input(Conn* c);
void h2_fill(Conn* c);
void h2_cancel(Conn* c, Xfer* x);
void h2_resume(Conn* c, Xfer* x);
void h2_timers(Conn* c, f64 now, f64* wake);
void h2_close(Conn* c, const char* err);
bool h2_idle(const Conn* c);
void h2_free(H2* h);

typedef struct Job {
    struct Job* next;
    void (*work)(struct Job*);
    void (*finish)(Net* n, struct Job*);
    void (*drop)(struct Job*);
} Job;

Workers* workers_new(Net* n);
void workers_close(Workers* w);
void workers_push(Workers* w, Job* j);
void workers_finish(Workers* w);
void dns_wait(Net* n, Conn* c, Str host, int port);
void dns_forget(Net* n, Conn* c);
void dns_free(Net* n);
void dns_expire(Net* n);

typedef struct DnsAnswer {
    const OsAddr* a;
    size_t n;
    const char* err;
    f64 ttl_ms;
    Str ech;
    bool h3;
    bool rr_unknown;
    bool alt_late;
    const OsAddr* alt;
    size_t nalt;
    int alt_port;
} DnsAnswer;

void dns_answered(Net* n, Str key, const DnsAnswer* r);

#define DOH_PARTITION "dns"
void doh_use(Net* n, Str url);
void doh_past_set(Net* n, Str list);
void doh_past_changed(Net* n);
bool dns_past(Net* n, Str host);
void netwire_dns_past(Net* n);
bool doh_host(Str url, Buf* host, int* port);
void doh_proxy_changed(Net* n);
void own_certs_use(Net* n, bool on);
bool doh_wanted(Net* n, const Group* g);
bool dns_local_name(Str host);
size_t doh_server_addrs(const Net* n, const Group* g, int port, OsAddr* out);
bool doh_question(Str host, u32 type, Buf* out);
void doh_ask(Net* n, Str key, Str host, int port);
void doh_timers(Net* n, f64 now, f64* wake);
void doh_free(Net* n);
bool dns_h3(Net* n, const Group* g);
Str dns_ech(Net* n, const Conn* c);

typedef struct HttpsRr HttpsRr;
typedef void (*HttpsRrFn)(void* ud, Str data);
HttpsRr* https_rr_ask(const char* host);
bool https_rr_take(HttpsRr* q, int wait_ms, HttpsRrFn got, void* ud);
void https_rr_message(Str msg, HttpsRrFn got, void* ud);
bool dns_message(Str msg, u32 want, u32* code, u32* ttl, HttpsRrFn got, void* ud);

enum { HTTPS_NAME_MAX = 255, HTTPS_HOPS = 8 };

typedef struct HttpsRecord {
    u32 priority;
    Str ech;
    bool h3;
    char target[HTTPS_NAME_MAX + 1];
    int port;
} HttpsRecord;

typedef struct HttpsPick {
    char name[HTTPS_NAME_MAX + 24];
    char alias[HTTPS_NAME_MAX + 1];
    char target[HTTPS_NAME_MAX + 1];
    int hops, port, to;
    u32 priority;
    bool got, h3;
    Buf ech;
} HttpsPick;

bool https_rr_read(Str rr, int port, HttpsRecord* out);
void https_pick_begin(HttpsPick* p, Str host, int port);
void https_pick_add(HttpsPick* p, Str rr);
bool https_pick_follow(HttpsPick* p);
bool https_pick_elsewhere(const HttpsPick* p, Str host, char* out);
void conn_dns_ready(Conn* c, const OsAddr* a, size_t n, const char* err);

typedef struct CacheEnt {
    int refs, slot;
    struct CacheEnt* next;
    int status;
    Str reason;
    Headers h, vary;
    Str body;
    f64 t_req, t_resp;
    bool revalidating;
} CacheEnt;

typedef struct CacheReq {
    Str key;
    const Headers* h;
} CacheReq;

HttpCache* cache_new(const char* profile_dir, size_t bytes, Workers* w);
void cache_free(HttpCache* c);
void cache_clear(HttpCache* c);
void cache_drop_site(HttpCache* c, Str site);
bool key_of_site(Str key, Str site);
CacheEnt* cache_find(HttpCache* c, const CacheReq* r);
void cache_release(CacheEnt* e);
void cache_store(HttpCache* c, const CacheReq* r, int status, Str reason, const Headers* h,
                 Str body, f64 t_req, f64 t_resp);
CacheEnt* cache_update(HttpCache* c, const CacheReq* r, CacheEnt* e, const Headers* h304, f64 t_req,
                       f64 t_resp);
void cache_invalidate(HttpCache* c, Str key);
bool cache_storable(int status, const Headers* req, const Headers* resp);

typedef enum { FRESH, STALE_OK, STALE } Freshness;

Freshness cache_freshness(const CacheEnt* e, const Headers* req, f64 now);
size_t cache_max_entry(const HttpCache* c);
void http_date_put(f64 ms, Buf* out);
bool cc_has(const Headers* h, const char* directive);
int range_parse(Str v, size_t n, size_t* from, size_t* to);

bool write_atomic(const char* path, Str data);
void ser_u32(Buf* b, u32 v);
void ser_f64(Buf* b, f64 v);
void ser_str(Buf* b, Str s);

typedef struct Reader {
    Str s;
    bool bad;
} Reader;

u32 rd_u32(Reader* r);
f64 rd_f64(Reader* r);
Str rd_str(Reader* r);

Hsts* hsts_new(const char* profile_dir);
void hsts_free(Hsts* h);
bool hsts_check(Hsts* h, Str host);
void hsts_note(Hsts* h, Str host, Str header);
void hsts_forget(Hsts* h, Str site);

typedef struct Origin {
    bool present, opaque;
    Str part;
    Url url;
} Origin;

void origin_parse(Str s, Origin* o);
void origin_free(Origin* o);
bool origin_same(const Origin* o, const Url* u);
bool near_own(const Origin* from, const Url* to);
bool origin_same_site(const Origin* o, const Url* u);
bool port_blocked(const Url* u);
bool url_trustworthy(const Url* u);
bool url_is_http(const Url* u);
bool method_forbidden(Str m);
Str method_normalize(Str m);
bool method_safelisted(Str m);
bool request_header_stripped(Str name);
bool cors_header_safelisted(Str name, Str value);
void cors_unsafe_names(const Headers* h, Headers* out);
bool cors_check(const Headers* resp, Str origin, bool include_cred, const char** why);

typedef struct Preflight {
    Headers methods, names;
    f64 expires;
} Preflight;

bool preflight_parse(const Headers* resp, Str method, bool force, Preflight* out);
bool preflight_allows(const Preflight* p, Str method, const Headers* unsafe, bool cred, bool force,
                      const char** why);
void preflight_free(Preflight* p);
bool header_exposed(const Headers* resp, Str name, bool cred);
bool corp_blocked(const Headers* resp, const Origin* o, const Url* u, bool agreed);
bool nosniff_blocked(const Headers* resp, Str dest);

typedef enum { ORB_ALLOW, ORB_BLOCK, ORB_SNIFF } OrbVerdict;

OrbVerdict orb_headers(const Headers* resp, int status);
bool orb_sniff_blocks(Str bytes);
Str referrer_policy_parse(const Headers* resp);
bool sri_check(Str metadata, Str body);
bool sri_has_metadata(Str metadata);
bool body_decode(const Headers* h, Str in, Buf* out, bool* decoded);
bool body_encoded(const Headers* h);
void sha256_hex(Str s, size_t bytes, char* out);
bool mixed_blocked(const Origin* o, const Origin* top, const Url* u);

typedef struct Verdict Verdict;
void fetch_begin(Net* n, Fetch* f);
void fetch_cancel(Fetch* f);
void fetches_proxy_changed(Net* n);
void fetches_forget(Net* n, Str site);
void fetch_resume(Fetch* f);
void fetch_timers(Net* n, f64 now, f64* wake);
Fetch* fetch_new(Net* n, const NetFetch* in, NetRequest* r, Verdict* v);
void fetch_connect_only(Fetch* f);
void fetch_free(Fetch* f);
void preflight_cache_clear(Net* n);
void basic_auth(const Url* u, Buf* out);

typedef struct Exceptions Exceptions;
Exceptions* exceptions_new(const char* profile);
void exceptions_forget_grants(Exceptions* x);
void exceptions_free(Exceptions* x);
bool third_party(const Origin* top, const Url* u);
bool third_party_refused(Net* n, const Origin* top, const Origin* from, const Url* u, bool barred);

struct NetRequest {
    Net* net;
    u64 id;
    atomic_int refs;
    atomic_size_t queued;
    atomic_bool paused;
    NetCallbacks cb;
    bool cancelled, finished;
    bool blocking, aside;
    bool handed;
    bool save;
    size_t window;
    NetRequest *prev, *next;
    NetResponse* resp;
    f64 t_start;
    struct TapNote* note;
    NetSource* source;
    Fetch* f;
};

typedef enum {
    EV_HEADERS,
    EV_DATA,
    EV_SENT,
    EV_DONE,
    EV_ASK,
    EV_NEAR,
    EV_WS_OPEN,
    EV_WS_MSG,
    EV_WS_ERROR,
    EV_WS_CLOSED
} EvType;

typedef struct Event {
    struct Event* next;
    EvType type;
    NetRequest* r;
    WsConn* w;
    NetResponse* resp;
    Buf data;
    char* text;
    int code;
    bool flag;
    f64 t;
    u64 a, b;
} Event;

void post_event(Net* n, Event* e);
void post_data(NetRequest* r, Str chunk);
void req_unref(NetRequest* r);
NetRequest* request_new(Net* n, const NetCallbacks* cb, int refs);
void request_send(NetRequest* r, const NetFetch* f);
void outside_left(NetRequest* r);
void outside_eased(NetRequest* r, ptrdiff_t n);
void response_free(NetResponse* r);
void near_asked(Net* n, const Event* e, bool may);

typedef enum {
    CMD_FETCH,
    CMD_CANCEL,
    CMD_RESUME,
    CMD_CLEAR_CACHE,
    CMD_FORGET,
    CMD_WS_OPEN,
    CMD_WS_SEND,
    CMD_WS_CLOSE,
    CMD_WS_FREE,
    CMD_WS_RESUME,
    CMD_VERDICT,
    CMD_NEAR,
    CMD_QUIT,
    CMD_DNS,
    CMD_PROXY,
    CMD_PROXY_LOGIN,
    CMD_OWN_CERTS,
    CMD_FORGET_SITE,
    CMD_DNS_PAST
} CmdType;

struct Verdict {
    bool cancel, granted, ask;
    bool sent;
    bool local, found;
    bool hold;
    int fill;
    Buf to, body, reason;
    Headers h;
    HeaderEdits send, answer;
    Buf method, post;
    bool posts;
    bool again;
};

void header_edits_apply(Headers* h, const HeaderEdits* e);
void verdict_free(Verdict* v);
Verdict* tap_local(Net* n, const Url* u, const NetFetch* f);
Verdict* tap_start(NetRequest* r, const NetFetch* f);
void tap_note_free(struct TapNote* g);
void tap_asked(Event* e);
void tap_tell(NetRequest* r, const char* error, bool over);
void tap_data(NetRequest* r, Str chunk);
void tap_hurry(NetRequest* r);
bool tap_sieves(const NetRequest* r);
void tap_sieve(NetRequest* r, Str in, bool end, Buf* out);
void fetch_verdict(Fetch* f, Verdict* v);
bool fetch_near(Net* n, u64 id, u8 bit);

typedef struct Cmd {
    struct Cmd* next;
    CmdType type;
    NetRequest* r;
    Fetch* f;
    WsConn* w;
    Buf data;
    int code;
    bool flag;
    u64 id;
    Verdict* verdict;
} Cmd;

void post_cmd(Net* n, Cmd c);
void away_cmd(Net* n, Cmd c);
void away_fetch(Net* n, NetRequest* r, const NetFetch* f);
void net_wake(Net* n);

struct Wire* netwire_make(const NetProcess* how);
void netwire_open(Net* n);
void netwire_free(Net* n);
void netwire_turn(Net* n, f64 now, f64* wake);
void netwire_event(Net* n);
void netwire_start(Net* n, Xfer* x, bool connect_only);
void netwire_cancel(Xfer* x);
void netwire_pause(Xfer* x, bool on);
void netwire_decode(Net* n, Xfer* x, Str coding, Str body);
void netwire_dns(Net* n, Str url);
void netwire_own_certs(Net* n);
void netwire_proxy_changed(Net* n);
bool netwire_dns_waits(Net* n);
void netwire_proxy_login(Net* n, const Proxy* p);
void netwire_token(Net* n, u64 id, Str token);
void serve_token_ask(Net* n, u64 id, Str host);
void netwire_forget(Net* n, Str site);
void netwire_socket_take(Xfer* x, bool deflate, bool no_context);
void netwire_socket_send(Xfer* x, Buf data, bool binary);
void netwire_socket_close(Xfer* x, int code, Str reason, bool orphan);
void serve_turn(Net* n, f64 now, f64* wake);
void serve_event(Net* n);
void serve_dns_gone(Net* n, const Proxy* p);
void serve_way_ask(Net* n, u64 id, const Proxy* gone, Str host, int port);
void issuer_way(Net* n, u64 id, const Proxy* way);
bool issuer_named(const Str* chain, size_t n, const char* host, Buf* url);
Str serve_roots(const Net* n);

void ws_cmd(Net* n, Cmd* c);
void ws_dispatch(Event* e);
void ws_unref(WsConn* w);
void ws_near(Net* n, u64 id, u8 bit);
void ws_away(Net* n, const Cmd* c);
void ws_input(Conn* c);
void ws_conn_lost(Conn* c, const char* err);
void ws_flushed(Conn* c);
bool ws_paused(const WsConn* w);
void ws_timers(Net* n, f64 now, f64* wake);
void ws_proxy_changed(Net* n);
void ws_detach_all(Net* n);
void ws_net_free(Net* n);

struct Net {
    const NetElsewhere* away;
    u64 away_ids;
    char *profile_dir, *user_agent;
    bool insecure, gpc;
    bool own_certs;
    u32 serial;
    size_t cache_bytes;
    struct Wire* wire;
    struct Server* server;
    CookieJar* jar;
    NetGuard guard;
    Exceptions* exceptions;
    size_t active;
    NetRequest* live;
    WsConn* ws_live;
    bool (*blob_fn)(void* ud, Str url, Buf* body, Buf* type);
    void* blob_ud;
    void (*tap_fn)(void* ud, NetTap* q);
    void* tap_ud;
    u64 tap_seq;
    struct Pace* pace;
    void (*near_fn)(void* ud, const NetNear* q);
    void* near_ud;
    NetFiles files_fn;
    void* files_ud;
    Map mem_store;
    Buf proxy_asks;
    Buf proxy_past;
    Buf dns_past;
    Map certs;
    pthread_mutex_t mu;
    pthread_cond_t ev_cond;
    Cmd *cmd_head, *cmd_tail;
    Event *ev_head, *ev_tail;
    OsBell bell;
    OsLoop* loop;
    pthread_t thread;
    Workers* workers;
    bool quit;
    Conn* conns;
    int nconns;
    Map groups;
    Map dns;
    Map kinds;
    int h3_silent;
    bool doh_on;
    _Atomic bool names_hidden;
    struct DohServer* doh;
    struct DohAsk* doh_asks;
    struct Issuer* issuing;
    const Proxy* doh_proxy;
    NetGate* gate;
    Proxy* proxies;
    const Proxy* own_proxy;
    Xfer* waiting;
    u32 proxy_round;
    u8 proxy_use;
    bool proxied;
    Job *rr_head, *rr_tail;
    int rr_busy;
    Map sessions;
    SSL_CTX* ctx[OFFER_KINDS];
    const char* ca_error;
    HttpCache* cache;
    Hsts* hsts;
    Map preflight;
    Map auth;
    Fetch* fetches;
    int trials;
    Map plain_hosts;
    WsConn* ws_net;
    u64 seq;
    u64 login_ids;
    bool pump;
    char* rbuf;
};

enum { RBUF = 64 * 1024 };

void net_event_run(Event* e);
void net_event_free(Event* e);
u32 tap_from(const NetRequest* r);
bool pace_holds(Net* n, Event* e);
void pace_hurry(Net* n, const NetRequest* r);
void pace_free(Net* n);
void pace_save(NetRequest* r);

Net* net_blank(const NetConfig* cfg);
void net_turn(Net* n);
#endif
