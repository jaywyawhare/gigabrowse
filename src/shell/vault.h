#ifndef SHELL_VAULT_H
#define SHELL_VAULT_H
#include "shell.h"

typedef enum { SECRET_OK, SECRET_NONE, SECRET_DENIED, SECRET_FAILED, SECRET_NO_STORE } SecretState;

typedef struct SecretStandIn {
    Buf data, cards;
    Buf keys;
    Buf sync;
    Buf locks;
    Buf phones;
    Buf others;
    SecretState state;
    bool owner;
    int asked;
    char why[200];
    Buf clip;
} SecretStandIn;

extern SecretStandIn secret_stand_in;

typedef enum {
    SECRET_LOGINS,
    SECRET_CARDS,
    SECRET_PASSKEYS,
    SECRET_SYNC,
    SECRET_LOCKS,
    SECRET_PHONES,
    SECRET__N
} SecretKind;

SecretKind secret_kind(const char* name, const char** folder);
Buf* secret_stand_for(const char* name);
SecretState secret_stand_read(const char* name, Buf* out);
SecretState secret_stand_write(const char* name, Str data);
bool secret_stand_ask(const char* why);
void secrets_go_live(void);
bool secrets_live(void);
SecretState secret_read(const char* name, Buf* out);
SecretState secret_write(const char* name, Str data);
bool secret_drop(const char* name);
SecretState secret_file_read(const char* name, Buf* out);
SecretState secret_file_write(const char* name, Str data);
typedef bool SecretSeal(bool open, Str in, Buf* out);
extern SecretSeal* secret_seal;
const char* secret_named(SecretKind kind, const char* folder, char* out, size_t cap);
bool secret_shares(void);
int secret_cookie_rounds(void);
SecretState secret_of_app(const char* service, const char* account, Buf* out);
SecretState secret_stand_app(const char* service, Buf* out);
SecretState secret_keyring_of(const char* application, Buf* out);
bool secret_owner(const char* why);
bool secret_proves(void);
void secret_await(const volatile int* is);
void secret_watch_lock(void (*locked)(void));
bool secret_store_file(const char* path, const char* password);
void secret_free(Buf* b);
#define SECRET_COPY_S 45
bool secret_copy(Str s);
void secret_uncopy(void);
void secret_board(const char* name, f64 seconds);

typedef struct Login {
    u64 id;
    size_t line;
    char *origin, *user;
    f64 made, used, changed;
    bool code;
    bool weak;
    int reused;
} Login;

typedef struct LoginSecret {
    Buf data;
    Str pass, note, old;
    Str code;
} LoginSecret;

typedef enum { VAULT_NEW, VAULT_SAME, VAULT_CHANGED, VAULT_NAMELESS, VAULT_NEVER } VaultVerdict;

typedef struct LoginRow {
    Str url, user, pass, note;
    f64 made, used, changed;
    Str old;
    Str code;
} LoginRow;

typedef struct VaultCount {
    size_t added, known, no_site, no_pass;
    size_t differ;
    size_t clash;
    size_t full;
    size_t codes;
} VaultCount;

void vault_open(const char* dir);
SecretState vault_state(void);
void vault_retry(void);
size_t vault_count(void);
const Login* vault_at(size_t i);
const Login* vault_find(u64 id);
size_t vault_for(Str origin, const Login** out, size_t max);
size_t vault_serving(Str origin, const Login** out, size_t max);
bool vault_serves(const Login* l, Str origin);
u64 vault_outdated(Str origin, Str user, Str pass);
bool vault_upgrade(u64 id);
u32 vault_gen(void);

extern f64 vault_limits[4];
bool vault_locked(void);
bool vault_unlock(const char* why);
bool vault_prove(const char* why);
void vault_lock(void);
f64 vault_pump(void);
bool vault_secret(u64 id, LoginSecret* out);
void login_secret_free(LoginSecret* s);

VaultVerdict vault_judge(Str origin, Str user, Str pass);
bool vault_put(Str origin, Str user, Str pass);
void vault_used(u64 id);
bool vault_edit(u64 id, Str origin, Str user, Str pass, Str note, u64* now);
bool vault_code(u64 id, Str code);
void vault_code_used(u64 id, Str code);
bool vault_remove(u64 id);
bool vault_undo(void);
void vault_forget_undo(void);
bool vault_never(Str origin, bool on);
size_t vault_nevers(const char* const** out);
bool vault_add(const LoginRow* rows, size_t n, VaultCount* out);
bool vault_each(void (*each)(void* ud, const LoginRow* r), void* ud);
bool vault_merge(const LoginRow* rows, size_t n);
void vault_check(void);
void vault_close(void);

f64 pass_bits(Str pass, Str user, Str host);
#define PASS_WEAK 40

enum { GEN_LOWER = 1, GEN_UPPER = 2, GEN_DIGIT = 4, GEN_SYMBOL = 8, GEN_ALL = 15 };

#define GEN_LEAST 8
#define GEN_MOST 64

typedef struct GenPrefs {
    int length;
    u8 kinds;
    bool readable;
} GenPrefs;

void pass_generate(const GenPrefs* p, Str rules, int least, int most, Buf* out);

typedef struct CsvLogins {
    VEC(LoginRow) rows;
    size_t others;
    size_t code_keys;
    size_t over;
    Arena a;
} CsvLogins;

bool csv_read(Buf* table, CsvLogins* out);
void csv_free(CsvLogins* c);
void csv_put(Buf* out, const LoginRow* r, bool codes);

typedef enum { LOGIN_OFF, LOGIN_PICK, LOGIN_SAVE, LOGIN_FILL, LOGIN_KEEP } LoginMode;

#define PICK_MAX 6
#define PASSKEY_MAX 3

typedef enum {
    LC_NONE,
    LC_ROW,
    LC_MADE = LC_ROW + PICK_MAX,
    LC_MORE,
    LC_WHO,
    LC_SAVE,
    LC_LATER,
    LC_NEVER,
    LC_PASSKEY,
    LC_OTHER_KEY = LC_PASSKEY + PASSKEY_MAX,
    LC_PHONE,
    LC__N
} LoginControl;

typedef struct LoginCard {
    u8 mode;
    int tab;
    LoginSpot spot;
    FillSpot fill;
    u64 ids[PICK_MAX];
    int n, more;
    u8 keys[PASSKEY_MAX][32];
    int nkeys;
    int phone;
    bool waits, others;
    bool fills;
    int rows;
    int sel;
    bool typing;
    char made[GEN_MOST + 1];
    f64 again;
    f64 since;
    Rect box, item[LC__N];
    bool took;
} LoginCard;

typedef struct LoginOffer {
    LoginSent sent;
    Buf text;
    f64 at;
    f64 passed;
    f64 gone;
    bool ready;
    bool known;
    u64 from;
    u64 who;
} LoginOffer;

void vault_origin_shown(Str origin, Buf* out);
void login_sent(void* ud, const LoginSent* s);
void login_look(Win* w, bool asked);
void login_seek(Win* w);
extern f64 login_sure_ms;
f64 login_pump(f64 now);
void login_frame(Win* w);
void login_drop(Tab* t);
void login_end(Win* w);
LoginMode login_mode(const Win* w);
void login_show(Win* w, LoginMode mode);
Tab* login_still(Win* w, int id);
const LoginOffer* login_offer(const Win* w);
void login_press(Win* w, int control);
bool login_key(Win* w, const KeyInfo* k, bool down);
void code_from_page(Win* w);
bool login_saved(Win* w, Str origin, Buf* out);
int login_dialog(Win* w, const char* heading, Str msg, Str url, Buf* out);

void login_layout(Win* w);
Rect login_drawn(const Win* w);
Rect login_rect(const Win* w, int control);
HitId login_hit(const Win* w, f32 x, f32 y);
void login_name(const Win* w, int control, Buf* out);
void login_paint(Win* w, Canvas* c, const Theme* t);

typedef struct PassImport {
    enum { PASS_NONE, PASS_READ, PASS_UNREADABLE, PASS_REFUSED } state;

    VaultCount n;
    size_t others, code_keys, over;
} PassImport;

struct Doc;
struct Query;
struct Library;
bool passwords_reveals(Page* p);
void passwords_settings(Profile* p, struct Doc* o);
void passwords_set(Profile* p, const struct Query* q);
void passwords_offer(struct Doc* o);
bool passwords_import(const struct Query* q, struct Doc* o);
void passwords_report(const PassImport* r, struct Doc* o);
void passwords_read(Str path, PassImport* out);
bool passwords_shred(void);
void passwords_export(struct Library* l);
bool passwords_write(const char* path);
#endif
