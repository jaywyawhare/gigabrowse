#ifndef SHELL_PERMIT_H
#define SHELL_PERMIT_H
#include "engine.h"

struct Win;
struct Tab;
struct Profile;

typedef enum { FOR_NOW, FOR_SESSION, FOR_ALWAYS, FOR__N } PermitSpan;

typedef struct Grant {
    char* origin;
    u8 what;
    u8 state;
    int jar;
    bool exact;
    bool session;
    f64 when;
} Grant;

typedef struct Grants {
    VEC(Grant) list;
    VEC(char*) others;
} Grants;

#define ALL_SITES S("*")

const Grant* permit_find(const struct Profile* p, int jar, Str origin, Permission what);
PermState permit_default(const struct Profile* p, Permission what);
PermState permit_state(const struct Profile* p, int jar, Str origin, Permission what);
void permit_set(struct Profile* p, Str origin, const Grant* g);
void permit_forget_all(struct Profile* p);
void permit_forget_jar(struct Profile* p, int jar);
void permits_touch(void);
void permits_load(struct Profile* p);
void permits_free(struct Profile* p);
Str permit_origin(Str url, Buf* out);
extern const char* const permit_names[PERM__N];

typedef struct PermitQuestion {
    u32 ticket, what;
    bool system;
} PermitQuestion;

typedef struct HeldDownload {
    char *url, *name, *origin, *top;
} HeldDownload;

#define HELD_MAX 20

typedef struct TabPermits {
    char* origin;
    int jar;
    const void* doc;
    u8 now[PERM__N];
    bool exact_now;
    VEC(PermitQuestion) asks;
    VEC(char*) popups;
    VEC(HeldDownload) downloads;
    u32 quiet;
    f64 last_download;
    int loose;
    bool locating;
    bool fix_due;
    u32 recording;
    u32 dismissed;
    f64 dismissed_at;
} TabPermits;

#define PUSH_NAME "ntfy.sh"

void permit_service(ServiceHooks* h);
void permit_service_over(const Browser* b);
void permit_host(PageHost* h);
bool permit_download(struct Tab* t, Str url, Str name, Str origin, Str top);
void permits_drop(struct Tab* t);
void permits_refresh(struct Tab* t);
u32 permit_in_use(const struct Tab* t);
u32 permit_quiet(const struct Tab* t);
PermState permit_now(const struct Tab* t, Permission what);

typedef struct Answer {
    u32 ticket, what;
    bool yes, exact;
    u8 span;
} Answer;

void permit_answer(struct Tab* t, const Answer* a);
void permit_dismiss(struct Tab* t, u32 ticket, u32 what);
void permit_stop(struct Tab* t);
f64 permit_pump(f64 now);
void permits_end(void);
void permit_in_words(u32 what, Buf* out);

typedef struct Services {
    bool (*locate)(bool on);
    bool (*notify)(u32 key, const WebNotice* n, Str site, u32 replaces);
    void (*unnotify)(u32 key);
    int (*devices)(CaptureDevice* out, int max);
    PermState (*access)(Permission what, bool ask);
    void* (*record)(const CaptureWish* wish, struct LiveSource* to);
    void (*resize)(void* recording, const CaptureWish* wish);
    void (*stop)(void* recording);
} Services;

extern Services services;
void services_pretend(void);
void services_cocoa(void);
void services_linux(void);
void services_android(void);
void services_android_pump(void);
void services_android_clicks(void);
void ax_android_start(void);
void ax_android_pump(void);
void pip_android_pump(void);
bool pip_android_on(void);
void spell_android_pump(void);
void android_play_key(int key, f64 v);
void service_fix(const GeoFix* f);
void service_notice(u32 key, NoticeEvent e);

typedef struct ServiceNews {
    bool fixed;
    GeoFix fix;
    VEC(struct NoticeNews {
        u32 key;
        NoticeEvent e;
    })
    notices;
} ServiceNews;

void services_take(ServiceNews* out);

typedef struct Pretended {
    bool locating;
    int shown, taken;
    u32 key;
    char title[80], body[80], site[80];
    PermState access;
    int recording;
    bool broken;
    CaptureWish wish;
} Pretended;

extern Pretended pretended;

struct LiveSource* capture_open(struct Tab* t, const CaptureWish* wish);
f64 capture_pump(f64 now);
struct Tab* permit_tab(int id);

typedef enum {
    PERMIT_CARD,
    PERMIT_CLOSE,
    PERMIT_EXACT,
    PERMIT_NOW,
    PERMIT_SESSION,
    PERMIT_ALWAYS,
    PERMIT_BLOCK,
    PERMIT_ALLOW,
    PERMIT__N
} PermitItem;

typedef struct PermitCard {
    int tab;
    u32 ticket, what;
    bool on;
    bool open;
    bool exact;
    u8 span;
    f64 since;
    f32 knob;
} PermitCard;

void permit_press(struct Win* w, int item);
void permit_icon_press(struct Win* w);
void permit_name(struct Win* w, int item, Buf* out);
const char* permit_role(int item);
bool permit_chosen(const struct Win* w, int item);
void permit_icon_name(const struct Win* w, Buf* out);
void permit_look(struct Win* w);
#endif
