#ifndef ENCODE_ANDROID_H
#define ENCODE_ANDROID_H
#include "media.h"
void encode_android_load(void);
void* android_picture_encoder(const MediaEncode* want, void (*out)(void* ud, const MediaPacket* p),
                              void* ud);
bool android_picture_encode(void* enc, MediaFrame* f, f64 at, bool key);
void android_picture_encoder_bits(void* enc, int bits);
void android_picture_encoder_close(void* enc);
void* android_sound_encoder(const MediaEncode* want);
MediaFormat* android_sound_encoder_format(void* enc);
int android_sound_encode(void* enc, const f32* pcm, u8* out, int cap);
void android_sound_encoder_close(void* enc);
bool android_encode_ready(MediaCodec c);
#endif
