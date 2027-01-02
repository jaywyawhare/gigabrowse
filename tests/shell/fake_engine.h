#ifndef FAKE_ENGINE_H
#define FAKE_ENGINE_H
#include "engine.h"

typedef struct FakeLog {
    union {
        Buf b;

        struct {
            char* p;
            size_t n, cap;
        };
    };

    f32 mx, my, wheel;
    int buttons, ups;
    bool code;
    bool focused, takes_drop, holds;
    bool closes;
    bool closes_focused;
    bool closes_blurred;
    const Page* closer;
    bool keeps;
    bool caret;
    bool chosen;
    bool typed;
    int states;
    bool tab_out;
    bool less_motion, more_contrast;
    bool spares;
} FakeLog;

extern FakeLog fake;

typedef struct FakePermits {
    int answers, changes, places, notices, stops;
    u32 ticket, granted, stopped, notice;
    NoticeEvent event;
    GeoFix fix;
    f64 activation;
    int services;
} FakePermits;

extern FakePermits fake_permits;
extern bool fake_with_net;
extern int fake_refused;
extern const CanvasSum* fake_sum;
extern Rect fake_end;
extern Page* fake_last_page;
const PageHost* fake_host(Page* p);
bool fake_hidden(Page* p);
void fake_show_document(Page* p, u32 id);
Str fake_html(Page* p);
PageLook fake_look(Page* p);
AvInfo* fake_media(Page* p);
void fake_size(Page* p, int* w, int* h, f32* dpr);
#endif
