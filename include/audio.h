#ifndef AUDIO_H
#define AUDIO_H
#include "base.h"

enum { AUDIO_BLOCK = 128, AUDIO_CHANNELS = 32 };

f64 audio_sin(f64 x);
f64 audio_cos(f64 x);
f64 audio_exp(f64 x);
f64 audio_log(f64 x);
f64 audio_pow(f64 x, f64 y);
f64 audio_atan2(f64 y, f64 x);

typedef struct AudioFft AudioFft;
const AudioFft* audio_fft(int n);
void audio_fft_run(const AudioFft* f, f64* re, f64* im, bool inverse);

typedef struct AudioRate AudioRate;
AudioRate* audio_rate_new(f64 from, f64 to, int channels);
void audio_rate_free(AudioRate* r);
size_t audio_rate_needs(const AudioRate* r, size_t out_n);
void audio_rate_run(AudioRate* r, const f32* in, size_t n, f32* out, size_t out_n);

typedef struct AudioData {
    int refs, channels;
    size_t n;
    f32 rate;
    f32 v[];
} AudioData;

AudioData* audio_data_new(int channels, size_t n, f32 rate);
AudioData* audio_data_ref(AudioData* d);
void audio_data_unref(AudioData* d);
AudioData* audio_resample(const f32* in, int channels, size_t n, f64 from, f64 to);

typedef struct AudioPipe AudioPipe;
AudioPipe* audio_pipe_new(int channels, f32 rate);
AudioPipe* audio_pipe_branch(AudioPipe* p);
AudioPipe* audio_pipe_ref(AudioPipe* p);
void audio_pipe_unref(AudioPipe* p);
void audio_pipe_mute(AudioPipe* p, bool on);
void audio_pipe_end(AudioPipe* p);
void audio_pipe_write(AudioPipe* p, const f32* const* in, int channels, int n);
typedef struct AudioTail AudioTail;
AudioTail* audio_tail_new(AudioPipe* p, f32 rate);
void audio_tail_free(AudioTail* t);
bool audio_tail_read(AudioTail* t, f32* const* out, int channels, int n);

typedef struct AudioGraph AudioGraph;
typedef struct AudioNode AudioNode;
typedef struct AudioParam AudioParam;

typedef enum {
    AUDIO_DESTINATION,
    AUDIO_GAIN,
    AUDIO_DELAY,
    AUDIO_BIQUAD,
    AUDIO_IIR,
    AUDIO_SHAPER,
    AUDIO_STEREO,
    AUDIO_PANNER,
    AUDIO_CONVOLVER,
    AUDIO_COMPRESSOR,
    AUDIO_ANALYSER,
    AUDIO_SPLITTER,
    AUDIO_MERGER,
    AUDIO_CONSTANT,
    AUDIO_OSCILLATOR,
    AUDIO_BUFFER,
    AUDIO_LISTENER,
    AUDIO_HOOK,
    AUDIO_KINDS
} AudioKind;

typedef struct AudioBus {
    int channels;
    bool silent;
    f32* v[AUDIO_CHANNELS];
} AudioBus;

typedef enum { AUDIO_ENDED, AUDIO_SUSPENDED, AUDIO_DONE } AudioNews;

typedef struct AudioOwner {
    void* ud;
    void (*news)(void* ud, AudioNews what, void* node_ud);
} AudioOwner;

AudioGraph* audio_graph_new(f32 rate, int channels, AudioOwner owner);
AudioGraph* audio_graph_ref(AudioGraph* g);
void audio_graph_unref(AudioGraph* g);
void audio_graph_quiet(AudioGraph* g);
u64 audio_graph_frame(const AudioGraph* g);
f32 audio_graph_rate(const AudioGraph* g);
AudioNode* audio_graph_out(AudioGraph* g);
void audio_graph_set_channels(AudioGraph* g, int channels);
AudioNode* audio_graph_listener(AudioGraph* g);
void audio_graph_render(AudioGraph* g, f32* const* out);
bool audio_graph_idle(AudioGraph* g);

enum { AUDIO_GOES, AUDIO_RESTS, AUDIO_OVER };

typedef struct AudioHook {
    int (*run)(void* ud, AudioNode* n, const AudioBus* const* in, AudioBus* out);
    void (*free)(void* ud);
    void (*after)(void* ud);
    void* ud;
    bool source;
} AudioHook;

typedef struct AudioSpec {
    AudioKind kind;
    int inputs, outputs, channels;
    u8 mode, discrete;
    f64 max_delay;
    AudioHook hook;
    const int* out_channels;
    int nparams;
    const struct AudioRange* ranges;
    void* ud;
} AudioSpec;

enum { AUDIO_MAX, AUDIO_CLAMPED, AUDIO_EXPLICIT };

AudioNode* audio_node_new(AudioGraph* g, const AudioSpec* s);
void audio_node_drop(AudioNode* n);
void audio_node_channels(AudioNode* n, int channels, int mode, bool discrete);
void audio_connect(AudioNode* from, int out, AudioNode* to, int in);
void audio_connect_param(AudioNode* from, int out, AudioParam* to);
void audio_disconnect(AudioNode* from, int out, AudioNode* to, int in);
void audio_disconnect_param(AudioNode* from, int out, AudioParam* to);

enum { AUDIO_P_GAIN = 0 };

enum { AUDIO_P_DELAY = 0 };

enum { AUDIO_P_FREQUENCY, AUDIO_P_DETUNE, AUDIO_P_Q, AUDIO_P_BGAIN };

enum { AUDIO_P_PAN = 0 };

enum { AUDIO_P_X, AUDIO_P_Y, AUDIO_P_Z, AUDIO_P_OX, AUDIO_P_OY, AUDIO_P_OZ };

enum { AUDIO_P_THRESHOLD, AUDIO_P_KNEE, AUDIO_P_RATIO, AUDIO_P_ATTACK, AUDIO_P_RELEASE };

enum { AUDIO_P_OFFSET = 0 };

enum { AUDIO_P_RATE, AUDIO_P_BDETUNE };

typedef struct AudioRange {
    f32 value, min, max;
    bool block;
} AudioRange;

typedef enum { AUDIO_SET, AUDIO_LINEAR, AUDIO_EXPONENTIAL, AUDIO_TARGET, AUDIO_CURVE } AudioMove;

AudioParam* audio_param(AudioNode* n, int i);
const AudioRange* audio_param_range(const AudioParam* p);
f32 audio_param_get(const AudioParam* p);
void audio_param_set(AudioParam* p, f32 v);
void audio_param_block(AudioParam* p, bool on);
void audio_param_move(AudioParam* p, AudioMove m, f32 v, f64 t, f64 x, const f32* curve, size_t n);
void audio_param_cancel(AudioParam* p, f64 t, bool hold);
const f32* audio_param_values(const AudioParam* p, bool* same);

void audio_start(AudioNode* n, f64 when, f64 offset, f64 duration);
void audio_stop(AudioNode* n, f64 when);
void audio_buffer_set(AudioNode* n, AudioData* d);
void audio_buffer_loop(AudioNode* n, bool on, f64 from, f64 to);

typedef struct AudioWave AudioWave;

enum { AUDIO_SINE, AUDIO_SQUARE, AUDIO_SAWTOOTH, AUDIO_TRIANGLE, AUDIO_CUSTOM };

AudioWave* audio_wave_new(f32 rate, const f32* re, const f32* im, size_t n, bool normalize);
void audio_wave_unref(AudioWave* w);
void audio_oscillator_wave(AudioNode* n, int type, AudioWave* w);

typedef struct AudioFilter {
    f64 b0, b1, b2, a1, a2;
} AudioFilter;

enum {
    AUDIO_LOWPASS,
    AUDIO_HIGHPASS,
    AUDIO_BANDPASS,
    AUDIO_LOWSHELF,
    AUDIO_HIGHSHELF,
    AUDIO_PEAKING,
    AUDIO_NOTCH,
    AUDIO_ALLPASS
};

void audio_biquad_type(AudioNode* n, int type);
AudioFilter audio_biquad(int type, f64 rate, f64 frequency, f64 detune, f64 q, f64 gain);
void audio_response(const f64* b, int nb, const f64* a, int na, f64 turn, f32* mag, f32* phase);
void audio_iir_set(AudioNode* n, const f64* b, int nb, const f64* a, int na);

void audio_shaper_set(AudioNode* n, const f32* curve, size_t len);
void audio_shaper_oversample(AudioNode* n, int factor);
void audio_convolver_set(AudioNode* n, AudioData* d, bool normalize);
f32 audio_compressor_reduction(const AudioNode* n);

typedef struct AudioPlace {
    bool hrtf;
    u8 distance;
    f64 ref, max, rolloff, inner, outer, outer_gain;
} AudioPlace;

void audio_panner_set(AudioNode* n, const AudioPlace* p);

typedef struct AudioLook {
    int size;
    f64 min, max, smooth;
} AudioLook;

void audio_analyser_times(AudioNode* n, f32* out, int size);
void audio_analyser_spectrum(AudioNode* n, const AudioLook* l, f32* out);

void audio_graph_halt(AudioGraph* g, u64 frame);
bool audio_graph_run(AudioGraph* g, AudioData* d);
void audio_graph_go(AudioGraph* g);
#endif
