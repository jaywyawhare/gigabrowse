#ifndef NET_H
#define NET_H
#include "base.h"

typedef struct Url {
    Str href, scheme, username, password, host, path, query, fragment;
    i32 port;
    bool has_host, has_query, has_fragment, opaque_path;
} Url;

bool url_parse(Str in, const Url* base, Url* out);
bool url_parse_enc(Str in, const Url* base, const char* query_encoding, Url* out);
void url_free(Url* u);
void url_copy(const Url* u, Url* out);
bool url_is_special(const Url* u);
void url_origin(const Url* u, Buf* out);
bool url_same_origin(const Url* a, const Url* b);
bool url_same_site(const Url* a, const Url* b);
bool host_is_local(Str host);
bool host_is_inside(Str host);

enum { NEAR_NETWORK = 1, NEAR_COMPUTER = 2, NEAR_ALL = 3 };

u8 host_near(Str host);
u8 near_beyond(u8 near);
struct Net;
u8 net_host_near(const struct Net* n, Str host);
bool url_strip(Url* u);
bool url_unwrap(Url* u);
bool url_is_short(const Url* u);
bool url_near(const Url* a, const Url* b);
Str referrer_policy_cut(Str policy, const Url* from, const Url* to);
void idna_to_unicode(Str domain, Buf* out);
void url_site(const Url* u, Buf* out);
Str psl_registrable_domain(Str host);

typedef enum {
    URL_HREF,
    URL_PROTOCOL,
    URL_USERNAME,
    URL_PASSWORD,
    URL_HOST,
    URL_HOSTNAME,
    URL_PORT,
    URL_PATHNAME,
    URL_SEARCH,
    URL_HASH
} UrlPart;

bool url_set(Url* u, UrlPart part, Str v);
void url_part_text(const Url* u, UrlPart part, Buf* out);
void url_percent_decode(Str s, Buf* out);
void url_percent_encode(Str s, const char* set, Buf* out);
void url_form_parse(Str s, void (*cb)(void*, Str k, Str v), void* ud);
void url_form_append(Buf* out, Str k, Str v);
Str url_resolve(Arena* a, Str base, Str rel);

typedef struct Header {
    Str name, value;
} Header;

typedef struct Headers {
    Header* p;
    size_t n, cap;
} Headers;

Str headers_get(const Headers* h, Str name);
void headers_get_all(const Headers* h, Str name, Buf* out);
void headers_add(Headers* h, Str name, Str value);
void headers_set(Headers* h, Str name, Str value);
void headers_del(Headers* h, Str name);
void headers_free(Headers* h);

typedef struct MimeType {
    Str type, subtype, essence;
    Headers params;
} MimeType;

bool mime_parse(Str in, MimeType* out);
bool mime_extract(Str joined, MimeType* out);
void mime_free(MimeType* m);
void mime_serialize(const MimeType* m, Buf* out);
Str mime_param(const MimeType* m, Str name);
bool mime_is_html(Str essence);
bool mime_is_xml(Str essence);
bool mime_is_json(Str essence);
bool mime_is_javascript(Str essence);
bool headers_extract_mime(const Headers* h, MimeType* out);
void headers_split(const Headers* h, Str name, void (*cb)(void* ud, Str v), void* ud);
void header_value_split(Str joined, void (*cb)(void* ud, Str v), void* ud);
bool headers_nosniff(const Headers* h);
void referrer_compute(Str source, Str policy, const Url* target, Buf* out);
Str referrer_policy_parse(const Headers* resp);
bool header_name_ok(Str name);
bool header_value_ok(Str value);
Str http_trim(Str s);
f64 http_date(Str s);

bool method_forbidden(Str m);
bool header_forbidden(Str name, Str value);
Str method_normalize(Str m);
bool method_safelisted(Str m);
bool cors_header_safelisted(Str name, Str value);

#define NET_UA_VERSION "159"
#define NET_UA_BRANDS                                                                              \
    "\"Google Chrome\";v=\"" NET_UA_VERSION "\", \"Not/A)Brand\";v=\"8\", "                        \
    "\"Chromium\";v=\"" NET_UA_VERSION "\""

struct NetElsewhere;

typedef struct NetConfig {
    const char* profile_dir;
    const char* user_agent;
    bool insecure_test_mode;
    size_t cache_bytes;
    bool gpc;
    bool apart;
    const struct NetElsewhere* elsewhere;
} NetConfig;
typedef struct Net Net;
Net* net_new(const NetConfig* cfg);

typedef struct NetCert {
    char issuer[96];
    f64 until;
} NetCert;

void net_own_certs(Net* n, bool on);
bool net_certificate(Net* n, Str host, NetCert* out);
struct ssl_ctx_st* net_tls_context(Net* n);
bool net_trusts(const Str* chain, size_t n, const char* host);
void net_trust_elsewhere(bool (*trusts)(const Str* chain, size_t n, const char* host));
struct ssl_st* net_tls_session(struct ssl_ctx_st* ctx, Str host);
bool net_port_blocked(int port);
void net_free(Net* n);
void net_nudge(Net* n);
int net_fd(Net* n);
bool net_poll(Net* n);
size_t net_active(Net* n);

typedef enum { CRED_OMIT, CRED_SAME_ORIGIN, CRED_INCLUDE } CredMode;

typedef enum { MODE_NAVIGATE, MODE_NO_CORS, MODE_CORS, MODE_SAME_ORIGIN } ReqMode;

typedef enum { REDIR_FOLLOW, REDIR_ERROR, REDIR_MANUAL, REDIR_WEB } RedirMode;

typedef enum {
    CACHE_DEFAULT,
    CACHE_NO_STORE,
    CACHE_RELOAD,
    CACHE_NO_CACHE,
    CACHE_FORCE,
    CACHE_ONLY
} CacheMode;

typedef enum {
    RESP_BASIC,
    RESP_CORS,
    RESP_OPAQUE,
    RESP_OPAQUE_REDIRECT,
    RESP_ERROR,
    RESP_DEFAULT
} RespType;

typedef struct NetResponse {
    int status;
    Str status_text;
    Url url;
    Headers headers;
    RespType type;
    bool redirected, from_cache;
    f64 t_start, t_headers, t_end;
    int raw_status;
    Headers raw_headers;
    Headers raw_sent;
    Url raw_url;
    Str raw_via;
    bool raw_redirected;
    bool raw_crossed;
    bool raw_mixed;
    bool raw_served;
    u8 raw_near;
    const char* protocol;
    char* raw_proxy;
} NetResponse;
typedef struct NetRequest NetRequest;

typedef struct NetCallbacks {
    void* ud;
    void (*headers)(void* ud, const NetResponse* r);
    void (*data)(void* ud, Str chunk);
    void (*done)(void* ud, const char* error);
    void (*sent)(void* ud, u64 sent, u64 total);
} NetCallbacks;

typedef enum { EMBED_ALL, EMBED_AGREED, EMBED_UNSIGNED } EmbedMode;

bool net_embed_refused(const Headers* resp, Str origin, Str url);

typedef struct NetFetch {
    Str method, url;
    const Headers* headers;
    Str body;
    Str origin;
    Str referrer, referrer_policy, integrity;
    Str top_origin;
    ReqMode mode;
    CredMode cred;
    RedirMode redirect;
    CacheMode cache;
    Str dest;
    int priority;
    bool force_preflight;
    bool keepalive;
    bool by_user;
    bool discreet;
    bool withheld;
    u32 from;
    bool save;
    bool same_site;
    u8 outside;
    u8 near_ask;
    bool near_mixed;
    u32 near_from;
    bool opaque_body;
    u8 embed;
    bool apart;
    bool aside;
    bool barred;
} NetFetch;

NetRequest* net_fetch(Net* n, const NetFetch* f, const NetCallbacks* cb);
void net_hand_over(NetRequest* r, const NetCallbacks* cb, Str got);
void net_preconnect(Net* n, const NetFetch* f);
void net_cancel(NetRequest* r);
void net_set_save_rate(i64 bytes_per_second);
void net_unread(NetRequest* r, ptrdiff_t n);
void net_detach(NetRequest* r);

typedef struct NetSource {
    void* ud;
    void (*left)(void* ud);
    void (*eased)(void* ud, ptrdiff_t n);
} NetSource;

NetRequest* net_outside(Net* n, const NetCallbacks* cb, const NetSource* s);
bool net_outside_head(NetRequest* r, Str dest, NetResponse* h);
void net_outside_data(NetRequest* r, Str chunk);
void net_outside_end(NetRequest* r, const char* error);
void net_outside_send(NetRequest* r, const NetFetch* f);
bool net_outside_waits(const NetRequest* r);
NetResponse* net_response_copy(const NetResponse* r);
void net_response_free(NetResponse* r);
NetFetch net_fetch_copy(Arena* a, const NetFetch* f, Headers* h);
bool net_wait(Net* n, NetRequest* r, f64 timeout_ms);
Str net_accept(ReqMode mode, Str dest);
Str net_user_agent(Net* n);
const char* net_default_user_agent(void);
bool net_gpc(const Net* n);

typedef enum { TAP_SEND, TAP_REDIRECT, TAP_ANSWER, TAP_STARTED, TAP_DATA, TAP_DONE } TapStage;

typedef enum { HEADER_SET, HEADER_APPEND, HEADER_REMOVE } HeaderOp;

typedef struct HeaderEdit {
    HeaderOp op;
    Str name, value;
} HeaderEdit;

typedef VEC(HeaderEdit) HeaderEdits;

typedef struct NetSieve {
    void* ud;
    void (*put)(void* ud, Str in, bool end, Buf* out);
    void (*free)(void* ud);
} NetSieve;

typedef struct NetTap {
    TapStage stage;
    u64 id;
    u32 from;
    int hops;
    ReqMode mode;
    const Url* url;
    Str next, method, dest, origin, top, body;
    const Headers* headers;
    Str referrer;
    const Headers* sent;
    const char* protocol;
    int status;
    Str status_text;
    bool cached;
    const char* error;
    const char* proxy;
    bool cancel, granted;
    bool ask_answer, ask_done;
    bool ask_body;
    bool hold;
    bool again;
    Str chunk;
    Buf to;
    Str other;
    bool posts;
    HeaderEdits send, answer;
    NetSieve sieve;
} NetTap;

bool utf8_valid(Str s);
void net_set_tap(Net* n, void (*fn)(void* ud, NetTap* q), void* ud);

bool base64_decode_forgiving(Str in, Buf* out);

typedef struct NetPace {
    u32 from;
    f64 delay, down, up;
} NetPace;

void net_set_pace(Net* n, const NetPace* p);
f64 net_pace_turn(Net* n);
bool cookies_tool_set(Net* n, const Url* u, Str top, Str line);

typedef struct NetFill {
    int status;
    Str reason;
    const Headers* headers;
    Str body;
} NetFill;

bool net_tap_go(Net* n, u64 id, NetTap* q, const NetFill* fill);
void header_edit(HeaderEdits* e, HeaderOp op, Str name, Str value);
typedef bool (*NetFiles)(void* ud, const Url* u, Str origin, Str top, Buf* body, Headers* h);
void net_set_files(Net* n, NetFiles fn, void* ud);
bool url_is_extension(const Url* u);
const char* net_type_of(Str path);
typedef bool (*NetGuard)(Str url, bool top, Buf* why);
void net_set_guard(Net* n, NetGuard guard);

typedef struct NetNear {
    u64 id;
    u32 from;
    u8 what;
    Str url;
} NetNear;

void net_set_near(Net* n, void (*fn)(void* ud, const NetNear* q), void* ud);
void net_near_answer(Net* n, u64 id, u8 bit);
bool net_warns(Net* n, Str url, bool top);
bool utf8_valid(Str s);
bool net_is_elsewhere(const Net* n);
bool net_blob(Net* n, Str url, Buf* body, Buf* type);
void net_set_blob_resolver(Net* n, bool (*fn)(void* ud, Str url, Buf* body, Buf* type), void* ud);
bool net_digest_matches(Str integrity, Str bytes);
Str net_mime_sniff(Str content_type, Str bytes, bool nosniff, const char* context);

void cookies_get(Net* n, const Url* u, bool http_only_too, Buf* out);
void cookies_set(Net* n, const Url* u, Str cookie_line, bool from_http);
void cookies_frame_get(Net* n, const Url* u, Str top, bool cross_site, bool barred, Buf* out);
void cookies_frame_set(Net* n, const Url* u, Str top, bool cross_site, bool barred,
                       Str cookie_line);
void net_clear_data(Net* n, bool cookies, bool cache);

typedef struct CookieInfo {
    Str name, value, domain, path;
    Str partition;
    f64 expires;
    bool persistent, host_only, secure, http_only;
    u8 same_site;
    u8 way;
} CookieInfo;

void cookies_each(Net* n, void (*fn)(void* ud, const CookieInfo* c), void* ud);

typedef enum { BRING_TAKEN, BRING_NEWER, BRING_FULL, BRING_BAD } BringFate;

typedef struct CookieBring {
    CookieInfo c;
    f64 created, set, used;
    u8 fate;
} CookieBring;

void net_bring_cookies(Net* n, CookieBring* v, size_t count);
bool net_unbring_cookies(Net* n);

void net_set_protection(Net* n, Str url, bool on);
void net_set_protection_all(Net* n, bool on);
bool net_protection(Net* n, Str url);

typedef struct NetDns {
    const char *name, *url, *about;
} NetDns;

const NetDns* net_dns_known(size_t i);
bool net_dns_url_ok(Str url);
bool net_dns_hides(Net* n, Str host);
void net_set_dns(Net* n, Str url);
void net_set_dns_past(Net* n, Str list);

void net_set_proxy(Net* n, Str how);
bool net_set_proxy_past(Net* n, Str list);
void net_proxy_start(Str how, Str login);
bool net_proxy_ok(Str how);
void net_proxy_login(Net* n, Str address, Str user, Str password);
bool net_proxy_asks(Net* n, Buf* address);
struct OsProxy;
void net_system_proxy(bool tls, const char* host, struct OsProxy* out);

typedef struct NetLoginUse {
    Str method, uri, user, password;
    u32 nc;
} NetLoginUse;

bool net_login_offered(const Headers* h, Buf* realm, bool* stale);
bool net_login_value(const Headers* h, const NetLoginUse* a, Buf* out);
void net_system_pretend(Str what);
typedef bool (*NetTokenFn)(const char* host, Buf* out);
void net_gss_pretend(NetTokenFn fn);

enum { NET_SCRIPT_MOST = 900 << 10 };
typedef struct NetScripts NetScripts;

struct NetScripts {
    void* (*start)(Str script);
    int (*ask)(void* s, Str url, Str host, void (*look)(void* ud, Str host, bool all, Buf* out),
               void* ud, Buf* out);
    void (*end)(void* s);
};

void net_use_scripts(const NetScripts* s);
bool net_scripts_work(void);
#define NET_PROXY_ASKS "proxy: it wants a name and a password"
#define NET_PROXY_UNKNOWN "proxy: the one of the system is not known"

typedef struct NetGate NetGate;
NetGate* net_gate(Net* n);
NetGate* net_gate_share(NetGate* g);
bool net_gate_shut(const NetGate* g);
void net_gate_drop(NetGate* g);

typedef enum { ACCESS_ASK, ACCESS_GRANTED, ACCESS_REFUSED } StorageAccess;

StorageAccess net_storage_access(Net* n, Str top, const Url* embedded);
void net_set_storage_access(Net* n, Str top, const Url* embedded, bool allow);
#define NET_BARE "null 0 "

bool cookies_frame_refused(Net* n, const Url* u, Str top, bool barred);
bool net_keep_site(Net* n, const Url* u);
bool net_site_kept(Net* n, Str storage_key);
void net_set_resume(Net* n, bool on);
void net_resume_site(Net* n, Str url);
void net_keep_host(Str storage_key, Buf* out);
void net_clear_storage(Net* n);
bool net_key_of_site(Str key, Str site);
u32 net_serial(const Net* n);
u32 net_key_serial(Str* key);
size_t net_site_cookies(Net* n, Str site, bool drop, u64* bytes);
u64 net_site_storage(Net* n, Str site, bool drop);
u64 net_site_files(Str profile, Str site, bool drop);
void net_forget_site(Net* n, Str site);

typedef struct WsConn WsConn;

typedef struct WsCallbacks {
    void* ud;
    void (*open)(void* ud, Str protocol, Str extensions);
    void (*message)(void* ud, Str data, bool binary);
    void (*closed)(void* ud, int code, Str reason, bool clean);
    void (*error)(void* ud);
} WsCallbacks;

WsConn* ws_connect(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                   const WsCallbacks* cb);
WsConn* ws_connect_below(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                         Str top_origin, const WsCallbacks* cb);

typedef struct WsReach {
    u8 outside, near_ask;
    bool near_mixed;
    u32 near_from;
    bool barred;
} WsReach;

WsConn* ws_connect_within(Net* n, Str url, const Str* protocols, int nprotocols, Str origin,
                          Str top_origin, const WsReach* reach, const WsCallbacks* cb);
WsConn* wt_connect_within(Net* n, Str url, const Str* options, int noptions, Str origin,
                          Str top_origin, const WsReach* reach, const WsCallbacks* cb);
void ws_send(WsConn* w, Str data, bool binary);
void ws_close(WsConn* w, int code, Str reason);
size_t ws_buffered(WsConn* w);
void ws_free(WsConn* w);
Str net_profile_dir(const Net* n);
bool store_load(Net* n, Str origin, Map* out);
void store_save(Net* n, Str origin, const Map* m);
Str* store_value(Str s);

typedef enum {
    WT_OPEN,
    WT_OPENED,
    WT_INCOMING,
    WT_DATA,
    WT_FIN,
    WT_RESET,
    WT_STOP,
    WT_READ,
    WT_WRITTEN,
    WT_DATAGRAM,
    WT_CLOSE,
    WT_READY,
    WT_DRAIN,
    WT_STATS,
    WT_ORDER,
    WT_KINDS
} WtKind;

#define WT_NO_CODE ((u64)1 << 32)

typedef enum {
    WT_BYTES_SENT,
    WT_PACKETS_SENT,
    WT_BYTES_ACKED,
    WT_BYTES_LOST,
    WT_PACKETS_LOST,
    WT_BYTES_GOT,
    WT_PACKETS_GOT,
    WT_RTT_US,
    WT_RTT_VARIES_US,
    WT_RTT_LEAST_US,
    WT_DATAGRAMS_LOST,
    WT_DATAGRAMS_EXPIRED,
    WT_COUNTS
} WtCount;

typedef struct WtMsg {
    WtKind kind;
    u64 id, n;
    Str data;
} WtMsg;

void wt_put(Buf* out, WtKind kind, u64 id, u64 n, Str data);
bool wt_get(Str in, WtMsg* m);
bool wt_counts(Str data, u64 out[WT_COUNTS]);

typedef enum { NET_SOCKET_OPEN, NET_SOCKET_SEND, NET_SOCKET_CLOSE, NET_SOCKET_FREE } NetSocketDo;

typedef struct NetSocket {
    u64 id;
    NetSocketDo what;
    Str url, origin, top, protocols;
    Str data;
    int code;
    bool binary, transport, barred;
} NetSocket;

typedef enum {
    NET_SOCKET_OPENED,
    NET_SOCKET_MESSAGE,
    NET_SOCKET_ERROR,
    NET_SOCKET_CLOSED,
    NET_SOCKET_SENT,
    NET_SOCKET_NEWS
} NetSocketWhat;

typedef struct NetSocketNews {
    u64 id, n;
    NetSocketWhat what;
    Str data, extensions;
    int code;
    bool flag;
} NetSocketNews;

typedef struct NetElsewhere {
    void* ud;
    void (*fetch)(void* ud, u64 id, const NetFetch* f);
    void (*cancel)(void* ud, u64 id);
    void (*read)(void* ud, u64 id, i64 n);
    bool (*pump)(void* ud, int timeout_ms);
    void (*cookies_get)(void* ud, const Url* u, Str top, bool cross_site, bool barred, Buf* out);
    void (*cookies_set)(void* ud, const Url* u, Str top, bool cross_site, bool barred, Str line);
    void (*store_load)(void* ud, Str key, Buf* out);
    void (*store_save)(void* ud, Str key, Str bytes);
    void (*socket)(void* ud, const NetSocket* s);
} NetElsewhere;

struct IpcChannel;
struct IpcProtocol;

typedef struct NetProcess {
    void* (*start)(void);
    int (*ready)(void* p);
    struct IpcChannel* (*channel)(void* p);
    i64 (*number)(void* p);
    void (*end)(void* p);
    u64 (*settings)(void);
    bool finds_less;
} NetProcess;

void net_use_process(const NetProcess* p);
i64 net_restarts(const Net* n);
i64 net_ways_refused(const Net* n);
i64 net_process_number(const Net* n);
extern const struct IpcProtocol netwire_protocol;
void net_serve(struct IpcChannel* c);

void net_feed_headers(Net* n, u64 id, NetResponse* r);
void net_feed_data(Net* n, u64 id, Str chunk);
void net_feed_sent(Net* n, u64 id, u64 sent, u64 total);
void net_feed_done(Net* n, u64 id, Str error);
void net_feed_socket(Net* n, const NetSocketNews* e);
void store_bytes(Net* n, Str origin, Buf* out);
void store_put(Net* n, Str origin, Str bytes);
void net_response_put(const NetResponse* r, bool full, Buf* out);
bool net_response_get(Str bytes, NetResponse* out);
void net_response_clear(NetResponse* r);
#endif
