#include "canvas.h"
#include "media.h"

/**
 * Settle what a new realm is told of the machine; a worker has it from the realm that made it.
 * @param w (Web*)
 * @return (void)
 */
void web_put_mask(Web* w) {
    if (w->page) {
        w->mask     = page_mask(w->page);
        w->apart    = w->secure && page_apart(w->page);
        w->isolated = w->secure && page_isolated(w->page);
    } else
        w->apart = w->isolated;
    if (!w->apart)
        js_delete(w->cx, js_global(w->cx), S("SharedArrayBuffer"));
}

/**
 * Tell whether an interface is left out as the system has no means for it. A connection stays
 * where nothing can be coded, for its data channels.
 * @param name (const char*) of the interface
 * @return (bool)
 */
bool web_lacks(const char* name) {
    const bool records = !strcmp(name, "MediaRecorder");
    if (!records && strcmp(name, "RTCPeerConnection") != 0)
        return false;
    const MediaPlatform* p = media_platform();
    return media_absent || (records && web_is_sealed() && !p->picture_encoder && !p->sound_encoder);
}

/**
 * Tell whether a realm is kept from memory that threads share.
 * @param w (const Web*)
 * @return (bool)
 */
bool web_unshared(const Web* w) { return !w->isolated; }

#define STEADY 0xFEFEFEFEu

/**
 * Return a pixel with noise: the last bit of one color takes a fixed value for this place.
 * @param p (u32) premultiplied, as are its neighbors
 * @param left (u32)
 * @param right (u32)
 * @param up (u32)
 * @param down (u32)
 * @param h (u32) a random number that belongs to the place
 * @return (u32)
 */
static inline u32 noisy(u32 p, u32 left, u32 right, u32 up, u32 down, u32 h) {
    u32 across = (((p ^ left) & STEADY) != 0) & (((p ^ right) & STEADY) != 0),
        along  = (((p ^ up) & STEADY) != 0) & (((p ^ down) & STEADY) != 0);
    u32 shift = (h >> 24 & 3) * 8, bit = shift == 24 ? 0 : 1u << shift;
    u32 out    = (p & ~bit) | (h >> 31 ? bit : 0);
    bool valid = (out >> shift & 255) <= p >> 24;
    return (across | along) && valid ? out : p;
}

/**
 * Copy a part of one row of a surface with noise.
 * @param s (const Surface*)
 * @param x0 (int)
 * @param y (int)
 * @param n (int)
 * @param key (u64) the random number of the row
 * @param out (u32* restrict)
 * @return (void)
 */
static void noisy_row(const Surface* s, int x0, int y, int n, u64 key, u32* restrict out) {
    const u32* row  = s->px + (size_t)y * (size_t)s->stride;
    const u32* up   = y ? row - s->stride : row;
    const u32* down = y + 1 < s->h ? row + s->stride : row;
    u32 add = (u32)key, mul = (u32)(key >> 32) | 1;
    for (int i = 0; i < n; i++) {
        int x = x0 + i, l = x ? x - 1 : x, r = x + 1 < s->w ? x + 1 : x;
        u32 h  = ((u32)x + add) * 0x9E3779B1u;
        h      = (h ^ h >> 15) * mul;
        out[i] = noisy(row[x], row[l], row[r], up[x], down[x], h ^ h >> 13);
    }
}

/**
 * Return a copy of a part of a canvas as this realm may read it, or NULL when it may read the
 * canvas itself: only text and curves are worth hiding.
 * @param w (Web*)
 * @param s (const Surface*)
 * @param x (int) the part lies within s
 * @param y (int)
 * @param cw (int)
 * @param ch (int)
 * @return (Surface*)
 */
Surface* surface_masked(Web* w, const Surface* s, int x, int y, int cw, int ch) {
    u64 mask     = s->inked ? w->mask : 0;
    Surface* out = mask ? surface_new(cw, ch) : NULL;
    for (int k = 0; out && k < ch; k++) {
        u64 key = (mask + (u64)(y + k)) * 0x9E3779B97F4A7C15ull;
        key     = (key ^ key >> 32) * 0xD6E8FEB86659FD93ull;
        noisy_row(s, x, y + k, cw, key ^ key >> 32, out->px + (size_t)k * (size_t)out->stride);
    }
    return out;
}
