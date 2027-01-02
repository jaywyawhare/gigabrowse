#ifndef RTC_LINK_H
#define RTC_LINK_H
#include "internal.h"
#include "os.h"
#include <pthread.h>

enum { WAYS = ICE_DIRECT, RELAYS = ICE_VIAS - WAYS, HISTORY = 1024, MAX_LOOKUPS = 24 };

typedef struct Desk {
    int refs;
    pthread_mutex_t lock;
    RtcLink* k;
} Desk;

typedef struct Found {
    int server;
    u32 priority;
    int port, family;
    RtcAddr addr[4];
    int n;
} Found;

typedef struct Later {
    char host[256];
    u32 priority;
    int port;
} Later;

typedef struct Way {
    int fd;
    RtcAddr own;
    RtcNames* name;
    bool told;
    char text[48];
} Way;

typedef struct Query {
    int way;
    RtcAddr server;
    u8 id[12];
    int tries;
    f64 due;
    bool over;
} Query;

typedef struct Relay {
    RtcLink* k;
    Turn* turn;
    int way, number;
    RtcAddr server;
    RtcBy by;
    Stream* stream;
    bool told;
} Relay;

typedef struct Channel {
    RtcChannel c;
    char *label, *protocol;
    bool open, closing, theirs;
    size_t control;
} Channel;

typedef struct Sent {
    u16 seq;
    bool marker, used;
    u32 time;
    int payload;
    Buf body;
    int wide;
    f64 again;
} Sent;

typedef struct Queued {
    int slot;
    u16 seq;
} Queued;

typedef struct Sender {
    RtcLink* k;
    int slot;
    MediaKind kind;
    LiveSource* src;
    u32 ear;
    pthread_mutex_t coding;
    void* enc;
    int enc_w, enc_h, enc_bits;
    f64 enc_at;
    MediaFrame* last;
    f64 last_at;
    f32 pcm[960 * 2];
    int npcm;
    f32 past[PHONE_PAST];
    KeyTone tone, next_tone;
    bool key_wanted, sent_any;
    u16 seq;
    u32 time_base, time;
    f64 time_at;
    int bits;
    f64 coded, coded_bytes, coded_at;
    u32 packets, frames, keys, again;
    u64 bytes;
    f64 loss;
    Sent history[HISTORY];
} Sender;

typedef struct Receiver {
    LiveSource* sink;
    MediaKind kind;
    u32 ssrc;
    bool known, told;
    int clock;
    RtpCount count;
    RtpPictures* pictures;
    RtpSound* sound;
    VEC(RtpPicture) ready;
    VEC(Buf) heard;
    f64 due;
    u32 asked, frames;
    bool broken;
    void* dec;
    MediaFormat* fmt;
    f32 pcm[5760 * 2];
    int npcm;
    f32 fade;
    f32 past[PHONE_LATE];
} Receiver;

typedef struct Section {
    bool on;
    RtcMedia m;
    Sender* out;
    Receiver* in;
} Section;

struct RtcLink {
    pthread_mutex_t lock;
    pthread_t thread;
    bool running, dead;
    OsBell wake;
    bool awake;
    void (*news)(void* ud);
    void* ud;
    VEC(RtcNews) list;
    size_t list_at, unread;
    bool told;
    Desk* desk;
    Ice* ice;
    Dtls* dtls;
    Sctp* sctp;
    Srtp *srtp_out, *srtp_in;
    RtcIceState ice_was;
    RtcDtlsState dtls_was;
    bool begin, client;
    Buf early;
    int sctp_port;
    RtcGather g;
    bool gathering, gathered, peer_done;
    u8 told_wanted;
    f64 gather_end;
    int looking;
    int lookups;
    Way way[WAYS];
    VEC(Query) queries;
    Relay relay[RELAYS];
    int nrelays;
    VEC(Found) found;
    VEC(Later) later;
    VEC(Channel) channels;
    Section slot[RTC_TRACKS];
    u32 ssrc;
    int wide;
    Rate rate;
    WideLog seen;
    u32 seen_ssrc;
    f64 report_at, wide_at, pace_at;
    f64 budget;
    VEC(Queued) queue;
    size_t queue_at;
    char cname[20];
    u64 sent, got;
    u32 packets_sent, packets_got;
};

void link_wake(RtcLink* k);
void link_news(RtcLink* k, RtcNews n);
void link_send(void* ud, int via, const RtcAddr* to, Str packet);
bool link_send_peer(RtcLink* k, Str packet);
Desk* desk_ref(Desk* d);
void desk_unref(Desk* d);

f64 gather_tick(RtcLink* k, f64 now);
bool gather_packet(RtcLink* k, int way, const RtcAddr* from, Str packet, f64 now);
void gather_free(RtcLink* k);
void gather_close(RtcLink* k, int way);
void gather_found(RtcLink* k, f64 now);

void channels_start(RtcLink* k, f64 now);
void channels_free(RtcLink* k);

f64 media_tick(RtcLink* k, f64 now);
void media_packet(RtcLink* k, Str packet, f64 now);
f64 media_play(RtcLink* k, f64 now);
void media_free(RtcLink* k);
#endif
