#ifndef NET_LOGIN_H
#define NET_LOGIN_H
#include "http.h"

typedef struct Challenge {
    Str scheme, token, params;
} Challenge;

enum { DIGEST_NONE, DIGEST_MD5, DIGEST_SHA256, DIGEST_SHA512_256 };

enum { DIGEST_TEXT = 512 };

typedef struct DigestAsk {
    char realm[DIGEST_TEXT], nonce[DIGEST_TEXT], opaque[DIGEST_TEXT];
    u8 alg;
    bool sess, qop, stale;
} DigestAsk;

typedef struct DigestUse {
    Str method, uri, user, password;
    const char* cnonce;
    u32 nc;
} DigestUse;

typedef struct NtlmUse {
    Str user, password;
    u8 challenge[8];
    u64 time;
} NtlmUse;

void ntlm_type1(Buf* out);
bool ntlm_type3(Str type2, const NtlmUse* a, Buf* out);
u64 ntlm_now(void);
bool login_challenge(Str* v, Challenge* out);
bool digest_read(const Challenge* c, DigestAsk* out);
bool digest_pick(const Headers* h, Str name, DigestAsk* out);
void digest_put(const DigestAsk* d, const DigestUse* a, Buf* out);
void digest_cnonce(char* out);
#endif
