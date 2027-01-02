#ifndef RTC_INTERNAL_H
#define RTC_INTERNAL_H
#include "rtc.h"
#include <stdio.h>

typedef struct RtcReader {
    const u8* p;
    size_t n, at;
    bool bad;
} RtcReader;

/**
 * Read a big-endian number.
 * @param r (RtcReader*)
 * @param n (int) of bytes, at most 8
 * @return (u64)
 */
static inline u64 rd(RtcReader* r, int n) {
    u64 v = 0;
    if (r->n - r->at < (size_t)n) {
        r->bad = true;
        r->at  = r->n;
        return 0;
    }
    for (int i = 0; i < n; i++)
        v = v << 8 | r->p[r->at++];
    return v;
}

/**
 * Take bytes.
 * @param r (RtcReader*)
 * @param n (size_t)
 * @return (Str) borrowed; empty when there are not so many
 */
static inline Str rd_bytes(RtcReader* r, size_t n) {
    if (r->n - r->at < n) {
        r->bad = true;
        r->at  = r->n;
        return S("");
    }
    r->at += n;
    return str_n((const char*)r->p + r->at - n, n);
}

/**
 * Begin to read.
 * @param s (Str)
 * @return (RtcReader)
 */
static inline RtcReader rd_from(Str s) { return (RtcReader){(const u8*)s.p, s.n, 0, false}; }

/**
 * Append a big-endian number.
 * @param b (Buf*)
 * @param v (u64)
 * @param n (int) of bytes
 * @return (void)
 */
static inline void wr(Buf* b, u64 v, int n) {
    while (n-- > 0)
        buf_putc(b, (char)(v >> 8 * n));
}

/**
 * Replace a big-endian number.
 * @param b (Buf*)
 * @param at (size_t)
 * @param v (u64)
 * @param n (int) of bytes
 * @return (void)
 */
static inline void wr_at(Buf* b, size_t at, u64 v, int n) {
    while (n-- > 0)
        b->p[at++] = (char)(v >> 8 * n);
}

u32 rtc_random(void);
bool rtc_addr_same(const RtcAddr* a, const RtcAddr* b);
bool rtc_addr_parse(Str ip, int port, RtcAddr* out);

enum {
    STUN_BINDING     = 0x001,
    STUN_ALLOCATE    = 0x003,
    STUN_REFRESH     = 0x004,
    STUN_SEND        = 0x006,
    STUN_DATA        = 0x007,
    STUN_PERMISSION  = 0x008,
    STUN_REQUEST     = 0x000,
    STUN_INDICATION  = 0x010,
    STUN_SUCCESS     = 0x100,
    STUN_ERROR       = 0x110,
    STUN_CLASS       = 0x110,
    AT_USERNAME      = 0x0006,
    AT_INTEGRITY     = 0x0008,
    AT_ERROR         = 0x0009,
    AT_LIFETIME      = 0x000D,
    AT_PEER          = 0x0012,
    AT_DATA          = 0x0013,
    AT_REALM         = 0x0014,
    AT_NONCE         = 0x0015,
    AT_RELAYED       = 0x0016,
    AT_TRANSPORT     = 0x0019,
    AT_MAPPED        = 0x0020,
    AT_PRIORITY      = 0x0024,
    AT_USE_CANDIDATE = 0x0025,
    AT_FINGERPRINT   = 0x8028,
    AT_CONTROLLED    = 0x8029,
    AT_CONTROLLING   = 0x802A
};

typedef struct Stun {
    int type;
    const u8* id;
    Str raw;
} Stun;

bool stun_is(Str packet);
bool stun_parse(Str packet, Stun* out);
bool stun_has(const Stun* m, int attr);
Str stun_get(const Stun* m, int attr);
u64 stun_number(const Stun* m, int attr, int bytes);
bool stun_address(const Stun* m, int attr, RtcAddr* out);
bool stun_signed(const Stun* m, Str key);
void stun_begin(Buf* b, int type, const u8 id[12]);
void stun_put(Buf* b, int attr, Str v);
void stun_put_number(Buf* b, int attr, u64 v, int bytes);
void stun_put_address(Buf* b, int attr, const RtcAddr* a);
void stun_end(Buf* b, Str key);

enum { ICE_VIAS = 8, ICE_DIRECT = 2 };

typedef struct IceHost {
    void* ud;
    void (*send)(void* ud, int via, const RtcAddr* to, Str packet);
} IceHost;

typedef struct Ice Ice;
Ice* ice_new(const IceHost* h);
void ice_free(Ice* c);
void ice_restart(Ice* c);
Str ice_name(const Ice* c);
Str ice_password(const Ice* c);
void ice_lead(Ice* c, bool controlling);
void ice_open(Ice* c, int via, const RtcAddr* own, u32 priority);
void ice_peer(Ice* c, Str name, Str password, bool lite);
void ice_candidate(Ice* c, const RtcAddr* a, u32 priority);
void ice_shut(Ice* c, u8 shut, u8 waiting);
bool ice_barred(Ice* c, const RtcAddr* a);
u8 ice_wanted(const Ice* c);
void ice_no_more(Ice* c);
bool ice_packet(Ice* c, int via, const RtcAddr* from, Str packet, f64 now);
f64 ice_tick(Ice* c, f64 now);
bool ice_route(const Ice* c, int* via, RtcAddr* to);
RtcIceState ice_state(const Ice* c);
f64 ice_rtt(const Ice* c);
bool ice_knows(const Ice* c, int via, const RtcAddr* from);
bool ice_way(const Ice* c, RtcAddr* own, RtcAddr* peer, int* via);

typedef struct Dtls Dtls;

typedef struct DtlsHost {
    void* ud;
    void (*send)(void* ud, Str packet);
    void (*data)(void* ud, Str bytes);
    const char* srtp;
} DtlsHost;

enum { SRTP_KEY = 30 };

Dtls* dtls_new(const RtcIdentity* c, const DtlsHost* h);
void dtls_free(Dtls* d);
void dtls_peer(Dtls* d, Str algorithm, Str fingerprint);
void dtls_start(Dtls* d, bool client);
void dtls_packet(Dtls* d, Str packet);
f64 dtls_tick(Dtls* d, f64 now);
RtcDtlsState dtls_state(const Dtls* d);
bool dtls_client(const Dtls* d);
bool dtls_send(Dtls* d, Str bytes);
int dtls_keys(Dtls* d, u8 ours[SRTP_KEY], u8 theirs[SRTP_KEY]);

enum { SRTP_SHA1_80 = 1, SRTP_GCM = 7 };
typedef struct Srtp Srtp;
Srtp* srtp_new(int profile, const u8 key[SRTP_KEY]);
void srtp_free(Srtp* s);
bool srtp_protect(Srtp* s, Buf* packet, bool rtcp);
bool srtp_open(Srtp* s, Buf* packet, bool rtcp);

typedef struct Sctp Sctp;

typedef struct SctpHost {
    void* ud;
    void (*send)(void* ud, Str packet);
    void (*open)(void* ud);
    void (*message)(void* ud, int stream, u32 kind, Str bytes);
    void (*reset)(void* ud, int stream);
    void (*sent)(void* ud, int stream, size_t bytes);
    void (*failed)(void* ud);
} SctpHost;

typedef struct SctpSend {
    int stream;
    u32 kind;
    bool ordered;
    int retransmits;
    f64 lifetime;
} SctpSend;

#define SCTP_STREAMS 1024
#define SCTP_MESSAGE 262144
Sctp* sctp_new(const SctpHost* h, int port, int peer_port);
void sctp_free(Sctp* s);
void sctp_start(Sctp* s, f64 now);
bool sctp_ready(const Sctp* s);
void sctp_packet(Sctp* s, Str packet, f64 now);
void sctp_message(Sctp* s, const SctpSend* how, Str bytes, f64 now);
bool sctp_waiting(Sctp* s, size_t bytes);
void sctp_reset(Sctp* s, int stream);
f64 sctp_tick(Sctp* s, f64 now);
void sctp_seal(Buf* packet);

typedef struct RtpHead {
    bool marker;
    int payload;
    u16 seq;
    u32 time, ssrc;
    Str body;
    int wide;
    Str mid;
} RtpHead;

typedef struct RtpExt {
    int wide, mid;
} RtpExt;

bool rtp_parse(Str packet, const RtpExt* x, RtpHead* out);
void rtp_write(Buf* b, const RtpHead* h, const RtpExt* x);
typedef void (*RtpPiece)(void* ud, Str body, bool last);
void h264_split(Str avc, Str setup, size_t max, RtpPiece fn, void* ud);

typedef struct RtpPictures RtpPictures;

typedef struct RtpPicture {
    Buf avc, sps, pps;
    bool key;
    u32 time;
} RtpPicture;

RtpPictures* rtp_pictures_new(void);
void rtp_pictures_free(RtpPictures* p);
void rtp_pictures_put(RtpPictures* p, const RtpHead* h, f64 now);
bool rtp_pictures_next(RtpPictures* p, f64 now, RtpPicture* out);
void rtp_picture_free(RtpPicture* p);
int rtp_pictures_missing(RtpPictures* p, f64 now, f64 rtt, u16* out, int max);
bool rtp_pictures_lost(RtpPictures* p, f64 now);

typedef struct RtpSound RtpSound;
RtpSound* rtp_sound_new(void);
void rtp_sound_free(RtpSound* p);
void rtp_sound_put(RtpSound* p, const RtpHead* h, int clock, f64 now);

typedef enum { SOUND_NONE, SOUND_PACKET, SOUND_LOST } RtpSoundStep;

RtpSoundStep rtp_sound_next(RtpSound* p, f64 now, Buf* out, f64* due);

typedef struct RtpCount {
    bool any;
    u16 first, top;
    u32 cycles, got, got_before, wanted_before;
    f64 jitter, transit;
    u32 sr_time;
    f64 sr_at;
    u64 bytes;
    i32 lost;
} RtpCount;

void rtp_count(RtpCount* c, const RtpHead* h, int clock, f64 now);

enum { PHONE_LATE = 16, PHONE_PAST = 96 };

int phone_code(f32* past, const f32* pcm, int n, bool a_law, u8* out);
int phone_decode(f32* past, Str bytes, bool a_law, f32* out, int max);

typedef struct KeyTone {
    int key, ms;
    bool begun;
    u32 time;
    int ticks;
} KeyTone;

bool tone_step(KeyTone* t, u32 time, int clock, u8* out);

typedef struct RtcpHost {
    void* ud;
    void (*report)(void* ud, u32 ssrc, f64 lost, u32 last_sr, u32 delay, u32 jitter);
    void (*sender)(void* ud, u32 ssrc, u32 middle);
    void (*nack)(void* ud, u32 ssrc, u16 seq);
    void (*key)(void* ud, u32 ssrc);
    void (*limit)(void* ud, f64 bits);
    void (*arrived)(void* ud, u16 wide, f64 at);
    void (*arrived_end)(void* ud);
    void (*bye)(void* ud, u32 ssrc);
} RtcpHost;

typedef struct RtcpSender {
    u64 ntp;
    u32 time, packets, bytes;
} RtcpSender;

void rtcp_read(Str packet, const RtcpHost* h);
void rtcp_put_report(Buf* b, u32 ssrc, const RtcpSender* s, const u32* of, RtpCount* const* c,
                     int n, f64 now);
void rtcp_put_name(Buf* b, u32 ssrc, Str cname);
void rtcp_put_key(Buf* b, u32 ssrc, u32 of);
void rtcp_put_nack(Buf* b, u32 ssrc, u32 of, const u16* seq, int n);

typedef struct WideLog {
    VEC(struct WideOne {
        u16 seq;
        f64 at;
    })
    list;
    u8 count;
} WideLog;

void rtcp_put_wide(Buf* b, u32 ssrc, u32 of, WideLog* w);

typedef struct TurnHost {
    void* ud;
    void (*send)(void* ud, Str packet);
    bool sure;
} TurnHost;

typedef struct Turn Turn;

typedef enum { TURN_ASKING, TURN_OPEN, TURN_FAILED } TurnState;

Turn* turn_new(const TurnHost* h, Str user, Str password);
void turn_free(Turn* t);
f64 turn_tick(Turn* t, f64 now);
bool turn_packet(Turn* t, Str packet, f64 now, RtcAddr* from, Str* data);
void turn_send(Turn* t, const RtcAddr* to, Str bytes, f64 now);
void turn_break(Turn* t);
TurnState turn_state(const Turn* t);
const RtcAddr* turn_address(const Turn* t);

enum { RTC_NOTHING = -1, RTC_BROKEN = -2 };

typedef struct RtcWait {
    int fd;
    bool write;
    bool ready;
} RtcWait;

int rtc_lookup(const char* host, int family, RtcAddr* out, int max);
bool rtc_route(const RtcAddr* to, RtcAddr* own);
int rtc_udp_new(RtcAddr* own);
bool rtc_udp_send(int fd, const RtcAddr* to, Str packet);
ptrdiff_t rtc_udp_get(int fd, char* b, size_t cap, RtcAddr* from, f64* ago);
int rtc_tcp_new(const RtcAddr* own, const RtcAddr* server);
int rtc_tcp_state(int fd);
void rtc_wait(RtcWait* w, int n, f64 ms);

typedef struct Stream Stream;
struct ssl_st;
Stream* rtc_stream_new(const RtcAddr* own, const RtcAddr* server, struct ssl_st* tls);
void rtc_stream_free(Stream* s);
void rtc_stream_run(Stream* s);
void rtc_stream_send(Stream* s, Str message);
bool rtc_stream_next(Stream* s, Str* message);
RtcWait rtc_stream_waits(const Stream* s);
bool rtc_stream_ready(const Stream* s);
bool rtc_stream_over(const Stream* s);

typedef struct RtcNames RtcNames;
RtcNames* names_new(const RtcAddr* a, Str name, void (*done)(void* ud, Str name, bool ok),
                    void* ud);
int names_fd(const RtcNames* n);
bool names_run(RtcNames* n);
void names_free(RtcNames* n);
int names_lookup(const char* host, int family, RtcAddr* out, int max);

typedef struct RateLog {
    f64 sent;
    int bytes;
    bool used;
    u16 seq;
} RateLog;

typedef struct Rate {
    f64 target;
    f64 limit;
    RateLog log[2048];
    f64 first_sent, first_at;
    f64 last_sent, last_at;
    f64 before_sent, before_at;
    f64 sum, smooth;
    f64 x[20], y[20];
    int points;
    f64 threshold, over_since, updated, trend;
    int over;
    int state;
    f64 window_from, window_bytes, arrives;
    int got, lost;
    f64 loss_at, near, near_at;
} Rate;

void rate_init(Rate* r, f64 start);
void rate_sent(Rate* r, u16 seq, int bytes, f64 now);
void rate_arrived(Rate* r, u16 seq, f64 at, f64 now);
void rate_step(Rate* r, f64 now);
void rate_loss(Rate* r, f64 lost, f64 now);
#endif
