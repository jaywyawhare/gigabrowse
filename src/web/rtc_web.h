#ifndef WEB_RTC_WEB_H
#define WEB_RTC_WEB_H
#include "rtc.h"
#include "tracks.h"
#include <openssl/rand.h>

#define RTC_WIDE_URI "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"
#define RTC_MID_URI "urn:ietf:params:rtp-hdrext:sdes:mid"

struct Peer;

enum { RTC_CODECS = 6 };

enum { WAY_SEND = 1, WAY_RECEIVE = 2 };

typedef struct Transceiver {
    WebObj o;
    struct Peer* pc;
    JSValue pc_js, sender, receiver, track, sent;
    JSValue streams, streams_said;
    JSValue shown;
    bool video, made_by_track, stopped, stopping;
    u8 way, now, said;
    bool agreed, there, was_there;
    int slot;
    char mid[17];
    u32 ssrc;
    int max_bits;
    f64 scale;
    bool idle;
    char transaction[40];
    u8 wants[RTC_CODECS];
    int nwants;
} Transceiver;

/**
 * Return the slot of the media of a transceiver that has a section.
 * @param t (const Transceiver*)
 * @return (int)
 */
static inline int transceiver_slot(const Transceiver* t) {
    return rtc_slot(t->slot, t->video ? MEDIA_VIDEO : MEDIA_AUDIO);
}

typedef struct Half {
    WebObj o;
    JSValue of;
    JSValue transport;
    JSValue tones;
} Half;

typedef struct Channel {
    WebTarget t;
    struct Peer* pc;
    JSValue pc_js;
    char *label, *protocol;
    bool ordered, negotiated, buffers, told;
    int retransmits, lifetime, id;
    u8 state;
    f64 queued, low;
    f64 sent, bytes_sent, got, bytes_got;
} Channel;

enum { CHANNEL_CONNECTING, CHANNEL_OPEN, CHANNEL_CLOSING, CHANNEL_CLOSED };

typedef enum {
    SIGNAL_STABLE,
    SIGNAL_LOCAL_OFFER,
    SIGNAL_REMOTE_OFFER,
    SIGNAL_LOCAL_PRANSWER,
    SIGNAL_REMOTE_PRANSWER,
    SIGNAL_CLOSED
} RtcSignal;

typedef struct RtcLine {
    bool messages;
    char mid[17];
    char kind[24];
    char protocol[40];
    bool refused;
    int transceiver;
    int payload[RTC_CODECS], n;
    u8 codec[RTC_CODECS];
    Str fmtp[RTC_CODECS];
    int offered[RTC_CODECS];
    u8 offered_as[RTC_CODECS];
    int noffered;
    int ext_wide, ext_mid;
    u32 theirs[4];
    int ntheirs;
    bool wide_feedback;
    u8 remote;
    int max_bits;
} RtcLine;

typedef VEC(RtcLine) RtcLines;

typedef struct PeerLink {
    int refs;
    WebInbox* in;
    struct Peer* pc;
} PeerLink;

typedef struct Peer {
    WebTarget t;
    WebOp op;
    RtcLink* k;
    RtcIdentity* identity;
    PeerLink* link;
    JSValue config, certificate;
    JSValue transceivers, channels, streams;
    JSValue ice, dtls, sctp;
    JSValue shown[4];
    RtcSignal signal, signal_told;
    u8 gathering, ice_state, state;
    bool closed, needed_told, needed_soon, look, lead, lead_known, begun, restart, restarted,
        bundled, client;
    int busy;
    bool waiting;
    bool gathered;
    u8 near_asked, near_done;
    bool messages;
    RtcGather g;
    int remote_port;
    i64 remote_max;
    RtcLines lines, stable, planned;
    char data_mid[17];
    char *local_now, *local_next, *remote_now, *remote_next;
    char *local_now_type, *remote_now_type;
    bool local_offers, remote_offers;
    Buf candidates;
    u64 session;
    int version, mids;
    char remote_name[257];
} Peer;

void peer_renegotiate(Peer* pc);
Transceiver* peer_transceiver(Peer* pc, u32 i);
void peer_connect(Peer* pc);

int line_sends(const RtcLine* l);
int line_tones(const RtcLine* l);
void line_prefer(RtcLine* l, const Transceiver* t);
const char* rtc_codec_name(bool video, RtcCodec c);
void lines_copy(RtcLines* to, const RtcLines* from);
void lines_free(RtcLines* l);
void peer_plan(Peer* pc, RtcLines* out);
void peer_write(Peer* pc, const RtcLines* l, bool offer, Buf* out);
bool peer_match(Peer* pc, const SdpSection* s, bool offer, RtcLine* out);
void peer_text(Peer* pc, const char* sdp, Buf* out);

Transceiver* transceiver_new(Peer* pc, bool video, u8 way);
void transceiver_place(Transceiver* t, int slot, const char* mid);
void transceiver_apply(Transceiver* t, const RtcLine* l, bool agreed);
void transceiver_stop(Transceiver* t);
JSValue rtc_way_name(Web* w, u8 way);

void channels_begin(Peer* pc);
void channel_news(Peer* pc, const RtcNews* n);
void channels_over(Peer* pc, bool failed);
void channels_silence(Peer* pc);
void channels_stats(Peer* pc, void* ud, void (*one)(void* ud, const Channel* c, const char* state));

JSValue rtc_description(Web* w, const char* type, Str sdp);
bool rtc_description_is(JSValue v, const char* type, Str sdp);
JSValue rtc_candidate_new(Web* w, Str candidate, Str mid, int line, Str name);
JSValue rtc_dtls_object(Peer* pc);
JSValue rtc_ice_object(Peer* pc);
JSValue rtc_sctp_object(Peer* pc);
void rtc_transports_changed(Peer* pc);
JSValue rtc_certificate_new(Web* w, RtcIdentity* c);
RtcIdentity* rtc_certificate_identity(JSValue v);
extern const char *const rtc_ice_names[], *const rtc_sdp_types[];

JSValue rtc_stats_report(Peer* pc, const Transceiver* only, int half);
#endif
