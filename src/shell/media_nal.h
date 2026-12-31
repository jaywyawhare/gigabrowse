#ifndef MEDIA_NAL_H
#define MEDIA_NAL_H
#include "media.h"
#include "sandbox.h"

void* media_dlopen(const char* name, void** to, const char* const* names);
MediaFrame* media_frame_make(Surface* s, int w, int h, f64 pts, f64 dur);
bool media_is_annexb(Str s);
bool media_next_nal(Str s, size_t* at, int nal_len, Str* out);
void media_put_annexb(Buf* out, Str nal);
bool media_soft_decode(SbVideo* soft, MediaFormat* fmt, void (*out)(void* ud, MediaFrame* f),
                       void* ud, const MediaPacket* p, bool show);
#endif
