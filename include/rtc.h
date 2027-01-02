#ifndef RTC_H
#define RTC_H
#include "ipc.h"
#include "livemedia.h"

typedef struct RtcAddr {
    u8 family;
    u8 ip[16];
    u16 port;
} RtcAddr;

void rtc_addr_text(const RtcAddr* a, char out[48]);

typedef enum {
    RTC_ICE_NEW,
    RTC_ICE_CHECKING,
    RTC_ICE_CONNECTED,
    RTC_ICE_DISCONNECTED,
    RTC_ICE_FAILED
} RtcIceState;

typedef enum {
    RTC_DTLS_NEW,
    RTC_DTLS_CONNECTING,
    RTC_DTLS_CONNECTED,
    RTC_DTLS_CLOSED,
    RTC_DTLS_FAILED
} RtcDtlsState;

typedef enum { RTC_UDP, RTC_TCP, RTC_TLS } RtcBy;

typedef struct RtcServer {
    char host[256];
    int port;
    bool turn;
    RtcBy by;
    char user[512], password[512];
    char url[300];
} RtcServer;

#define RTC_SERVERS 8
#define RTC_SLOTS 64
#define RTC_TRACKS (2 * RTC_SLOTS)

/**
 * Return the slot that the functions for media know a section by.
 * @param section (int)
 * @param kind (MediaKind)
 * @return (int)
 */
static inline int rtc_slot(int section, MediaKind kind) { return 2 * section + kind; }

typedef struct RtcGather {
    RtcServer servers[RTC_SERVERS];
    int nservers;
    bool relay_only;
    struct ssl_ctx_st* tls;
    char toward[256];
    struct NetGate* gate;
} RtcGather;

typedef enum { RTC_USUAL, RTC_PCMU, RTC_PCMA, RTC_TONES, RTC_TONES_SLOW } RtcCodec;

typedef struct RtcMedia {
    MediaKind kind;
    char mid[17];
    bool send, receive;
    int payload;
    RtcCodec codec;
    int tones;
    u8 accept[8];
    u8 codecs[8];
    int naccept;
    u32 ssrc;
    u32 theirs[4];
    int ntheirs;
    int ext_wide, ext_mid;
    int max_bits;
    f64 scale;
} RtcMedia;

typedef struct RtcChannel {
    int id;
    bool ordered, negotiated;
    int retransmits;
    int lifetime;
    Str label, protocol;
} RtcChannel;

typedef enum {
    RTC_CANDIDATE,
    RTC_GATHERED,
    RTC_STATE,
    RTC_CHANNELS,
    RTC_CHANNEL_NEW,
    RTC_CHANNEL_OPEN,
    RTC_CHANNEL_OVER,
    RTC_MESSAGE,
    RTC_SENT,
    RTC_ARRIVING,
    RTC_NEAR
} RtcNewsKind;

typedef struct RtcNews {
    RtcNewsKind what;
    int id, flag;
    size_t number;
    RtcChannel channel;
    Buf text;
} RtcNews;

typedef struct RtcStats {
    u64 sent, got;
    u32 packets_sent, packets_got;
    f64 rtt, rate;
    RtcAddr own, peer;
    int via;
} RtcStats;

typedef struct RtcMediaStats {
    u64 sent, got;
    u32 packets_sent, packets_got, frames_sent, frames_got, keys, asked_again, sent_again;
    i32 lost;
    f64 jitter, loss_there;
    int w, h, bits;
    u32 ssrc, theirs;
} RtcMediaStats;

typedef struct RtcIdentity RtcIdentity;
RtcIdentity* rtc_identity_new(void);
RtcIdentity* rtc_identity_ref(RtcIdentity* c);
void rtc_identity_unref(RtcIdentity* c);
void rtc_identity_print(const RtcIdentity* c, Buf* out);

typedef struct RtcLink RtcLink;
RtcLink* rtc_new(RtcIdentity* c, void (*news)(void* ud), void* ud);
void rtc_free(RtcLink* k);
bool rtc_next(RtcLink* k, RtcNews* out);
void rtc_gather(RtcLink* k, const RtcGather* g);
void rtc_restart(RtcLink* k);
void rtc_credentials(RtcLink* k, Buf* name, Buf* password);
void rtc_lead(RtcLink* k, bool controlling);
void rtc_peer(RtcLink* k, Str name, Str password, bool lite);
bool rtc_candidate(RtcLink* k, Str text);
void rtc_peer_done(RtcLink* k);
void rtc_shut(RtcLink* k, u8 shut, u8 waiting);
u8 rtc_wanted(RtcLink* k);
void rtc_fingerprint(RtcLink* k, Str algorithm, Str value);
void rtc_begin(RtcLink* k, bool client);
void rtc_messages(RtcLink* k, int port);
const char* rtc_cname(const RtcLink* k);
RtcIceState rtc_ice_state(RtcLink* k);
RtcDtlsState rtc_dtls_state(RtcLink* k);
bool rtc_dtls_client(RtcLink* k);

void rtc_channel_open(RtcLink* k, const RtcChannel* c);
void rtc_channel_send(RtcLink* k, int id, Str bytes, bool binary);
void rtc_channel_close(RtcLink* k, int id);

void rtc_media(RtcLink* k, int slot, const RtcMedia* m);
void rtc_media_off(RtcLink* k, int slot);
void rtc_media_source(RtcLink* k, int slot, LiveSource* s);
bool rtc_tone(RtcLink* k, int slot, int key, int ms);
LiveSource* rtc_media_sink(RtcLink* k, int slot, MediaKind kind);

void rtc_stats(RtcLink* k, RtcStats* out);
bool rtc_media_stats(RtcLink* k, int slot, RtcMediaStats* out);

typedef struct SdpCodec {
    int payload, clock, channels;
    Str name, fmtp;
    bool nack, pli, wide, remb, ccm;
} SdpCodec;

typedef struct SdpSection {
    Str kind, protocol, mid, name, password, options, setup, algorithm, fingerprint;
    int port;
    bool bundle_only, mux, reduced, sends, receives, end_of_candidates;
    VEC(int) payloads;
    VEC(SdpCodec) codecs;

    struct {
        int id;
        Str uri;
    } ext[16];

    int next;
    VEC(Str) streams;
    Str track;
    u32 ssrc[4];
    int nssrc;
    VEC(Str) candidates;
    int sctp_port;
    i64 max_message;
    Str raw;
} SdpSection;

typedef struct Sdp {
    Arena mem;
    VEC(SdpSection) sections;
    VEC(Str) bundle;
    bool lite;
    char error[120];
} Sdp;

bool sdp_parse(Str text, Sdp* out);
void sdp_free(Sdp* s);
int sdp_ext(const SdpSection* s, Str uri);
const SdpCodec* sdp_codec(const SdpSection* s, int payload);
Str sdp_fmtp(const SdpCodec* c, Str key);

typedef enum RtcShut { RTC_SHUT_NOT, RTC_SHUT_PROXY, RTC_SHUT_SILENT } RtcShut;

bool rtc_relay(IpcHandle* out, struct NetGate* gate);
RtcShut rtc_blocked(struct NetGate* gate);
void rtc_elsewhere(IpcHandle (*open)(void));
#endif
