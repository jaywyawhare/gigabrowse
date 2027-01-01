#ifndef TESTS_MEDIA_GOLOMB_H
#define TESTS_MEDIA_GOLOMB_H

typedef struct Out {
    Buf b;
    u32 byte;
    int n;
} Out;

/**
 * Append a number of n bits, the highest first.
 * @param o (Out*)
 * @param v (u32)
 * @param n (int)
 * @return (void)
 */
static void put(Out* o, u32 v, int n) {
    while (n-- > 0) {
        o->byte = o->byte << 1 | (v >> n & 1);
        if (++o->n % 8 == 0)
            buf_putc(&o->b, (char)o->byte);
    }
}

/**
 * Append an unsigned Exp-Golomb number.
 * @param o (Out*)
 * @param v (u32)
 * @return (void)
 */
static inline void ue(Out* o, u32 v) {
    int bits = 0;
    while ((v + 1ull) >> bits)
        bits++;
    put(o, 0, bits - 1);
    put(o, v + 1, bits);
}

/**
 * End a NAL unit with its stop bit and return it.
 * @param o (Out*)
 * @return (Str)
 */
static Str done(Out* o) {
    put(o, 1, 1);
    while (o->n % 8)
        put(o, 0, 1);
    return buf_str(&o->b);
}
#endif
