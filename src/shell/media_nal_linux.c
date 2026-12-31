#include "media_nal.h"
#include "image.h"
#include <dlfcn.h>

/**
 * MediaFrame.release.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void frame_release(MediaFrame* f) {
    surface_free(f->s);
    free(f);
}

/**
 * Load functions out of a library.
 * @param name (const char*)
 * @param to (void**)
 * @param names (const char* const*)
 * @return (void*) the library, or NULL
 */
void* media_dlopen(const char* name, void** to, const char* const* names) {
    void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return NULL;
    for (size_t i = 0; names[i]; i++)
        if (!(to[i] = dlsym(lib, names[i]))) {
            dlclose(lib);
            return NULL;
        }
    return lib;
}

/**
 * Turn a decoded picture into a frame the painter can show.
 * @param s (Surface*) taken
 * @param w (int)
 * @param h (int)
 * @param pts (f64)
 * @param dur (f64)
 * @return (MediaFrame*)
 */
MediaFrame* media_frame_make(Surface* s, int w, int h, f64 pts, f64 dur) {
    static u64 serial = 0x9e3779b97f4a7c15;
    if (!s)
        return NULL;
    MediaFrame* f = xcalloc(1, sizeof *f);
    *f            = (MediaFrame){
        .refs = 1, .s = s, .w = w, .h = h, .pts = pts, .dur = dur, .release = frame_release};
    s->frozen = true;
    s->sum    = __atomic_add_fetch(&serial, 2, __ATOMIC_RELAXED);
    return f;
}

/**
 * Tell whether a packet is Annex B rather than length-prefixed.
 * @param s (Str)
 * @return (bool)
 */
bool media_is_annexb(Str s) {
    return s.n >= 3 && !s.p[0] && !s.p[1] &&
           ((u8)s.p[2] == 1 || (s.n >= 4 && !s.p[2] && (u8)s.p[3] == 1));
}

/**
 * Walk the next NAL of a packet; the caller says the framing, as a length can look like a start
 * code.
 * @param s (Str)
 * @param at (size_t*)
 * @param nal_len (int) bytes of the length before each NAL, 0: Annex B
 * @param out (Str*)
 * @return (bool)
 */
bool media_next_nal(Str s, size_t* at, int nal_len, Str* out) {
    if (!nal_len) {
        size_t i = *at;
        while (i + 3 <= s.n && !(s.p[i] == 0 && s.p[i + 1] == 0 && (u8)s.p[i + 2] == 1) &&
               !(i + 4 <= s.n && !s.p[i] && !s.p[i + 1] && !s.p[i + 2] && (u8)s.p[i + 3] == 1))
            i++;
        if (i + 3 > s.n)
            return false;
        size_t from = i + ((u8)s.p[i + 2] == 1 ? 3 : 4), to = from;
        while (to + 3 <= s.n &&
               !(s.p[to] == 0 && s.p[to + 1] == 0 &&
                 ((u8)s.p[to + 2] == 1 || (to + 4 <= s.n && !s.p[to + 2] && (u8)s.p[to + 3] == 1))))
            to++;
        if (to + 3 > s.n)
            to = s.n;
        *at  = to;
        *out = str_n(s.p + from, to - from);
        return out->n > 0;
    }
    if (*at + (size_t)nal_len > s.n)
        return false;
    u32 n = 0;
    for (int i = 0; i < nal_len; i++)
        n = n << 8 | (u8)s.p[*at + (size_t)i];
    *at += (size_t)nal_len;
    if (!n || n > s.n - *at)
        return false;
    *out = str_n(s.p + *at, n);
    *at += n;
    return true;
}

/**
 * Append one NAL as Annex B.
 * @param out (Buf*)
 * @param nal (Str)
 * @return (void)
 */
void media_put_annexb(Buf* out, Str nal) {
    buf_puts(out, S("\0\0\0\1"));
    buf_puts(out, nal);
}

/**
 * Decode a packet with a decoder of ours.
 * @param soft (SbVideo*)
 * @param fmt (MediaFormat*)
 * @param out (void (*)(void* ud, MediaFrame* f))
 * @param ud (void*)
 * @param p (const MediaPacket*)
 * @param show (bool)
 * @return (bool) false: there is no picture
 */
bool media_soft_decode(SbVideo* soft, MediaFormat* fmt, void (*out)(void* ud, MediaFrame* f),
                       void* ud, const MediaPacket* p, bool show) {
    const Str config = buf_str(&fmt->config);
    Str data         = str_n(p->data, p->n);
    Buf both         = {0};
    Image* im        = NULL;
    if (fmt->codec == CODEC_AV1 && p->key && config.n > 4) {
        buf_puts(&both, str_sub(config, 4, config.n));
        buf_puts(&both, data);
        data = buf_str(&both);
    }
    const bool ok = decoder_video_next(soft, data, show, &im);
    buf_free(&both);
    if (!show || !im)
        return ok && !show;
    Surface* s      = im->frames[0].s;
    im->frames[0].s = NULL;
    MediaFrame* f   = media_frame_make(s, im->w, im->h, p->pts, p->dur);
    image_free(im);
    out(ud, f);
    return f != NULL;
}
