#ifndef ENCODE_LINUX_H
#define ENCODE_LINUX_H
#include "media.h"
void encode_linux_load(void);
void* linux_picture_encoder(const MediaEncode* want, void (*out)(void* ud, const MediaPacket* p),
                            void* ud);
bool linux_picture_encode(void* enc, MediaFrame* f, f64 at, bool key);
void linux_picture_encoder_bits(void* enc, int bits);
void linux_picture_encoder_close(void* enc);
void* linux_sound_encoder(const MediaEncode* want);
MediaFormat* linux_sound_encoder_format(void* enc);
int linux_sound_encode(void* enc, const f32* pcm, u8* out, int cap);
void linux_sound_encoder_close(void* enc);
bool linux_encode_ready(MediaCodec c);
#endif
