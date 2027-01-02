#ifndef WEB_SW_PUSH_H
#define WEB_SW_PUSH_H
#include "sw.h"

enum { PUSH_POINT = 65, PUSH_AUTH = 16, PUSH_SECRET = 32, PUSH_TOPIC = 14 };

typedef struct SwKeys {
    u8 secret[PUSH_SECRET];
    u8 point[PUSH_POINT], auth[PUSH_AUTH];
} SwKeys;

struct SwSub {
    SwKeys keys;
    char topic[PUSH_TOPIC + 1];
    u8 app[PUSH_POINT];
    bool has_app, visible;
    int silent;
};

typedef struct SwPushLine {
    Str event, id, topic, message, encoding, attachment;
    f64 time;
} SwPushLine;

bool sw_keys_new(SwKeys* k);
bool sw_push_open(const SwKeys* k, Str body, Buf* out);
bool sw_push_line(Str line, SwPushLine* out);
bool sw_push_app_ok(Str key);

void sw_push_cmd(SwHost* h, SwCmd* c, SwReg* r);
void sw_push_forget(SwReg* r);
void sw_push_renew(SwHost* h);
void sw_push_end(SwReg* r);
void sw_push_over(SwHost* h, const SwPending* p);
void sw_push_turn(SwHost* h, f64 now);
f64 sw_push_wake(const SwHost* h);
void sw_push_check(SwHost* h);
void sw_push_begin(SwHost* h);
void sw_push_free(SwHost* h);
bool sw_push_kept(Str dir);
void sw_sub_put(const SwReg* r, Buf* out);
bool sw_sub_take(SwReg* r, Str s);

JSValue sw_push_object(Web* w, const SwTell* t);
WebEvent* sw_push_event(Web* w, SwEvent* e);
#endif
