#ifndef WEB_WEBAUDIO_H
#define WEB_WEBAUDIO_H
#include "fetch.h"
#include "audio.h"
#include "media.h"
#include <stdatomic.h>

#define AUDIO_RATE 48000
#define AUDIO_SINK_MOST 8
#define AUDIO_BASE_LATENCY (512.0 / AUDIO_RATE)
#define AUDIO_OUTPUT_LATENCY 0.03

#define AUDIO_RATE_MIN 3000.f
#define AUDIO_RATE_MAX 768000.f
#define AUDIO_BYTES_MAX ((u64)1 << 30)

struct AudioCtx;

typedef struct AudioLink {
    atomic_int refs;
    WebInbox* in;
    struct AudioCtx* c;
    AudioGraph* g;
    f32 rest[AUDIO_SINK_MOST][AUDIO_BLOCK];
    int channels;
    int left;
    bool loud;
    u64 quiet;
    _Atomic f64 heard;
} AudioLink;

AudioLink* audio_link_ref(AudioLink* l);
void audio_link_unref(void* l);

typedef void (*AudioCall)(struct AudioCtx* c, u64 id, void* data);
void audio_tell(AudioLink* l, AudioCall fn, u64 id, void* data, void (*drop)(void* data));

enum { CTX_SUSPENDED, CTX_RUNNING, CTX_CLOSED };

typedef struct AudioWait {
    u64 frame;
    JSValue promise;
} AudioWait;

typedef struct AudioDecode {
    u64 id;
    JSValue promise, ok, bad;
} AudioDecode;

typedef struct AudioWire {
    u64 to;
    int out, in;
} AudioWire;

typedef struct AudioWorldLink AudioWorldLink;

typedef struct AudioCtx {
    WebTarget t;
    struct AudioCtx *next, **spot;
    AudioLink* link;
    AudioGraph* g;
    f32 rate;
    u8 state;
    bool offline, closing;
    JSValue dest, listener, worklet;
    VEC(struct AudioObj*) busy;
    VEC(AudioDecode) decodes;
    int loading;
    u64 ids;
    bool kept;
    MediaOut* out;
    bool wish;
    bool sent;
    bool loud;
    bool held;
    f64 wish_ms;
    VEC(JSValue) resumes, suspends, closes;
    int channels;
    int most;
    char sink[80], sink_id[40];
    bool nowhere;
    JSValue sink_info;
    size_t length, rendered;
    bool started;
    AudioData* result;
    JSValue promise;
    VEC(AudioWait) waits;
    AudioWorldLink* world;
} AudioCtx;

typedef struct AudioObj {
    WebTarget t;
    AudioCtx* c;
    AudioNode* n;
    u64 id;
    JSValue ctx;
    JSValue params[9];
    JSValue thing;
    JSValue thing2;
    int inputs, outputs;
    int channels, mode, discrete;
    int type;
    bool started, stopped, fixed, busy;
    bool loop, normalize;
    f64 v[8];
    VEC(AudioWire) wires;
    f64 *b, *a;
    int nb, na;
    AudioGraph* g;
} AudioObj;

#define CTX ((AudioCtx*)w->self)
#define AOBJ ((AudioObj*)w->self)

bool audio_ctx_alive(WCall* w, const AudioCtx* c);
void audio_ctx_keep(AudioCtx* c);
void audio_ctx_nudge(AudioCtx* c);
int audio_ctx_most(AudioCtx* c);
void audio_ctx_move(AudioCtx* c);
void audio_ctx_fire(Web* w, JSValue ctx, void* type);
bool audio_ctx_sink(WCall* w, AudioCtx* c, const WVal* v);
AudioObj* audio_ctx_find(AudioCtx* c, u64 id);
void audio_obj_busy(AudioObj* o, bool on);

bool audio_obj_init(WCall* w, AudioObj* o, AudioCtx* c, AudioSpec* s, const WVal* opt);
void audio_obj_trace(JSTracer* t, void* p);
void audio_obj_free(JSRuntime* rt, void* p);
JSValue audio_dest_new(Web* w, AudioCtx* c);

JSValue audio_param_js(Web* w, AudioObj* o, int i, bool fixed);
AudioParam* audio_param_of(JSValue v, AudioObj** owner, int* index);
void audio_param_first(AudioObj* o, int i, const WVal* d, int member);

JSValue audio_buffer_js(Web* w, AudioData* d);
AudioData* audio_buffer_take(Web* w, JSValue buffer);
bool audio_rate_ok(f64 rate);
JSValue audio_floats(Web* w, const f32* v, size_t n);
f32* audio_view(JSValue v, size_t* n);

void audio_world_free(Web* w, AudioCtx* c);
void audio_world_trace(JSTracer* t, AudioCtx* c);

MediaTap* web_av_tap(Web* w, Element* e, f64 rate);
JSValue web_audio_stream(Web* w, struct LiveSource* from);
AudioPipe* web_track_pipe(Web* w, JSValue v, bool* any);
#endif
