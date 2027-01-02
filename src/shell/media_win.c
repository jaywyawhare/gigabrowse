#include "win32.h"
#include "image.h"
#include "media.h"
#include "media_nal.h"
#include "sandbox.h"
#include "shell.h"
#include <initguid.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <mmdeviceapi.h>
#include <pthread.h>
#include <stdatomic.h>

enum { OUTPUTS_MOST = 64, REOPEN_AFTER = 50 };

static struct {
    HRESULT(WINAPI* start)(ULONG, DWORD);
    HRESULT(WINAPI* find)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO*,
                          const MFT_REGISTER_TYPE_INFO*, IMFActivate***, UINT32*);
    HRESULT(WINAPI* type)(IMFMediaType**);
    HRESULT(WINAPI* sample)(IMFSample**);
    HRESULT(WINAPI* buffer)(DWORD, IMFMediaBuffer**);
} g_mf;

static u32 g_codecs;

typedef struct Decoder {
    IMFTransform* mft;
    MediaFormat* fmt;
    SbVideo* soft;
    void (*out)(void* ud, MediaFrame* f);
    void* ud;
    MediaSets sets;
    bool provides, floats;
    DWORD need;
    int w, h, stride, channels;
    int owed;
    f64 hidden;
    f32* to;
    int cap, got;
} Decoder;

typedef struct Sink {
    pthread_t th;
    HANDLE ready;
    atomic_bool dead;
    IAudioClient* client;
    IAudioRenderClient* render;
    UINT32 frames;
    int rate, channels;
    f64 latency;
    void (*pull)(void* ud, f32* out, int n);
    void* ud;
} Sink;

/**
 * Join COM on this thread, once.
 * @return (void)
 */
static void com_enter(void) {
    static _Thread_local bool in;
    if (!in)
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
    in = true;
}

/**
 * Return the subtype under which Media Foundation knows a codec.
 * @param c (MediaCodec)
 * @return (const GUID*) NULL: it is not asked for
 */
static const GUID* subtype_of(MediaCodec c) {
    switch (c) {
    case CODEC_H264:
        return &MFVideoFormat_H264;
    case CODEC_HEVC:
        return &MFVideoFormat_HEVC;
    case CODEC_VP9:
        return &MFVideoFormat_VP90;
    case CODEC_AAC:
        return &MFAudioFormat_AAC;
    case CODEC_MP3:
        return &MFAudioFormat_MP3;
    case CODEC_OPUS:
        return &MFAudioFormat_Opus;
    case CODEC_FLAC:
        return &MFAudioFormat_FLAC;
    default:
        return NULL;
    }
}

/**
 * Make the system's decoder of a codec.
 * @param c (MediaCodec)
 * @return (IMFTransform*) or NULL
 */
static IMFTransform* make_mft(MediaCodec c) {
    const GUID* sub = subtype_of(c);
    if (!sub || !g_mf.find)
        return NULL;
    com_enter();
    const bool video          = c < CODEC_AAC;
    MFT_REGISTER_TYPE_INFO in = {video ? MFMediaType_Video : MFMediaType_Audio, *sub};
    IMFActivate** all         = NULL;
    UINT32 n                  = 0;
    IMFTransform* mft         = NULL;
    if (FAILED(g_mf.find(video ? MFT_CATEGORY_VIDEO_DECODER : MFT_CATEGORY_AUDIO_DECODER,
                         MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, NULL, &all, &n)))
        return NULL;
    for (UINT32 i = 0; i < n; i++) {
        if (!mft && FAILED(IMFActivate_ActivateObject(all[i], &IID_IMFTransform, (void**)&mft)))
            mft = NULL;
        IMFActivate_Release(all[i]);
    }
    CoTaskMemFree(all);
    return mft;
}

/**
 * Tell the decoder what it will be given.
 * @param d (Decoder*)
 * @return (bool)
 */
static bool set_input(Decoder* d) {
    const MediaFormat* f = d->fmt;
    const bool video     = f->kind == MEDIA_VIDEO;
    IMFMediaType* t      = NULL;
    if (FAILED(g_mf.type(&t)))
        return false;
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, video ? &MFMediaType_Video : &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, subtype_of(f->codec));
    if (video)
        IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, (u64)f->w << 32 | (u32)f->h);
    else {
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (u32)f->rate);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, (u32)f->channels);
    }
    Buf data = {0};
    if (f->codec == CODEC_AAC) {
        const char info[12] = {0};
        buf_put(&data, info, sizeof info);
        buf_puts(&data, buf_str(&f->config));
        IMFMediaType_SetUINT32(t, &MF_MT_AAC_PAYLOAD_TYPE, 0);
        IMFMediaType_SetBlob(t, &MF_MT_USER_DATA, (const u8*)data.p, (u32)data.n);
    } else if (f->codec == CODEC_FLAC && f->config.n >= 34) {
        static const GUID streaminfo = {
            0x3eadb782, 0x73df, 0x4c6c, {0xbf, 0x3a, 0xe3, 0x19, 0x77, 0x95, 0x44, 0x35}};
        const u8* info   = (const u8*)f->config.p;
        const u8 head[4] = {0x80, 0, 0, 34};
        buf_put(&data, head, sizeof head);
        buf_put(&data, info, 34);
        IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE,
                               (u32)(((info[12] & 1) << 4 | info[13] >> 4) + 1));
        IMFMediaType_SetBlob(t, &streaminfo, (const u8*)data.p, (u32)data.n);
    }
    buf_free(&data);
    const HRESULT hr = IMFTransform_SetInputType(d->mft, 0, t, 0);
    IMFMediaType_Release(t);
    return SUCCEEDED(hr);
}

/**
 * Take one of the types that the decoder can give out, and note its measures.
 * @param d (Decoder*)
 * @param want (const GUID*) NV12, float or PCM of 16 bits
 * @return (bool)
 */
static bool choose(Decoder* d, const GUID* want) {
    IMFMediaType* t = NULL;
    for (DWORD i = 0; SUCCEEDED(IMFTransform_GetOutputAvailableType(d->mft, 0, i, &t)); i++) {
        GUID sub    = {0};
        UINT32 bits = 16, ch = 0;
        IMFMediaType_GetGUID(t, &MF_MT_SUBTYPE, &sub);
        if (IsEqualGUID(want, &MFAudioFormat_PCM))
            IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        if (IsEqualGUID(&sub, want) && bits == 16 &&
            SUCCEEDED(IMFTransform_SetOutputType(d->mft, 0, t, 0))) {
            UINT64 size   = 0;
            UINT32 stride = 0;
            if (SUCCEEDED(IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size))) {
                d->w = (int)(size >> 32);
                d->h = (int)(u32)size;
            }
            d->stride = SUCCEEDED(IMFMediaType_GetUINT32(t, &MF_MT_DEFAULT_STRIDE, &stride))
                            ? (int)stride
                            : d->w;
            if (SUCCEEDED(IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, &ch)))
                d->channels = (int)ch;
            d->floats = IsEqualGUID(want, &MFAudioFormat_Float);
            IMFMediaType_Release(t);
            MFT_OUTPUT_STREAM_INFO info = {0};
            IMFTransform_GetOutputStreamInfo(d->mft, 0, &info);
            d->provides = info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                          MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES);
            d->need     = info.cbSize;
            return true;
        }
        IMFMediaType_Release(t);
    }
    return false;
}

/**
 * Settle what comes out of the decoder.
 * @param d (Decoder*)
 * @return (bool)
 */
static bool set_output(Decoder* d) {
    if (d->fmt->kind == MEDIA_VIDEO)
        return choose(d, &MFVideoFormat_NV12);
    return choose(d, &MFAudioFormat_Float) || choose(d, &MFAudioFormat_PCM);
}

/**
 * Turn a picture that came out into a frame, unless its packet was not to be shown.
 * @param d (Decoder*)
 * @param s (IMFSample*)
 * @param p (const u8*) NV12
 * @param n (size_t)
 * @return (void)
 */
static void take_picture(Decoder* d, IMFSample* s, const u8* p, size_t n) {
    LONGLONG at = 0, len = 0;
    IMFSample_GetSampleTime(s, &at);
    IMFSample_GetSampleDuration(s, &len);
    const f64 pts = (f64)at / 1e7;
    const int fw = d->fmt->w > 0 ? d->fmt->w : d->w, fh = d->fmt->h > 0 ? d->fmt->h : d->h;
    if (pts <= d->hidden + 1e-6 || d->owed < 1 || d->stride < d->w ||
        n < (size_t)d->stride * (size_t)d->h * 3 / 2)
        return;
    const u8* uv = p + (size_t)d->stride * (size_t)d->h;
    Surface* pic = media_yuv_surface(p, uv, uv + 1, MIN(fw, d->w), MIN(fh, d->h), d->stride,
                                     d->stride, d->stride, 1, 2, 2);
    d->owed--;
    d->out(d->ud, media_frame_make(pic, fw, fh, pts, (f64)len / 1e7));
}

/**
 * Append the samples that came out to what the caller asked for.
 * @param d (Decoder*)
 * @param p (const u8*)
 * @param n (size_t)
 * @return (void)
 */
static void take_sound(Decoder* d, const u8* p, size_t n) {
    const size_t step = (d->floats ? sizeof(f32) : sizeof(i16)) * (size_t)MAX(d->channels, 1);
    const int frames  = MIN((int)(n / step), d->cap - d->got);
    if (frames <= 0 || d->channels != d->fmt->channels)
        return;
    f32* to = d->to + (size_t)d->got * (size_t)d->channels;
    if (d->floats)
        memcpy(to, p, (size_t)frames * step);
    else
        media_from_s16((const i16*)p, frames * d->channels, to);
    d->got += frames;
}

/**
 * Hand what a sample holds to where it goes.
 * @param d (Decoder*)
 * @param s (IMFSample*)
 * @return (void)
 */
static void take(Decoder* d, IMFSample* s) {
    IMFMediaBuffer* b = NULL;
    BYTE* p           = NULL;
    DWORD n           = 0;
    if (FAILED(IMFSample_ConvertToContiguousBuffer(s, &b)))
        return;
    if (SUCCEEDED(IMFMediaBuffer_Lock(b, &p, NULL, &n))) {
        if (d->fmt->kind == MEDIA_VIDEO)
            take_picture(d, s, p, n);
        else
            take_sound(d, p, n);
        IMFMediaBuffer_Unlock(b);
    }
    IMFMediaBuffer_Release(b);
}

/**
 * Make an empty sample with room for some bytes.
 * @param n (DWORD)
 * @param b (IMFMediaBuffer**) its buffer, to be released
 * @return (IMFSample*) or NULL
 */
static IMFSample* sample_new(DWORD n, IMFMediaBuffer** b) {
    IMFSample* s = NULL;
    *b           = NULL;
    if (FAILED(g_mf.sample(&s)) || FAILED(g_mf.buffer(n, b)) ||
        FAILED(IMFSample_AddBuffer(s, *b))) {
        if (s)
            IMFSample_Release(s);
        return NULL;
    }
    return s;
}

/**
 * Take all that the decoder has ready.
 * @param d (Decoder*)
 * @return (bool) false: it failed
 */
static bool pull_out(Decoder* d) {
    for (int i = 0; i < OUTPUTS_MOST; i++) {
        IMFMediaBuffer* b          = NULL;
        MFT_OUTPUT_DATA_BUFFER out = {0};
        DWORD status               = 0;
        if (!d->provides)
            out.pSample = sample_new(MAX(d->need, 1u), &b);
        const HRESULT hr = IMFTransform_ProcessOutput(d->mft, 0, 1, &out, &status);
        if (SUCCEEDED(hr) && out.pSample)
            take(d, out.pSample);
        if (out.pEvents)
            IMFCollection_Release(out.pEvents);
        if (out.pSample)
            IMFSample_Release(out.pSample);
        if (b)
            IMFMediaBuffer_Release(b);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
            return true;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (!set_output(d))
                return false;
        } else if (FAILED(hr))
            return false;
    }
    return false;
}

/**
 * Give the decoder one packet and take what that brings.
 * @param d (Decoder*)
 * @param data (Str)
 * @param pts (f64) below 0 or not finite: none
 * @param dur (f64)
 * @return (bool) false: it was not taken
 */
static bool push(Decoder* d, Str data, f64 pts, f64 dur) {
    IMFMediaBuffer* b = NULL;
    BYTE* p           = NULL;
    if (!data.n || data.n > 1u << 26)
        return false;
    IMFSample* s = sample_new((DWORD)data.n, &b);
    bool ok      = s && SUCCEEDED(IMFMediaBuffer_Lock(b, &p, NULL, NULL));
    if (ok) {
        memcpy(p, data.p, data.n);
        IMFMediaBuffer_Unlock(b);
        IMFMediaBuffer_SetCurrentLength(b, (DWORD)data.n);
        if (isfinite(pts))
            IMFSample_SetSampleTime(s, (LONGLONG)llround(pts * 1e7));
        if (dur > 0)
            IMFSample_SetSampleDuration(s, (LONGLONG)llround(dur * 1e7));
        HRESULT hr = IMFTransform_ProcessInput(d->mft, 0, s, 0);
        if (hr == MF_E_NOTACCEPTING && pull_out(d))
            hr = IMFTransform_ProcessInput(d->mft, 0, s, 0);
        ok = SUCCEEDED(hr);
    }
    if (s)
        IMFSample_Release(s);
    if (b)
        IMFMediaBuffer_Release(b);
    return ok;
}

/**
 * Free a decoder; MediaPlatform.video_close and audio_close.
 * @param dec (void*)
 * @return (void)
 */
static void decoder_free(void* dec) {
    Decoder* d = dec;
    if (d->mft)
        IMFTransform_Release(d->mft);
    decoder_video_close(d->soft);
    media_format_unref(d->fmt);
    free(d);
}

/**
 * Open the system's decoder of a track.
 * @param f (const MediaFormat*)
 * @return (Decoder*) or NULL
 */
static Decoder* decoder_new(const MediaFormat* f) {
    Decoder* d = xcalloc(1, sizeof *d);
    d->fmt     = media_format_ref((MediaFormat*)f);
    d->hidden  = -INFINITY;
    d->mft     = make_mft(f->codec);
    if (!d->mft || !set_input(d) || !set_output(d)) {
        decoder_free(d);
        return NULL;
    }
    return d;
}

/**
 * MediaPlatform.can.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool can(MediaCodec c) {
    const bool vp9 = c == CODEC_VP9_10 || c == CODEC_VP9_REST;
    return g_codecs >> (vp9 ? CODEC_VP9 : c) & 1;
}

/**
 * MediaPlatform.video_open.
 * @param f (const MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @return (void*)
 */
static void* video_open(const MediaFormat* f, void (*out)(void* ud, MediaFrame* f), void* ud) {
    if (f->codec > CODEC_PCM || !can(f->codec) || f->w < 1 || f->h < 1)
        return NULL;
    Decoder* d;
    if (f->codec == CODEC_VP8 || f->codec == CODEC_AV1) {
        d       = xcalloc(1, sizeof *d);
        d->fmt  = media_format_ref((MediaFormat*)f);
        d->soft = decoder_video_open(f->codec == CODEC_VP8 ? IMAGE_VP8 : IMAGE_AV1);
    } else
        d = decoder_new(f);
    if (d) {
        d->out = out;
        d->ud  = ud;
        media_sets_take(&d->sets, f);
    }
    return d;
}

/**
 * MediaPlatform.video_decode: pictures may come some packets later.
 * @param dec (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool)
 */
static bool video_decode(void* dec, const MediaPacket* p, bool show) {
    Decoder* d = dec;
    if (d->soft)
        return media_soft_decode(d->soft, d->fmt, d->out, d->ud, p, show);
    com_enter();
    Buf annex = {0};
    media_sets_annexb(&d->sets, d->fmt->codec, p, &annex);
    if (show)
        d->owed++;
    else
        d->hidden = MAX(d->hidden, p->pts);
    const bool ok = push(d, buf_str(&annex), p->pts, p->dur);
    buf_free(&annex);
    if (!ok) {
        d->owed -= show;
        return false;
    }
    pull_out(d);
    return true;
}

/**
 * MediaPlatform.video_size: the decoder gives pictures of one size.
 * @param dec (void*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
static void video_size(void* dec, int w, int h) {}

/**
 * MediaPlatform.video_wait: flush held pictures and count the lost ones.
 * @param dec (void*)
 * @return (void)
 */
static void video_wait(void* dec) {
    Decoder* d = dec;
    if (d->soft)
        return;
    com_enter();
    IMFTransform_ProcessMessage(d->mft, MFT_MESSAGE_COMMAND_DRAIN, 0);
    pull_out(d);
    IMFTransform_ProcessMessage(d->mft, MFT_MESSAGE_COMMAND_FLUSH, 0);
    while (d->owed > 0) {
        d->owed--;
        d->out(d->ud, NULL);
    }
    d->hidden = -INFINITY;
}

/**
 * MediaPlatform.audio_open.
 * @param f (const MediaFormat*)
 * @return (void*)
 */
static void* audio_open(const MediaFormat* f) {
    return can(f->codec) && f->codec >= CODEC_AAC ? decoder_new(f) : NULL;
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
    Decoder* d = dec;
    com_enter();
    d->to  = out;
    d->cap = cap;
    d->got = 0;
    if (!push(d, packet, NAN, 0) || !pull_out(d))
        return -1;
    return d->got;
}

/**
 * Let go of the speakers.
 * @param s (Sink*)
 * @return (void)
 */
static void device_close(Sink* s) {
    if (s->render)
        IAudioRenderClient_Release(s->render);
    if (s->client) {
        IAudioClient_Stop(s->client);
        IAudioClient_Release(s->client);
    }
    s->render = NULL;
    s->client = NULL;
}

/**
 * Open the speakers that the system has chosen, shared with others.
 * @param s (Sink*)
 * @return (bool)
 */
static bool device_open(Sink* s) {
    IMMDeviceEnumerator* all = NULL;
    IMMDevice* dev           = NULL;
    const u32 frame          = (u32)s->channels * (u32)sizeof(f32);
    const WAVEFORMATEX f     = {.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT,
                                .nChannels       = (WORD)s->channels,
                                .nSamplesPerSec  = (DWORD)s->rate,
                                .nAvgBytesPerSec = (DWORD)s->rate * frame,
                                .nBlockAlign     = (WORD)frame,
                                .wBitsPerSample  = 32};
    const bool ok =
        SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                   &IID_IMMDeviceEnumerator, (void**)&all)) &&
        SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &dev)) &&
        SUCCEEDED(
            IMMDevice_Activate(dev, &IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&s->client)) &&
        SUCCEEDED(IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED,
                                          AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                              AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                              AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                          (REFERENCE_TIME)(s->latency * 10000), 0, &f, NULL)) &&
        SUCCEEDED(IAudioClient_SetEventHandle(s->client, s->ready)) &&
        SUCCEEDED(IAudioClient_GetBufferSize(s->client, &s->frames)) &&
        SUCCEEDED(
            IAudioClient_GetService(s->client, &IID_IAudioRenderClient, (void**)&s->render)) &&
        SUCCEEDED(IAudioClient_Start(s->client));
    if (dev)
        IMMDevice_Release(dev);
    if (all)
        IMMDeviceEnumerator_Release(all);
    if (!ok)
        device_close(s);
    return ok;
}

/**
 * Fill the speakers until the sink is closed; while they are gone, samples are taken and dropped.
 * @param ud (void*) Sink
 * @return (void*)
 */
static void* sink_run(void* ud) {
    Sink* s         = ud;
    const int slice = MAX(s->rate / 100, 1);
    f32* spare      = xcalloc((size_t)slice * (size_t)s->channels, sizeof(f32));
    int lost        = 0;
    com_enter();
    while (!atomic_load(&s->dead)) {
        if (!s->client && (++lost % REOPEN_AFTER || !device_open(s))) {
            s->pull(s->ud, spare, slice);
            Sleep(10);
            continue;
        }
        WaitForSingleObject(s->ready, 200);
        UINT32 held = 0;
        BYTE* to    = NULL;
        HRESULT hr  = IAudioClient_GetCurrentPadding(s->client, &held);
        if (SUCCEEDED(hr) && held < s->frames &&
            SUCCEEDED(hr = IAudioRenderClient_GetBuffer(s->render, s->frames - held, &to))) {
            s->pull(s->ud, (f32*)(void*)to, (int)(s->frames - held));
            hr = IAudioRenderClient_ReleaseBuffer(s->render, s->frames - held, 0);
        }
        if (FAILED(hr))
            device_close(s);
    }
    free(spare);
    return NULL;
}

/**
 * MediaPlatform.sink_close.
 * @param sink (void*)
 * @return (void)
 */
static void sink_close(void* sink) {
    Sink* s = sink;
    atomic_store(&s->dead, true);
    SetEvent(s->ready);
    pthread_join(s->th, NULL);
    device_close(s);
    CloseHandle(s->ready);
    free(s);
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
    if (rate < 1 || channels < 1)
        return NULL;
    com_enter();
    Sink* s     = xcalloc(1, sizeof *s);
    s->rate     = rate;
    s->channels = channels;
    s->pull     = pull;
    s->ud       = ud;
    s->latency  = *latency > 0 ? *latency : 20;
    s->ready    = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ready || !device_open(s)) {
        if (s->ready)
            CloseHandle(s->ready);
        free(s);
        return NULL;
    }
    *latency = 1000.0 * s->frames / rate + 10;
    if (pthread_create(&s->th, NULL, sink_run, s)) {
        device_close(s);
        CloseHandle(s->ready);
        free(s);
        return NULL;
    }
    return s;
}

/**
 * Load Media Foundation, which some editions of Windows are without, and note what it decodes.
 * @return (void)
 */
static void codec_probe(void) {
    static const char* const names[] = {"MFStartup", "MFTEnumEx", "MFCreateMediaType",
                                        "MFCreateSample", "MFCreateMemoryBuffer"};
    FARPROC to[ARRAY_LEN(names)];
    bool found = true;
    g_codecs   = 1u << CODEC_VP8 | 1u << CODEC_AV1;
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        found &= (to[i] = w32_load(L"mfplat.dll", names[i])) != NULL;
    memcpy(&g_mf, to, sizeof g_mf);
    if (!found || FAILED(g_mf.start(MF_VERSION, MFSTARTUP_LITE))) {
        memset(&g_mf, 0, sizeof g_mf);
        return;
    }
    for (MediaCodec c = CODEC_H264; c <= CODEC_PCM; c++) {
        IMFTransform* mft = make_mft(c);
        if (!mft)
            continue;
        g_codecs |= 1u << c;
        IMFTransform_Release(mft);
    }
}

/**
 * Give the playback of video and sound the means of this system.
 * @return (void)
 */
void plat_media_init(void) {
    static MediaPlatform desk = {.can          = can,
                                 .holds        = true,
                                 .video_open   = video_open,
                                 .video_decode = video_decode,
                                 .video_size   = video_size,
                                 .video_wait   = video_wait,
                                 .video_close  = decoder_free,
                                 .audio_open   = audio_open,
                                 .audio_decode = audio_decode,
                                 .audio_close  = decoder_free,
                                 .sink_open    = sink_open,
                                 .sink_close   = sink_close};
    codec_probe();
    media_absent = false;
    media_set_platform(&desk);
}
