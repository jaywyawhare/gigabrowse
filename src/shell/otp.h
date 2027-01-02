#ifndef SHELL_OTP_H
#define SHELL_OTP_H
#include "base.h"

#define OTP_LONGEST 1000

#define OTP_WARNING                                                                                \
    "A code kept beside its password protects less than one on another device: whoever opens "     \
    "these passwords has both."

typedef struct Otp {
    u8 key[128];
    size_t n;
    int hash;
    int digits, period;
    u64 counter;
    bool counted, steam;
} Otp;

bool otp_parse(Str s, Otp* out);
bool otp_code(const Otp* o, f64 at, char out[12]);
int otp_left(const Otp* o, f64 at);
bool otp_known(Str s);
bool otp_next(Str s, Buf* out);
void otp_link(Str s, Str site, Str user, Buf* out);

bool qr_read(const u8* dark, int w, int h, Buf* out);
struct Surface;
bool qr_find(const struct Surface* s, Buf* out);
#endif
