#ifndef MEDIA_H
#define MEDIA_H
#include "gfx.h"

enum { MEDIA_OK, MEDIA_WAIT, MEDIA_END, MEDIA_BAD };

typedef enum { MEDIA_VIDEO, MEDIA_AUDIO, MEDIA_KINDS } MediaKind;

typedef enum {
    CODEC_NONE,
    CODEC_H264,
    CODEC_HEVC,
    CODEC_VP8,
    CODEC_VP9,
    CODEC_AV1,
    CODEC_AAC,
    CODEC_MP3,
    CODEC_OPUS,
    CODEC_VORBIS,
    CODEC_FLAC,
    CODEC_PCM,
    CODEC_VP9_10,
    CODEC_VP9_REST,
    CODEC_COUNT
} MediaCodec;

typedef struct MediaFormat {
    int refs;
    u8 kind, codec;
    bool encrypted;
    Buf config;
    int w, h, turn;
    u8 primaries, transfer, matrix;
    bool full;
    int rate, channels;
    int bits;
    bool floats, big;
    u8 law;
    int frames;
} MediaFormat;

MediaFormat* media_format_new(MediaKind kind, MediaCodec codec);
MediaFormat* media_format_ref(MediaFormat* f);
void media_format_unref(MediaFormat* f);
bool h264_config(Str sps_pps, Buf* avcc, int* w, int* h);
bool media_format_same(const MediaFormat* a, const MediaFormat* b);

typedef struct MediaPacket {
    MediaFormat* fmt;
    f64 pts, dts, dur;
    bool key;
    int track;
    char* data;
    size_t n;
} MediaPacket;

void media_packet_free(MediaPacket* p);

typedef struct MediaSpan {
    f64 from, to;
} MediaSpan;

typedef VEC(MediaSpan) MediaSpans;
void media_spans_add(MediaSpans* s, f64 from, f64 to, f64 gap);
void media_spans_cut(MediaSpans* s, const MediaSpans* with);
const MediaSpan* media_spans_at(const MediaSpans* s, f64 t);

typedef struct MediaReader {
    void* ud;
    int (*read)(void* ud, u64 at, void* out, size_t n);
    u64 (*size)(void* ud);
    bool (*far)(void* ud);
} MediaReader;

typedef struct MediaDemuxer MediaDemuxer;

MediaDemuxer* media_demux_new(MediaReader r);
void media_demux_free(MediaDemuxer* d);
int media_demux_header(MediaDemuxer* d);
int media_demux_next(MediaDemuxer* d, MediaPacket* out);
int media_demux_seek(MediaDemuxer* d, f64 t);
void media_demux_jump(MediaDemuxer* d, u64 at);
int media_demux_tracks(const MediaDemuxer* d);
MediaFormat* media_demux_track(const MediaDemuxer* d, int i);
f64 media_demux_duration(const MediaDemuxer* d);
bool media_demux_protected(const MediaDemuxer* d);
u64 media_demux_done(const MediaDemuxer* d);
const char* media_demux_type(const MediaDemuxer* d);
u32 media_demux_headers(const MediaDemuxer* d);

typedef enum { DEMUX_HEADER, DEMUX_NEXT, DEMUX_SEEK, DEMUX_JUMP, DEMUX_STEPS } DemuxStep;

typedef struct MediaFacts {
    MediaFormat* const* tracks;
    int ntracks;
    f64 duration;
    bool protected;
    u64 done;
    u32 headers;
    Str type;
} MediaFacts;

typedef struct MediaElsewhere {
    void* (*demux_open)(MediaReader r);
    int (*demux)(void* my, DemuxStep step, f64 t, u64 at, MediaPacket* out, MediaFacts* facts);
    void (*demux_close)(void* my);
    void* (*vorbis_open)(Str setup);
    int (*vorbis_decode)(void* my, Str packet, f32* out, int cap, int channels);
    void (*vorbis_close)(void* my);
} MediaElsewhere;

void media_set_elsewhere(const MediaElsewhere* e);

typedef struct MediaFile MediaFile;
MediaFile* media_file_new(void (*wants)(void* ud), void* ud);
void media_file_unref(MediaFile* f);
MediaFile* media_file_ref(MediaFile* f);
void media_file_quiet(MediaFile* f);
void media_file_size(MediaFile* f, u64 size, bool far);
void media_file_put(MediaFile* f, u64 at, Str bytes);
void media_file_failed(MediaFile* f);
bool media_file_missing(MediaFile* f, u64* at);
u64 media_file_after(MediaFile* f, u64 at);
u64 media_file_place(MediaFile* f);
MediaReader media_file_reader(MediaFile* f);
f64 media_file_duration(MediaFile* f);

#define MEDIA_START_GAP 1.0
typedef struct MediaBuffer MediaBuffer;

typedef struct MediaAppend {
    f64 offset, from, to;
    bool sequence;
} MediaAppend;

MediaBuffer* media_buffer_new(void);
MediaBuffer* media_buffer_ref(MediaBuffer* b);
void media_buffer_unref(MediaBuffer* b);
int media_buffer_append(MediaBuffer* b, Str bytes, MediaAppend* how);
void media_buffer_abort(MediaBuffer* b);
void media_buffer_flush(MediaBuffer* b, MediaAppend* how);
void media_buffer_restart(MediaBuffer* b, f64 at);
void media_buffer_reset(MediaBuffer* b);
void media_buffer_remove(MediaBuffer* b, f64 from, f64 to);
void media_buffer_evict(MediaBuffer* b, f64 before);
void media_buffer_ended(MediaBuffer* b, bool ended);
void media_buffer_spans(MediaBuffer* b, MediaSpans* out);
size_t media_buffer_bytes(MediaBuffer* b);
f64 media_buffer_end(MediaBuffer* b);
bool media_buffer_ready(MediaBuffer* b);
bool media_buffer_open(MediaBuffer* b);
bool media_buffer_protected(MediaBuffer* b);
f64 media_buffer_duration(MediaBuffer* b);
MediaFormat* media_buffer_format(MediaBuffer* b, MediaKind k);

typedef struct HlsVariant {
    Str url, codecs, audio;
    int bandwidth, w, h;
} HlsVariant;

typedef struct HlsAudio {
    Str group, url, name, lang;
    bool dflt;
} HlsAudio;

typedef struct HlsSegment {
    Str url, map;
    f64 start, dur;
    u64 at, n, map_at, map_n;
    i64 seq;
    int group;
} HlsSegment;

typedef struct HlsList {
    Arena mem;
    VEC(HlsVariant) variants;
    VEC(HlsAudio) audios;
    VEC(HlsSegment) segments;
    f64 target, duration;
    bool ended, encrypted;
} HlsList;

bool hls_parse(Str text, Str base, Str (*resolve)(Arena* mem, Str base, Str url), HlsList* out);
void hls_free(HlsList* l);

typedef struct MediaFrame {
    int refs;
    Surface* s;
    int w, h;
    f64 pts, dur;
    void* native;
    void* bright;
    void (*release)(struct MediaFrame* f);
} MediaFrame;

MediaFrame* media_frame_ref(MediaFrame* f);
void media_frame_unref(MediaFrame* f);

typedef struct MediaEncode {
    MediaCodec codec;
    int w, h, bits;
    int rate, channels;
    bool live;
} MediaEncode;

typedef struct MediaPlatform {
    bool (*can)(MediaCodec c);
    bool (*encodes)(MediaCodec c);
    bool holds;
    void* (*video_open)(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud);
    bool (*video_decode)(void* dec, const MediaPacket* p, bool show);
    void (*video_size)(void* dec, int w, int h);
    void (*video_wait)(void* dec);
    void (*video_close)(void* dec);
    void* (*audio_open)(const MediaFormat* f);
    int (*audio_decode)(void* dec, Str packet, f32* out, int cap);
    void (*audio_close)(void* dec);
    void* (*sink_open)(int rate, int channels, const char* device,
                       void (*pull)(void* ud, f32* out, int n), void* ud, f64* latency_ms);
    void (*sink_close)(void* sink);
    void* (*picture_encoder)(const MediaEncode* e, void (*out)(void* ud, const MediaPacket* p),
                             void* ud);
    bool (*picture_encode)(void* enc, MediaFrame* f, f64 at, bool key);
    void (*picture_encoder_bits)(void* enc, int bits);
    void (*picture_encoder_close)(void* enc);
    void* (*sound_encoder)(const MediaEncode* e);
    MediaFormat* (*sound_encoder_format)(void* enc);
    int (*sound_encode)(void* enc, const f32* pcm, u8* out, int cap);
    void (*sound_encoder_close)(void* enc);
} MediaPlatform;

void media_set_platform(const MediaPlatform* p);
const MediaPlatform* media_platform(void);
bool media_encodes(MediaCodec c);
bool media_silent(void);
void media_set_silent(bool on);
bool media_can(MediaCodec c);

extern bool media_absent;
int media_can_play(Str type, bool for_source);

typedef struct MediaFeed {
    void* ud;
    int (*next)(void* ud, MediaKind k, MediaPacket* out);
    int (*seek)(void* ud, f64 t);
    bool (*has)(void* ud, MediaKind k);
    void (*skip)(void* ud, MediaKind k, bool on);
    void (*free)(void* ud);
} MediaFeed;

typedef struct MediaState {
    f64 time, now;
    bool ready, ended, waiting, failed;
    bool seeking;
    int w, h;
    bool audible;
    u32 shown, dropped;
} MediaState;

typedef struct MediaPlayer MediaPlayer;
MediaPlayer* media_player_new(MediaFeed feed, void (*news)(void* ud), void* ud);
void media_player_free(MediaPlayer* p);
void media_player_play(MediaPlayer* p, bool on);
void media_player_seek(MediaPlayer* p, f64 t);
void media_player_rate(MediaPlayer* p, f64 rate, bool keep_pitch);
void media_player_volume(MediaPlayer* p, f64 v);
void media_player_view(MediaPlayer* p, bool seen, int w, int h);
void media_player_length(MediaPlayer* p, f64 duration);
void media_player_fed(MediaPlayer* p);
void media_player_state(MediaPlayer* p, MediaState* out);
MediaFrame* media_player_frame(MediaPlayer* p, f64* next);

MediaFeed media_file_feed(MediaFile* f, MediaDemuxer* d);
MediaFeed media_buffer_feed(MediaBuffer* const* b, int n);

typedef struct MediaMixer {
    void* ud;
    int rate, channels;
    void (*render)(void* ud, f32* out, int n);
    bool (*idle)(void* ud);
    void (*state)(void* ud, bool running);
    void (*over)(void* ud);
    void (*opens)(void* ud, int channels);
} MediaMixer;

typedef struct MediaOut MediaOut;
MediaOut* media_out_new(const MediaMixer* m, f64 wish_ms);
void media_out_run(MediaOut* o, bool on);
void media_out_move(MediaOut* o, const char* device, int channels, bool nowhere);
void media_out_free(MediaOut* o);

typedef struct MediaTap MediaTap;
MediaTap* media_tap_new(f64 rate);
MediaTap* media_tap_ref(MediaTap* t);
void media_tap_unref(MediaTap* t);
void media_tap_block(MediaTap* t, bool on);
int media_tap_read(MediaTap* t, f32* const* out, int n);
void media_player_tap(MediaPlayer* p, MediaTap* t);

i64 media_decode_audio(Str file, f32** out, int* rate, int* channels);
#endif
