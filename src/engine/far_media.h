#ifndef ENGINE_FAR_MEDIA_H
#define ENGINE_FAR_MEDIA_H
#include "ipc.h"
#include "media.h"
#include "os.h"
#include <math.h>
#include <stdatomic.h>

typedef enum MediaMessage {
    MM_OPEN,
    MM_PACKET,
    MM_SIZE,
    MM_WAIT,
    MM_CLOSE,
    MM_FREE,
    MM_SINK,
    MM_PART,
    MM_LIVE,
    MM_ENCODE,
    MM_ENC_SHOW,
    MM_ENC_BITS,
    MM_ENC_SOUND,
    MM_ENC_FINISH,
    MM_CALLS,
    MM_GPU,
    MM_READY,
    MM_PICTURE,
    MM_SAMPLES,
    MM_RING,
    MM_CHIP,
    MM_HEARD,
    MM_OVER,
    MM_ROOM,
    MM_ENC_FREE,
    MM_FORMAT,
    MM_CODED,
    MM_COUNT
} MediaMessage;

typedef struct MmOpen {
    u32 kind, codec, w, h, turn, primaries, transfer, matrix, full, rate, channels, frames;
    Str config;
} MmOpen;

typedef struct MmPacket {
    u64 pts, dts, dur;
    u32 cap;
    bool key, show;
    Str data;
} MmPacket;

typedef struct MmSize {
    u32 w, h;
} MmSize;

typedef struct MmSlot {
    u32 slot;
} MmSlot;

typedef struct MmSink {
    u32 rate, channels, latency;
    Str device;
} MmSink;

typedef struct MmReady {
    bool ok;
} MmReady;

typedef struct MmPicture {
    u32 slot, w, h;
    u32 full_w, full_h;
    u64 pts, dur;
    IpcShared pixels;
} MmPicture;

typedef struct MmSamples {
    u32 n;
    Str data;
} MmSamples;

typedef struct MmLive {
    u64 token;
} MmLive;

typedef struct MmHeard {
    u32 n, channels;
    Str data;
} MmHeard;

typedef struct MmEncode {
    u32 kind, codec, w, h, bits, rate, channels;
    bool live;
} MmEncode;

typedef struct MmEncShow {
    u32 slot;
    u64 at;
    bool key;
} MmEncShow;

typedef struct MmRoom {
    u32 slot;
    IpcShared pixels;
} MmRoom;

typedef struct MmFormat {
    bool ok;
    u32 codec, w, h, rate, channels, frames, primaries, transfer, matrix, full;
    Str config;
} MmFormat;

typedef struct MmCoded {
    u64 pts, dts, dur;
    bool key, ok;
    Str data;
} MmCoded;

typedef struct MmRing {
    u32 latency;
    IpcShared ring;
} MmRing;

typedef struct MmChip {
    IpcShared relay;
} MmChip;

typedef struct MediaRing {
    _Atomic u32 put, taken;
} MediaRing;

enum {
    MEDIA_SLOTS  = 32,
    ENC_SLOTS    = 3,
    CAN_H264     = 24,
    CAN_AAC      = 25,
    CAN_OPUS     = 26,
    CAN_NOTHING  = 27,
    CAN_HOLD     = 30,
    RING_FRAMES  = 1 << 14,
    RING_HEAD    = 64,
    PACKET_PART  = 512 << 10,
    PACKET_MOST  = 64 << 20,
    SAMPLES_MOST = 1 << 16
};

extern const IpcProtocol far_media_protocol;

/**
 * Return the bits of a time, for a message.
 * @param t (f64)
 * @return (u64)
 */
static inline u64 time_bits(f64 t) {
    u64 v;
    memcpy(&v, &t, sizeof v);
    return v;
}

/**
 * Return the time that has these bits, 0 for what is no number.
 * @param v (u64)
 * @return (f64)
 */
static inline f64 time_of(u64 v) {
    f64 t;
    memcpy(&t, &v, sizeof t);
    return isfinite(t) ? t : 0;
}

void far_media_wait(const OsBell* bell, const IpcChannel* c, bool unsent);

typedef struct FarMedia FarMedia;
struct NetGate;
FarMedia* far_media_serve(IpcHandle h, struct NetGate* gate);
void far_media_leave(FarMedia* m);
void far_media_calls(FarMedia* m);
u32 far_media_codecs(void);
void far_media_output_named(const char* name, const char* id);
struct LiveListener;
bool far_lent_take(u64 token, const struct LiveListener* l, bool* sound);
void far_lent_end(u64 token);
struct LiveSource* far_media_device(u64 token, bool sound);
void far_media_join(IpcHandle h, u32 codecs);
#endif
