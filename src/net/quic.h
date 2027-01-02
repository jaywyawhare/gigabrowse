#ifndef NET_QUIC_H
#define NET_QUIC_H
#include "http.h"
#include <openssl/evp.h>

enum { QUIC_V1 = 1, QUIC_CID_MAX = 20, QUIC_TAG = 16, QUIC_SECRET_MAX = 64 };

#define VARINT_MAX (((u64)1 << 62) - 1)

bool wire_take(Str* s, u64 n, Str* out);
bool wire_varint(Str* s, u64* v);
size_t varint_len(u64 v);
void put_varint(Buf* out, u64 v);

typedef struct QuicKeys {
    EVP_CIPHER_CTX *aead, *mask;
    const EVP_MD* md;
    bool chacha, seals;
    size_t key_n, secret_n;
    u8 iv[12], secret[QUIC_SECRET_MAX];
} QuicKeys;

bool quic_keys_initial(QuicKeys* k, Str dcid, bool server, bool seals);
bool quic_keys_set(QuicKeys* k, u32 cipher, Str secret, bool seals);
bool quic_keys_next(const QuicKeys* k, QuicKeys* next);
void quic_keys_free(QuicKeys* k);
bool quic_seal(const QuicKeys* k, u64 pn, Str ad, u8* p, size_t n);
bool quic_open(const QuicKeys* k, u64 pn, Str ad, u8* p, size_t n);
bool quic_mask(const QuicKeys* k, const u8* sample, u8 mask[5]);
bool quic_retry_ok(Str dcid, Str packet);
u64 quic_full_number(u64 cut, int bytes, u64 next);

typedef enum { QP_INITIAL, QP_EARLY, QP_HANDSHAKE, QP_RETRY, QP_SHORT, QP_VERSIONS } QuicType;

typedef struct QuicHead {
    QuicType type;
    u32 version;
    Str dcid, scid, token;
    size_t at;
    size_t end;
} QuicHead;

bool quic_head(Str datagram, size_t short_cid, QuicHead* h);
bool quic_uncover(const QuicKeys* k, u8* packet, const QuicHead* h, u64 next, u64* pn,
                  size_t* body);
bool quic_unprotect(const QuicKeys* k, u8* packet, const QuicHead* h, u64 next, u64* pn,
                    Str* frames);

typedef struct QRange {
    u64 lo, hi;
} QRange;

typedef VEC(QRange) QRanges;

void ranges_add(QRanges* r, u64 lo, u64 hi);
void ranges_cut(QRanges* r, u64 lo, u64 hi);
bool ranges_has(const QRanges* r, u64 v);

typedef struct QOut {
    Buf b;
    u64 base, next;
    QRanges lost, acked;
    bool fin, fin_sent, fin_acked;
} QOut;

bool qout_pending(const QOut* o, u64 limit);
bool qout_take(QOut* o, size_t max, u64 limit, u64* off, Str* data, bool* fin);
void qout_lost(QOut* o, u64 off, u64 n, bool fin);
void qout_acked(QOut* o, u64 off, u64 n, bool fin);
void qout_free(QOut* o);

typedef struct QSeg {
    u64 off;
    Str data;
} QSeg;

typedef struct QIn {
    VEC(QSeg) segs;
    u64 off, high;
} QIn;

enum { QIN_MAX_SEGS = 8192 };

bool qin_put(QIn* in, u64 off, Str data);
bool qin_next(QIn* in, Str* data);
void qin_free(QIn* in);

typedef struct QuicStream {
    u64 id;
    void* ud;
    QOut out;
    QIn in;
    u64 tx_max, rx_max, rx_final;
    int urgency;
    u32 group;
    i64 order;
    bool rx_done;
    bool paused, tell_max;
    bool reset, tell_reset, stop, tell_stop;
    bool tell_blocked;
    bool wt;
    u64 code, stop_code, held;
} QuicStream;

enum { QUIC_MTU = 1250, QUIC_STREAM_WIN = 6 << 20, QUIC_CONN_WIN = 15 << 20 };

void quic_connect(Conn* c);
void quic_event(Conn* c, int fd);
void quic_run(Conn* c);
void quic_timers(Conn* c, f64 now, f64* wake);
void quic_abort(Conn* c, u64 code, bool app, const char* why);
void quic_free(Quic* q, bool say_goodbye);
QuicStream* quic_stream_new(Conn* c, bool uni);
bool quic_can_open(const Conn* c);
void quic_abandon(Conn* c, QuicStream* s, u64 code);
void quic_reset(Conn* c, QuicStream* s, u64 code);
void quic_stop(Conn* c, QuicStream* s, u64 code);
void quic_hold(Conn* c, QuicStream* s, u64 n);
void quic_consumed(Conn* c, QuicStream* s, u64 n);
void quic_datagram(Conn* c, Str data);
size_t quic_datagram_room(const Conn* c);
void quic_pause(Conn* c, QuicStream* s, bool pause);
bool quic_heard(const Conn* c);
bool quic_early(const Conn* c);
void quic_early_limits(const Conn* c, QuicLimits* out);

typedef enum { QS_INITIAL, QS_HANDSHAKE, QS_APP, QS_COUNT } QuicSpaceId;

typedef enum {
    SF_CRYPTO,
    SF_STREAM,
    SF_MAX_DATA,
    SF_MAX_STREAM_DATA,
    SF_RESET,
    SF_STOP,
    SF_RETIRE,
    SF_BLOCKED,
    SF_MAX_STREAMS,
    SF_DATAGRAM
} SentKind;

typedef struct SentFrame {
    SentKind kind;
    bool fin;
    u32 n;
    u64 id, off;
} SentFrame;

typedef struct SentPacket {
    u64 pn;
    f64 at;
    u32 bytes;
    bool early, gone;
    int nframes;
    SentFrame* frames;
} SentPacket;

typedef struct QuicSpace {
    bool dropped;
    u64 next_pn;
    i64 largest_acked;
    QRanges got;
    u64 got_floor;
    f64 got_at;
    int unacked;
    f64 ack_at;
    VEC(SentPacket) sent;
    f64 loss_at, last_sent;
    QOut out;
    QIn in;
    Buf record;
    u64 phase_pn;
} QuicSpace;

typedef struct PeerCid {
    u64 seq;
    Str id;
    u8 token[16];
    bool has_token;
} PeerCid;

enum { QK_INITIAL, QK_EARLY, QK_HANDSHAKE, QK_APP, QK_COUNT };

typedef struct QuicCount {
    u64 sent_bytes, sent_packets, acked_bytes, lost_bytes, lost_packets;
    u64 got_bytes, got_packets, datagrams_lost, datagrams_expired;
} QuicCount;

struct Quic {
    Conn* c;
    QuicSpace space[QS_COUNT];
    QuicKeys rx[QK_COUNT], tx[QK_COUNT];
    QuicKeys rx_next, rx_old;
    bool phase;
    int read_level, write_level;
    Str first_dcid;
    Str retry_scid, token;
    Buf params;
    VEC(PeerCid) cids;
    u64 retire_before;
    VEC(u64) retire;
    bool shook, confirmed, heard, retried;
    bool early_open, early_refused, told_shook;
    bool busy;
    bool more;
    u64 peer_uni, peer_bidi;
    u64 let_uni, let_bidi;
    bool tell_uni, tell_bidi;
    u64 peer_datagram;
    VEC(Str) datagrams;
    QuicCount count;
    bool params_ok, may_move;
    char err[256];
    int alert;
    QuicLimits peer;
    QuicLimits said;
    u64 tx_sent, rx_high, rx_used, rx_max;
    u64 next_bidi, next_uni;
    f64 idle_ms, idle_at;
    u64 ack_exp;
    f64 ack_delay;
    bool tell_max, tell_blocked;
    f64 blocked_at;
    VEC(QuicStream*) streams;
    size_t turn;
    f64 srtt, rttvar, min_rtt, latest_rtt;
    u64 cwnd, ssthresh, in_flight;
    f64 recovery_at;
    int ptos;
    int probes;
    QuicSpaceId probe_in;
    bool ping;
    f64 heard_at;
    Buf pkt;
    int new_fd;
    u8 challenge[8];
    f64 challenge_at;
    int challenges;
    VEC(Str) parked;
};

QuicStream* quic_find(Quic* q, u64 id);
void quic_send(Quic* q);
void quic_on_ack(Quic* q, QuicSpaceId sp, u64 largest, f64 delay_ms, const QRanges* acked);
void quic_alarm(Quic* q, f64 now, f64* wake);
void quic_drop_space(Quic* q, QuicSpaceId sp);
void quic_resend_all(Quic* q, bool early_only);
void quic_shut(Quic* q, int* s);
void quic_say_close(Quic* q, u64 code, bool app);
void quic_send_path(Quic* q, int fd, Str cid, u8 type, const u8 data[8]);
void quic_move(Quic* q);
void quic_moved(Quic* q);
void quic_cid_drop(Quic* q, size_t i);
void quic_gone(Quic* q);
void quic_params(Buf* out);
bool quic_hello_pending(const Quic* q);
int quic_hello_frames(Quic* q, size_t room, Buf* out, SentFrame* rec, int max);
bool quic_tls_start(Quic* q, const char** err);
bool quic_tls_run(Quic* q);
bool quic_take_params(Quic* q, Str p);
bool quic_forget_early(Quic* q);

typedef struct QpDecoder {
    HpTable t;
    size_t limit;
    u64 inserted, told;
    Buf in;
    Buf out;
} QpDecoder;

typedef struct QpEncoder {
    HpTable t;
    size_t peer_max;
    u64 inserted, known;
    Buf in, out;
} QpEncoder;

void qpack_decoder_free(QpDecoder* d);
void qpack_encoder_free(QpEncoder* e);
bool qpack_instructions(QpDecoder* d, Str in);
int qpack_decode(QpDecoder* d, u64 stream, Str block, Headers* out, bool* too_big);
void qpack_limit(QpEncoder* e, u64 peer_max);
bool qpack_told(QpEncoder* e, Str in);
void qpack_encode(QpEncoder* e, Str name, Str value, bool sensitive, u64* need, Buf* out);
void qpack_prefix(const QpEncoder* e, u64 need, Buf* out);

void h3_open(Conn* c);
void h3_shook(Conn* c, bool early_refused);
bool h3_can_start(Conn* c, const Xfer* x);
bool h3_draining(const Conn* c);
void h3_start(Conn* c, Xfer* x);
void h3_fill(Conn* c);
void h3_data(Conn* c, QuicStream* s, Str data, bool end);
void h3_reset(Conn* c, QuicStream* s, u64 code);
void h3_cancel(Conn* c, Xfer* x);
void h3_resume(Conn* c, Xfer* x);
void h3_close(Conn* c, const char* err);
void h3_send(Conn* c, Xfer* x, Str data, bool fin);
bool h3_idle(const Conn* c);
bool h3_answered(const Conn* c);
bool h3_useless(const Conn* c);
void h3_free(H3* h);

Wt* wt_new(Conn* c, u64 session);
void wt_free(Wt* t);
void wt_adopt(Conn* c, QuicStream* s, u64 session, Str rest, bool end);
void wt_data(Conn* c, QuicStream* s, Str data, bool end);
void wt_reset(Conn* c, QuicStream* s, u64 code);
void wt_stopped(Conn* c, QuicStream* s, u64 code);
void wt_datagram(Conn* c, Str data);
void wt_turn(Conn* c);
#endif
