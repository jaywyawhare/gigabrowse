#ifndef MEDIA_NAL_H
#define MEDIA_NAL_H
#include "media.h"
#include "sandbox.h"

typedef struct MediaSets {
    int nal_len;
    u8 sps[512], pps[256], vps[256];
    size_t sps_n, pps_n, vps_n;
} MediaSets;

typedef void (*MediaHvccSet)(void* ud, int type, Str nal);
int media_hvcc_each(Str conf, MediaHvccSet set, void* ud);
void media_sets_take(MediaSets* s, const MediaFormat* f);
void media_sets_annexb(const MediaSets* s, int codec, const MediaPacket* p, Buf* out);

enum { MEDIA_PQ = 16, MEDIA_HLG = 18 };

Surface* media_hdr_surface(const u8* y, const u8* uv, int w, int h, int ys, int cs, int transfer,
                           bool full);
Surface* media_laid_surface(const u8* src, size_t size, Str layout, int w, int h);
Surface* media_yuv_surface(const u8* y, const u8* u, const u8* v, int w, int h, int ys, int us,
                           int vs, int yp, int up, int vp);
void media_from_s16(const i16* in, int n, f32* out);
bool media_sink_works(const MediaPlatform* p);
void* media_dlopen(const char* name, void** to, const char* const* names);
MediaFrame* media_frame_make(Surface* s, int w, int h, f64 pts, f64 dur);
bool media_is_annexb(Str s);
bool media_next_nal(Str s, size_t* at, int nal_len, Str* out);
void media_put_annexb(Buf* out, Str nal);
bool media_soft_decode(SbVideo* soft, MediaFormat* fmt, void (*out)(void* ud, MediaFrame* f),
                       void* ud, const MediaPacket* p, bool show);
#endif
