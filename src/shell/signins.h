#ifndef SHELL_SIGNINS_H
#define SHELL_SIGNINS_H
#include "import.h"
#include "net.h"

typedef enum {
    SIGNIN_TAKEN,
    SIGNIN_NEWER,
    SIGNIN_BOUND,
    SIGNIN_GUARD,
    SIGNIN_CLOSED,
    SIGNIN_APART,
    SIGNIN_FULL,
    SIGNIN_TRACKER,
    SIGNIN_THIRD,
    SIGNIN_ENDED,
    SIGNIN_BAD,
    SIGNIN__N
} SigninFate;

typedef struct Signin {
    CookieBring b;
    char* block;
    size_t size;
    u8 fate;
    bool sealed;
} Signin;

typedef struct Signins {
    VEC(Signin) v;
    ImportNames bound;
    bool hashed;
} Signins;

#define SIGNIN_KEY 16

typedef struct SigninKeys {
    u8 v10[SIGNIN_KEY], v11[SIGNIN_KEY];
    bool has10, has11;
} SigninKeys;

bool signins_chromium(Signins* s, Str db, Str wal);
bool signins_bound(Signins* s, Str db, Str wal);
bool signins_gecko(Signins* s, Str db, Str wal);
bool signins_safari(Signins* s, Str file);
void signin_key(Str password, int rounds, u8 key[SIGNIN_KEY]);
bool signin_open(Signin* s, const SigninKeys* keys, bool hashed);
void signins_free(Signins* s);

typedef struct SigninProfile {
    char *name, *dir;
} SigninProfile;

typedef VEC(SigninProfile) SigninProfiles;

typedef struct SigninSite {
    char* name;
    bool on;
} SigninSite;

typedef VEC(SigninSite) SigninSites;

typedef enum {
    SIGNINS_OK,
    SIGNINS_NONE,
    SIGNINS_DENIED,
    SIGNINS_DAMAGED,
    SIGNINS_REFUSED,
    SIGNINS_NO_KEY,
    SIGNINS_NO_SPACE,
} SigninState;

typedef struct SigninReport {
    u8 state;
    bool damaged;
    ImportNames sites[SIGNIN__N];
} SigninReport;

bool signins_possible(int source);
const char* signins_keeper(int source);
bool signins_profiles(int source, SigninProfiles* out);
void signins_profiles_free(SigninProfiles* p);
SigninState signins_look(int source, const SigninProfile* p, SigninSites* out);
void signins_sites_free(SigninSites* s);
void signins_bring(int source, const SigninProfile* p, const SigninSites* only, int space,
                   SigninReport* out);
void signins_report_free(SigninReport* r);
bool signins_undo(void);
#endif
