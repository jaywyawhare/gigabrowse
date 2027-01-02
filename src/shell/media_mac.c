#define Point MacPoint
#define Rect MacRect
#define FontVariation MacFontVariation
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <VideoToolbox/VideoToolbox.h>
#undef Point
#undef Rect
#undef FontVariation
#undef MIN
#undef MAX
#include "encode_mac.h"
#include "image.h"
#include "sandbox.h"
#include "shell.h"
#include <pthread.h>

typedef struct MacVideo {
    MediaFormat* fmt;
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    CMVideoFormatDescriptionRef desc;
    VTDecompressionSessionRef session;
    VTPixelTransferSessionRef scaler;
    VTPixelRotationSessionRef turner;
    CVPixelBufferPoolRef pool, turned;
    int pool_w, pool_h;
    SbVideo* soft;
    CVPixelBufferPoolRef raw;
    int raw_w, raw_h;
    int max_w, max_h;
    pthread_mutex_t lock;
} MacVideo;

typedef struct Job {
    f64 pts, dur;
    bool show;
} Job;

/**
 * Return the name of a codec for the system, 0 when it has none.
 * @param c (int)
 * @return (CMVideoCodecType)
 */
static CMVideoCodecType video_type(int c) {
    return c == CODEC_H264   ? kCMVideoCodecType_H264
           : c == CODEC_HEVC ? kCMVideoCodecType_HEVC
           : c == CODEC_VP9  ? kCMVideoCodecType_VP9
           : c == CODEC_AV1  ? kCMVideoCodecType_AV1
                             : 0;
}

/**
 * Return which decoder of ours a codec needs: IMAGE_VP8, IMAGE_AV1 where the chip has none, or 0.
 * @param c (int)
 * @return (int)
 */
static int soft_codec(int c) {
    static int av1 = -1;
    if (c == CODEC_AV1 && av1 < 0)
        av1 = VTIsHardwareDecodeSupported(kCMVideoCodecType_AV1);
    return c == CODEC_VP8 ? IMAGE_VP8 : c == CODEC_AV1 && !av1 ? IMAGE_AV1 : 0;
}

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool can(MediaCodec c) {
    static int vp9 = -1;
    switch (c) {
    case CODEC_VP9:
    case CODEC_VP9_10:
    case CODEC_VP9_REST:
        if (vp9 < 0) {
            VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);
            vp9 = VTIsHardwareDecodeSupported(kCMVideoCodecType_VP9);
        }
        return vp9;
    case CODEC_H264:
    case CODEC_HEVC:
    case CODEC_VP8:
    case CODEC_AV1:
    case CODEC_AAC:
    case CODEC_MP3:
    case CODEC_OPUS:
    case CODEC_FLAC:
        return true;
    default:
        return false;
    }
}

/**
 * MediaFrame.release.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void frame_release(MediaFrame* f) {
    surface_free(f->s);
    CVPixelBufferRelease(f->bright);
    CVPixelBufferUnlockBaseAddress(f->native, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferRelease(f->native);
    free(f);
}

/**
 * Make a pool of BGRA pictures that the window server can show too.
 * @param w (int)
 * @param h (int)
 * @return (CVPixelBufferPoolRef)
 */
static CVPixelBufferPoolRef pool_new(int w, int h) {
    const int type        = kCVPixelFormatType_32BGRA;
    CFNumberRef n[]       = {CFNumberCreate(NULL, kCFNumberIntType, &type),
                             CFNumberCreate(NULL, kCFNumberIntType, &w),
                             CFNumberCreate(NULL, kCFNumberIntType, &h)};
    CFDictionaryRef empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    const void* keys[]    = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey,
                             kCVPixelBufferHeightKey, kCVPixelBufferIOSurfacePropertiesKey};
    const void* vals[]    = {n[0], n[1], n[2], empty};
    CFDictionaryRef d     = CFDictionaryCreate(NULL, keys, vals, 4, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CVPixelBufferPoolRef pool = NULL;
    CVPixelBufferPoolCreate(NULL, NULL, d, &pool);
    CFRelease(d);
    CFRelease(empty);
    for (int i = 0; i < 3; i++)
        CFRelease(n[i]);
    return pool;
}

/**
 * Return the size for a picture: as it is, or smaller when it will be shown smaller.
 * @param v (const MacVideo*)
 * @param w (int*) of the coded picture; gets the size
 * @param h (int*)
 * @return (void)
 */
static void fitting(const MacVideo* v, int* w, int* h) {
    const bool side = v->fmt->turn & 1;
    const int mw = side ? v->max_h : v->max_w, mh = side ? v->max_w : v->max_h;
    if (mw <= 0 || mh <= 0)
        return;
    const f64 k = MAX((f64)mw / *w, (f64)mh / *h);
    if (k >= 0.9)
        return;
    *w = MAX((int)lround(*w * k), 2);
    *h = MAX((int)lround(*h * k), 2);
}

/**
 * Turn a picture as its file asks, into another buffer.
 * @param v (MacVideo*)
 * @param in (CVPixelBufferRef) released
 * @return (CVPixelBufferRef) NULL when it fails
 */
static CVPixelBufferRef turn(MacVideo* v, CVPixelBufferRef in) {
    static const CFStringRef* const how[] = {&kVTRotation_0, &kVTRotation_CW90, &kVTRotation_180,
                                             &kVTRotation_CCW90};
    CVPixelBufferRef out                  = NULL;
    if (!v->turner) {
        VTPixelRotationSessionCreate(NULL, &v->turner);
        VTSessionSetProperty(v->turner, kVTPixelRotationPropertyKey_Rotation,
                             *how[v->fmt->turn & 3]);
    }
    if (!v->turned) {
        const int w = (int)CVPixelBufferGetWidth(in), h = (int)CVPixelBufferGetHeight(in);
        v->turned = v->fmt->turn & 1 ? pool_new(h, w) : pool_new(w, h);
    }
    if (v->turner && v->turned)
        CVPixelBufferPoolCreatePixelBuffer(NULL, v->turned, &out);
    if (out && VTPixelRotationSessionRotateImage(v->turner, in, out)) {
        CVPixelBufferRelease(out);
        out = NULL;
    }
    CVPixelBufferRelease(in);
    return out;
}

/**
 * Turn what the decoder gave into BGRA of the size that is shown.
 * @param v (MacVideo*)
 * @param in (CVPixelBufferRef)
 * @return (CVPixelBufferRef) NULL when it fails
 */
static CVPixelBufferRef convert(MacVideo* v, CVPixelBufferRef in) {
    const CGRect clean = CVImageBufferGetCleanRect(in);
    int w = (int)clean.size.width, h = (int)clean.size.height;
    CVPixelBufferRef out = NULL;
    if (w < 1 || h < 1 || w > 16384 || h > 16384)
        return NULL;
    pthread_mutex_lock(&v->lock);
    fitting(v, &w, &h);
    if (!v->pool || v->pool_w != w || v->pool_h != h) {
        if (v->pool)
            CVPixelBufferPoolRelease(v->pool);
        if (v->turned)
            CVPixelBufferPoolRelease(v->turned);
        v->turned = NULL;
        v->pool   = pool_new(w, h);
        v->pool_w = w;
        v->pool_h = h;
    }
    if (!v->scaler) {
        VTPixelTransferSessionCreate(NULL, &v->scaler);
        VTSessionSetProperty(v->scaler, kVTPixelTransferPropertyKey_ScalingMode,
                             kVTScalingMode_CropSourceToCleanAperture);
        VTSessionSetProperty(v->scaler, kVTPixelTransferPropertyKey_DestinationColorPrimaries,
                             kCVImageBufferColorPrimaries_ITU_R_709_2);
        VTSessionSetProperty(v->scaler, kVTPixelTransferPropertyKey_DestinationTransferFunction,
                             kCVImageBufferTransferFunction_ITU_R_709_2);
    }
    if (v->pool && v->scaler)
        CVPixelBufferPoolCreatePixelBuffer(NULL, v->pool, &out);
    if (out && VTPixelTransferSessionTransferImage(v->scaler, in, out)) {
        CVPixelBufferRelease(out);
        out = NULL;
    }
    if (out && v->fmt->turn)
        out = turn(v, out);
    pthread_mutex_unlock(&v->lock);
    return out;
}

/**
 * Return what the decoder gave when the window server can show it as it is, brighter than white:
 * HDR that lies upright and has no margin.
 * @param v (const MacVideo*)
 * @param im (CVPixelBufferRef)
 * @return (CVPixelBufferRef) with a reference, or NULL
 */
static CVPixelBufferRef bright(const MacVideo* v, CVPixelBufferRef im) {
    const CGRect clean = CVImageBufferGetCleanRect(im);
    CFTypeRef how      = CVBufferCopyAttachment(im, kCVImageBufferTransferFunctionKey, NULL);
    const bool hdr     = how && (CFEqual(how, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ) ||
                                 CFEqual(how, kCVImageBufferTransferFunction_ITU_R_2100_HLG));
    if (how)
        CFRelease(how);
    if (!hdr || v->fmt->turn || !CVPixelBufferGetIOSurface(im) ||
        (size_t)clean.size.width != CVPixelBufferGetWidth(im) ||
        (size_t)clean.size.height != CVPixelBufferGetHeight(im))
        return NULL;
    return CVPixelBufferRetain(im);
}

/**
 * The decoder is done with a packet.
 * @param ud (void*)
 * @param ref (void*) the Job
 * @param err (OSStatus)
 * @param flags (VTDecodeInfoFlags)
 * @param im (CVImageBufferRef)
 * @param pts (CMTime)
 * @param dur (CMTime)
 * @return (void)
 */
static void on_picture(void* ud, void* ref, OSStatus err, VTDecodeInfoFlags flags,
                       CVImageBufferRef im, CMTime pts, CMTime dur) {
    static u64 serial = 0x9e3779b97f4a7c15;
    MacVideo* v       = ud;
    Job* j            = ref;
    if (!j->show) {
        free(j);
        return;
    }
    CVPixelBufferRef b = !err && im ? convert(v, im) : NULL;
    MediaFrame* f      = NULL;
    if (b && !CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly)) {
        f                 = xcalloc(1, sizeof *f);
        Surface* s        = xcalloc(1, sizeof *s);
        const CGSize size = CVImageBufferGetCleanRect(im).size;
        const bool lies   = v->fmt->turn & 1;
        *f                = (MediaFrame){.refs    = 1,
                                         .s       = s,
                                         .w       = (int)(lies ? size.height : size.width),
                                         .h       = (int)(lies ? size.width : size.height),
                                         .pts     = j->pts,
                                         .dur     = j->dur,
                                         .native  = b,
                                         .bright  = bright(v, im),
                                         .release = frame_release};
        *s                = (Surface){.px     = CVPixelBufferGetBaseAddress(b),
                                      .w      = (int)CVPixelBufferGetWidth(b),
                                      .h      = (int)CVPixelBufferGetHeight(b),
                                      .stride = (int)(CVPixelBufferGetBytesPerRow(b) / 4),
                                      .frozen = true,
                                      .sum    = __atomic_add_fetch(&serial, 2, __ATOMIC_RELAXED)};
    } else if (b)
        CVPixelBufferRelease(b);
    free(j);
    v->out(v->ud, f);
}

/**
 * Write the setup of a VP9 stream that came without one.
 * @param p (const MediaPacket*) a key frame
 * @param out (u8*) 12 bytes
 * @return (void)
 */
static void vp9_setup(const MediaPacket* p, u8* out) {
    const u8 a        = p->n ? (u8)p->data[0] : 0;
    const int profile = (a >> 5 & 1) | (a >> 3 & 2);
    const int depth   = profile >= 2 ? (a & 4 ? 12 : 10) : 8;
    const u8 box[12]  = {1, 0, 0, 0, (u8)profile, 41, (u8)(depth << 4 | 1 << 1), 1, 1, 1, 0, 0};
    memcpy(out, box, sizeof box);
}

/**
 * Say what colours the file names, for streams that do not say it themselves.
 * @param f (const MediaFormat*)
 * @param d (CFMutableDictionaryRef) extensions of a description
 * @return (void)
 */
static void add_colours(const MediaFormat* f, CFMutableDictionaryRef d) {
    CFStringRef p = f->primaries ? CVColorPrimariesGetStringForIntegerCodePoint(f->primaries)
                                 : NULL,
                t = f->transfer ? CVTransferFunctionGetStringForIntegerCodePoint(f->transfer)
                                : NULL,
                m = f->matrix ? CVYCbCrMatrixGetStringForIntegerCodePoint(f->matrix) : NULL;
    if (!p || !t || !m)
        return;
    CFDictionarySetValue(d, kCMFormatDescriptionExtension_ColorPrimaries, p);
    CFDictionarySetValue(d, kCMFormatDescriptionExtension_TransferFunction, t);
    CFDictionarySetValue(d, kCMFormatDescriptionExtension_YCbCrMatrix, m);
    CFDictionarySetValue(d, kCMFormatDescriptionExtension_FullRangeVideo,
                         f->full ? kCFBooleanTrue : kCFBooleanFalse);
}

/**
 * Describe the stream to the system.
 * @param v (MacVideo*)
 * @param p (const MediaPacket*) a key frame
 * @return (bool)
 */
static bool describe(MacVideo* v, const MediaPacket* p) {
    static const char* const atoms[CODEC_COUNT] = {
        [CODEC_H264] = "avcC", [CODEC_HEVC] = "hvcC", [CODEC_VP9] = "vpcC", [CODEC_AV1] = "av1C"};
    u8 made[12];
    Str conf = buf_str(&v->fmt->config);
    if (v->fmt->codec == CODEC_VP9 && conf.n < 12) {
        vp9_setup(p, made);
        conf = str_n((char*)made, sizeof made);
    }
    if (!conf.n)
        return false;
    CFStringRef name =
        CFStringCreateWithCString(NULL, atoms[v->fmt->codec], kCFStringEncodingASCII);
    CFDataRef data  = CFDataCreate(NULL, (const u8*)conf.p, (CFIndex)conf.n);
    const void *k[] = {name}, *d[] = {data};
    CFDictionaryRef atom       = CFDictionaryCreate(NULL, k, d, 1, &kCFTypeDictionaryKeyCallBacks,
                                                    &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef ext = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                           &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(ext, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms, atom);
    add_colours(v->fmt, ext);
    CMVideoFormatDescriptionCreate(NULL, video_type(v->fmt->codec), v->fmt->w, v->fmt->h, ext,
                                   &v->desc);
    CFRelease(ext);
    CFRelease(atom);
    CFRelease(data);
    CFRelease(name);
    return v->desc != NULL;
}

/**
 * Decode a packet with a decoder of ours, and go on as with one of the system.
 * @param v (MacVideo*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool) false: there is no picture
 */
static bool decode_soft(MacVideo* v, const MediaPacket* p, bool show) {
    const Str config = buf_str(&v->fmt->config);
    Str data         = str_n(p->data, p->n);
    Buf both         = {0};
    Image* im;
    if (v->fmt->codec == CODEC_AV1 && p->key && config.n > 4) {
        buf_puts(&both, str_sub(config, 4, config.n));
        buf_puts(&both, data);
        data = buf_str(&both);
    }
    const bool ok = decoder_video_next(v->soft, data, show, &im);
    buf_free(&both);
    if (!show || !im)
        return ok && !show;
    CVPixelBufferRef b = NULL;
    if (!v->raw || v->raw_w != im->w || v->raw_h != im->h) {
        if (v->raw)
            CVPixelBufferPoolRelease(v->raw);
        v->raw   = pool_new(im->w, im->h);
        v->raw_w = im->w;
        v->raw_h = im->h;
    }
    if (v->raw && !CVPixelBufferPoolCreatePixelBuffer(NULL, v->raw, &b)) {
        const Surface* s = im->frames[0].s;
        CVPixelBufferLockBaseAddress(b, 0);
        for (int y = 0; y < s->h; y++)
            memcpy((u8*)CVPixelBufferGetBaseAddress(b) + (size_t)y * CVPixelBufferGetBytesPerRow(b),
                   s->px + (size_t)y * (size_t)s->stride, (size_t)s->w * 4);
        CVPixelBufferUnlockBaseAddress(b, 0);
        Job* j = xmalloc(sizeof *j);
        *j     = (Job){p->pts, p->dur, true};
        on_picture(v, j, 0, 0, b, kCMTimeInvalid, kCMTimeInvalid);
        CVPixelBufferRelease(b);
    }
    image_free(im);
    return b != NULL;
}

/**
 * MediaPlatform.video_open: the decoder itself is made with the first key frame.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* video_open(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    if (f->codec > CODEC_PCM || !can(f->codec) || f->w < 1 || f->h < 1)
        return NULL;
    MacVideo* v = xcalloc(1, sizeof *v);
    v->fmt      = media_format_ref((MediaFormat*)f);
    v->out      = out;
    v->ud       = ud;
    if (soft_codec(f->codec))
        v->soft = decoder_video_open(soft_codec(f->codec));
    pthread_mutex_init(&v->lock, NULL);
    return v;
}

/**
 * MediaPlatform.video_decode.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool video_decode(void* dec, const MediaPacket* p, bool show) {
    MacVideo* v = dec;
    if (v->soft)
        return decode_soft(v, p, show);
    if (!v->session) {
        if (!p->key || (!v->desc && !describe(v, p)))
            return false;
        const VTDecompressionOutputCallbackRecord cb = {on_picture, v};
        if (VTDecompressionSessionCreate(NULL, v->desc, NULL, NULL, &cb, &v->session))
            return false;
        VTSessionSetProperty(v->session, kVTDecompressionPropertyKey_RealTime, kCFBooleanFalse);
    }
    CMBlockBufferRef block   = NULL;
    CMSampleBufferRef sample = NULL;
    const size_t size        = p->n;
    if (!size ||
        CMBlockBufferCreateWithMemoryBlock(NULL, NULL, size, kCFAllocatorDefault, NULL, 0, size,
                                           kCMBlockBufferAssureMemoryNowFlag, &block) ||
        CMBlockBufferReplaceDataBytes(p->data, block, 0, size)) {
        if (block)
            CFRelease(block);
        return false;
    }
    const CMSampleTimingInfo when = {CMTimeMakeWithSeconds(p->dur, 90000),
                                     CMTimeMakeWithSeconds(p->pts, 90000), kCMTimeInvalid};
    CMSampleBufferCreateReady(NULL, block, v->desc, 1, 1, &when, 1, &size, &sample);
    CFRelease(block);
    if (!sample)
        return false;
    Job* j                       = xmalloc(sizeof *j);
    *j                           = (Job){p->pts, p->dur, show};
    const VTDecodeFrameFlags how = kVTDecodeFrame_EnableAsynchronousDecompression |
                                   (show ? 0 : kVTDecodeFrame_DoNotOutputFrame);
    const OSStatus err = VTDecompressionSessionDecodeFrame(v->session, sample, how, j, NULL);
    CFRelease(sample);
    if (!err)
        return true;
    free(j);
    if (err == kVTInvalidSessionErr) {
        VTDecompressionSessionInvalidate(v->session);
        CFRelease(v->session);
        v->session = NULL;
    }
    return false;
}

/**
 * MediaPlatform.video_size.
 * @param dec (void*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
static void video_size(void* dec, int w, int h) {
    MacVideo* v = dec;
    pthread_mutex_lock(&v->lock);
    v->max_w = w;
    v->max_h = h;
    pthread_mutex_unlock(&v->lock);
}

/**
 * MediaPlatform.video_wait.
 * @param dec (void*)
 * @return (void)
 */
static void video_wait(void* dec) {
    MacVideo* v = dec;
    if (v->session)
        VTDecompressionSessionWaitForAsynchronousFrames(v->session);
}

/**
 * MediaPlatform.video_close.
 * @param dec (void*)
 * @return (void)
 */
static void video_close(void* dec) {
    MacVideo* v = dec;
    if (v->session) {
        VTDecompressionSessionInvalidate(v->session);
        CFRelease(v->session);
    }
    if (v->desc)
        CFRelease(v->desc);
    if (v->scaler) {
        VTPixelTransferSessionInvalidate(v->scaler);
        CFRelease(v->scaler);
    }
    if (v->turner) {
        VTPixelRotationSessionInvalidate(v->turner);
        CFRelease(v->turner);
    }
    if (v->pool)
        CVPixelBufferPoolRelease(v->pool);
    if (v->turned)
        CVPixelBufferPoolRelease(v->turned);
    if (v->raw)
        CVPixelBufferPoolRelease(v->raw);
    decoder_video_close(v->soft);
    media_format_unref(v->fmt);
    pthread_mutex_destroy(&v->lock);
    free(v);
}

typedef struct MacAudio {
    MediaFormat* fmt;
    AudioConverterRef conv;
    int frames;
    Str in;
    AudioStreamPacketDescription desc;
} MacAudio;

enum { NO_MORE = 'nomo' };

/**
 * Give the converter the packet at hand, once.
 * @param c (AudioConverterRef)
 * @param n (UInt32*)
 * @param io (AudioBufferList*)
 * @param desc (AudioStreamPacketDescription**)
 * @param ud (void*)
 * @return (OSStatus)
 */
static OSStatus feed(AudioConverterRef c, UInt32* n, AudioBufferList* io,
                     AudioStreamPacketDescription** desc, void* ud) {
    MacAudio* a = ud;
    if (!a->in.n) {
        *n = 0;
        return NO_MORE;
    }
    *n                              = 1;
    a->desc                         = (AudioStreamPacketDescription){0, 0, (UInt32)a->in.n};
    io->mBuffers[0].mData           = (void*)a->in.p;
    io->mBuffers[0].mDataByteSize   = (UInt32)a->in.n;
    io->mBuffers[0].mNumberChannels = (UInt32)a->fmt->channels;
    if (desc)
        *desc = &a->desc;
    a->in = S("");
    return noErr;
}

/**
 * Wrap the setup of AAC in the descriptors that the converter wants, or that of FLAC in its box.
 * @param f (const MediaFormat*)
 * @param out (Buf*)
 * @return (void)
 */
static void cookie(const MediaFormat* f, Buf* out) {
    const u8 n = (u8)MIN(f->config.n, 64);
    if (f->codec == CODEC_AAC) {
        const u8 head[] = {3,
                           (u8)(n + 23),
                           0,
                           0,
                           0,
                           4,
                           (u8)(n + 15),
                           0x40,
                           0x15,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0,
                           0,
                           5,
                           n};
        buf_put(out, head, sizeof head);
        buf_put(out, f->config.p, n);
        buf_puts(out, S("\6\1\2"));
    } else if (f->codec == CODEC_FLAC) {
        const u8 head[] = {0, 0, 0, 50, 'd', 'f', 'L', 'a', 0, 0, 0, 0, 0x80, 0, 0, 34};
        buf_put(out, head, sizeof head);
        buf_put(out, f->config.p, n);
    }
}

/**
 * Make the converter for packets of a number of frames.
 * @param a (MacAudio*)
 * @param frames (int)
 * @return (bool)
 */
static bool converter(MacAudio* a, int frames) {
    static const AudioFormatID ids[CODEC_COUNT] = {[CODEC_AAC]  = kAudioFormatMPEG4AAC,
                                                   [CODEC_MP3]  = kAudioFormatMPEGLayer3,
                                                   [CODEC_OPUS] = kAudioFormatOpus,
                                                   [CODEC_FLAC] = kAudioFormatFLAC};
    const MediaFormat* f                        = a->fmt;
    const UInt32 ch                             = (UInt32)f->channels;
    if (a->conv)
        AudioConverterDispose(a->conv);
    a->conv   = NULL;
    a->frames = frames;
    Buf c     = {0};
    cookie(f, &c);
    AudioStreamBasicDescription in        = {.mSampleRate       = f->rate,
                                             .mFormatID         = ids[f->codec],
                                             .mFramesPerPacket  = (UInt32)frames,
                                             .mChannelsPerFrame = ch};
    const UInt32 frame                    = ch * sizeof(f32);
    const AudioStreamBasicDescription pcm = {.mSampleRate = f->rate,
                                             .mFormatID   = kAudioFormatLinearPCM,
                                             .mFormatFlags =
                                                 kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                             .mBytesPerPacket   = frame,
                                             .mFramesPerPacket  = 1,
                                             .mBytesPerFrame    = frame,
                                             .mChannelsPerFrame = ch,
                                             .mBitsPerChannel   = 32};
    if (AudioConverterNew(&in, &pcm, &a->conv))
        a->conv = NULL;
    if (a->conv && c.n)
        AudioConverterSetProperty(a->conv, kAudioConverterDecompressionMagicCookie, (UInt32)c.n,
                                  c.p);
    if (a->conv && ch == 6) {
        const AudioChannelLayout l = {.mChannelLayoutTag = kAudioChannelLayoutTag_MPEG_5_1_A};
        AudioConverterSetProperty(a->conv, kAudioConverterOutputChannelLayout, sizeof l, &l);
    }
    buf_free(&c);
    return a->conv != NULL;
}

/**
 * MediaPlatform.audio_open.
 * @param f (const MediaFormat*)
 * @return (void*)
 */
static void* audio_open(const MediaFormat* f) {
    if (!can(f->codec) || f->codec < CODEC_AAC)
        return NULL;
    MacAudio* a = xcalloc(1, sizeof *a);
    a->fmt      = media_format_ref((MediaFormat*)f);
    if (f->codec != CODEC_OPUS && !converter(a, f->frames)) {
        media_format_unref(a->fmt);
        free(a);
        return NULL;
    }
    return a;
}

/**
 * MediaPlatform.audio_decode.
 * @param dec (void*)
 * @param packet (Str)
 * @param out (f32*)
 * @param cap (int)
 * @return (int)
 */
static int audio_decode(void* dec, Str packet, f32* out, int cap) {
    MacAudio* a = dec;
    if (a->fmt->codec == CODEC_OPUS && packet.n) {
        const u8 toc   = (u8)packet.p[0];
        const int c    = toc >> 3;
        const int one  = c < 12   ? (int[]){480, 960, 1920, 2880}[c & 3]
                         : c < 16 ? 480 << (c & 1)
                                  : 120 << (c & 3);
        const int many = !(toc & 3) ? 1 : (toc & 3) < 3 ? 2 : packet.n > 1 ? packet.p[1] & 63 : 0;
        const int n    = one * many;
        if (n < 120 || n > 5760 || (n != a->frames && !converter(a, n)))
            return -1;
    }
    if (!a->conv || !packet.n)
        return -1;
    a->in                = packet;
    UInt32 n             = (UInt32)cap;
    AudioBufferList list = {
        1, {{(UInt32)a->fmt->channels, (UInt32)(cap * a->fmt->channels) * sizeof(f32), out}}};
    const OSStatus err = AudioConverterFillComplexBuffer(a->conv, feed, a, &n, &list, NULL);
    if (err && err != NO_MORE) {
        AudioConverterReset(a->conv);
        return -1;
    }
    return (int)n;
}

/**
 * MediaPlatform.audio_close.
 * @param dec (void*)
 * @return (void)
 */
static void audio_close(void* dec) {
    MacAudio* a = dec;
    if (a->conv)
        AudioConverterDispose(a->conv);
    media_format_unref(a->fmt);
    free(a);
}

enum { SINK_BUFFERS = 3 };

typedef struct MacSink {
    AudioQueueRef q;
    int channels;
    void (*pull)(void* ud, f32* out, int n);
    void* ud;
} MacSink;

/**
 * A buffer was played: fill it again.
 * @param ud (void*)
 * @param q (AudioQueueRef)
 * @param b (AudioQueueBufferRef)
 * @return (void)
 */
static void refill(void* ud, AudioQueueRef q, AudioQueueBufferRef b) {
    MacSink* s = ud;
    s->pull(s->ud, b->mAudioData,
            (int)(b->mAudioDataBytesCapacity / sizeof(f32) / (UInt32)s->channels));
    b->mAudioDataByteSize = b->mAudioDataBytesCapacity;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void sink_close(void* sink) {
    MacSink* s = sink;
    AudioQueueDispose(s->q, true);
    free(s);
}

/**
 * Say where the speakers of Web Audio's four and six channels are.
 * @param q (AudioQueueRef)
 * @param channels (int)
 * @return (void)
 */
static void place_speakers(AudioQueueRef q, int channels) {
    const AudioChannelLayout layout = {.mChannelLayoutTag =
                                           channels == 4   ? kAudioChannelLayoutTag_Quadraphonic
                                           : channels == 6 ? kAudioChannelLayoutTag_MPEG_5_1_A
                                                           : 0};
    if (layout.mChannelLayoutTag)
        AudioQueueSetProperty(q, kAudioQueueProperty_ChannelLayout, &layout, sizeof layout);
}

/**
 * Have a queue play on a device of its own choosing.
 * @param q (AudioQueueRef)
 * @param device (const char*) its unique name
 * @return (bool) false: it is not there
 */
static bool play_on(AudioQueueRef q, const char* device) {
    CFStringRef uid = CFStringCreateWithCString(NULL, device, kCFStringEncodingUTF8);
    const bool ok =
        uid && !AudioQueueSetProperty(q, kAudioQueueProperty_CurrentDevice, &uid, sizeof uid);
    if (uid)
        CFRelease(uid);
    return ok;
}

/**
 * Read a property of an object of Core Audio.
 * @param of (AudioObjectID)
 * @param what (AudioObjectPropertySelector)
 * @param scope (AudioObjectPropertyScope)
 * @param out (void*)
 * @param size (UInt32) room
 * @return (bool)
 */
static bool core_get(AudioObjectID of, AudioObjectPropertySelector what,
                     AudioObjectPropertyScope scope, void* out, UInt32 size) {
    const AudioObjectPropertyAddress at = {what, scope, 0};
    return !AudioObjectGetPropertyData(of, &at, 0, NULL, &size, out);
}

/**
 * Describe a device that plays.
 * @param id (AudioObjectID)
 * @param out (CaptureDevice*)
 * @return (bool) false: it plays nothing
 */
static bool output_device(AudioObjectID id, CaptureDevice* out) {
    struct {
        AudioBufferList list;
        AudioBuffer more[15];
    } streams = {0};

    CFStringRef uid = NULL, name = NULL;
    int channels                          = 0;
    const UInt32 one                      = sizeof uid;
    const AudioObjectPropertyScope played = kAudioObjectPropertyScopeOutput,
                                   all    = kAudioObjectPropertyScopeGlobal;
    if (!core_get(id, kAudioDevicePropertyStreamConfiguration, played, &streams, sizeof streams))
        return false;
    for (UInt32 i = 0; i < streams.list.mNumberBuffers && i < 16; i++)
        channels += (int)(&streams.list.mBuffers[0])[i].mNumberChannels;
    *out          = (CaptureDevice){.output = true, .channels = (u8)MIN(channels, 255)};
    const bool ok = channels && core_get(id, kAudioDevicePropertyDeviceUID, all, &uid, one) &&
                    CFStringGetCString(uid, out->id, sizeof out->id, kCFStringEncodingUTF8);
    if (ok && core_get(id, kAudioObjectPropertyName, all, &name, one))
        CFStringGetCString(name, out->label, sizeof out->label, kCFStringEncodingUTF8);
    if (uid)
        CFRelease(uid);
    if (name)
        CFRelease(name);
    return ok;
}

/**
 * List the devices that play, the system's own choice first.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
int mac_outputs(CaptureDevice* out, int max) {
    AudioObjectID ids[32], chosen = 0;
    const AudioObjectPropertyScope all    = kAudioObjectPropertyScopeGlobal;
    const AudioObjectPropertyAddress list = {kAudioHardwarePropertyDevices, all, 0};
    UInt32 size                           = sizeof ids;
    int n                                 = 0;
    core_get(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, all, &chosen,
             sizeof chosen);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &list, 0, NULL, &size, ids))
        return 0;
    if (chosen && n < max && output_device(chosen, &out[n]))
        n++;
    for (UInt32 i = 0; i < size / sizeof ids[0] && n < max; i++)
        if (ids[i] != chosen && output_device(ids[i], &out[n]))
            n++;
    return n;
}

/**
 * MediaPlatform.sink_open.
 * @param rate (int)
 * @param channels (int)
 * @param device (const char*) empty: the system's own choice
 * @param pull (void (*)(void* ud, f32* out, int n))
 * @param ud (void*)
 * @param latency (f64*)
 * @return (void*)
 */
static void* sink_open(int rate, int channels, const char* device,
                       void (*pull)(void* ud, f32* out, int n), void* ud, f64* latency) {
    const UInt32 frame                    = (UInt32)channels * sizeof(f32),
                 n                        = (UInt32)(rate * (*latency > 0 ? *latency : 20) / 1000);
    const AudioStreamBasicDescription pcm = {.mSampleRate = rate,
                                             .mFormatID   = kAudioFormatLinearPCM,
                                             .mFormatFlags =
                                                 kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                             .mBytesPerPacket   = frame,
                                             .mFramesPerPacket  = 1,
                                             .mBytesPerFrame    = frame,
                                             .mChannelsPerFrame = (UInt32)channels,
                                             .mBitsPerChannel   = 32};
    MacSink* s                            = xcalloc(1, sizeof *s);
    *s                                    = (MacSink){.channels = channels, .pull = pull, .ud = ud};
    if (AudioQueueNewOutput(&pcm, refill, s, NULL, NULL, 0, &s->q)) {
        free(s);
        return NULL;
    }
    place_speakers(s->q, channels);
    if (*device && !play_on(s->q, device)) {
        sink_close(s);
        return NULL;
    }
    for (int i = 0; i < SINK_BUFFERS; i++) {
        AudioQueueBufferRef b;
        if (!AudioQueueAllocateBuffer(s->q, n * frame, &b))
            refill(s, s->q, b);
    }
    if (AudioQueueStart(s->q, NULL)) {
        sink_close(s);
        return NULL;
    }
    *latency = 1000.0 * n / rate * (SINK_BUFFERS - 1) + 12;
    return s;
}

/**
 * Give the playback of video and sound the means of this system.
 * @return (void)
 */
void plat_media_init(void) {
    static const MediaPlatform mac = {.can                   = can,
                                      .video_open            = video_open,
                                      .video_decode          = video_decode,
                                      .video_size            = video_size,
                                      .video_wait            = video_wait,
                                      .video_close           = video_close,
                                      .audio_open            = audio_open,
                                      .audio_decode          = audio_decode,
                                      .audio_close           = audio_close,
                                      .sink_open             = sink_open,
                                      .sink_close            = sink_close,
                                      .picture_encoder       = mac_picture_encoder,
                                      .picture_encode        = mac_picture_encode,
                                      .picture_encoder_bits  = mac_picture_encoder_bits,
                                      .picture_encoder_close = mac_picture_encoder_close,
                                      .sound_encoder         = mac_sound_encoder,
                                      .sound_encoder_format  = mac_sound_encoder_format,
                                      .sound_encode          = mac_sound_encode,
                                      .sound_encoder_close   = mac_sound_encoder_close};
    media_set_platform(&mac);
}
