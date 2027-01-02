#ifndef SHELL_PICK_H
#define SHELL_PICK_H
#include "arrange.h"

typedef struct PickGone {
    int id;
    bool shut;
    SessTab rec;
} PickGone;

typedef struct PickStep {
    Order was;
    int active, now;
    int filler;
    int folder;
    VEC(PickGone) gone;
    VEC(char*) marks;
    Ids came;
    Win* home;
    bool host_stays;
    bool window_gone;
    Rect frame;
    char* said;
    struct PickStep* before;
} PickStep;

bool pick_live(const Win* w);
int pick_count(const Win* w);
bool pick_has(const Win* w, const Tab* t);
void pick_tabs(const Win* w, Tabs* out);
void pick_mark(Tab* t, bool on);
void pick_only(Win* w, Tab* t);
void pick_clear(Win* w);
void pick_all(Win* w);
void pick_say(Win* w);
bool pick_holds(const Win* w, u8 kind);
bool pick_press(Win* w, HitId h, Mods m, f32 x, f32 y);
bool pick_click(Win* w, int i);
void pick_lift(Win* w);
bool pick_key(Win* w, Str cmd);
bool pick_text_key(Win* w, const Tab* t, const TextField* f, Str cmd);
bool pick_quiet(const Win* w);
void pick_frame(Win* w);
void pick_ground(Canvas* c, const Theme* t, Rect r, bool active);
bool pick_moves(const Win* w, const Tab* t);
f32 pick_badge(const Win* w, Canvas* c, const Theme* t, Rect row);
void pick_note(const Win* w, const Tab* t, Buf* b);
bool pick_enabled(Win* w, int cmd, bool* checked, const char** title);
bool pick_command(Win* w, int cmd);
bool pick_menu(Win* w, int i, f32 x, f32 y);
bool pick_drop(Win* w, Tab* t, bool torn);
bool pick_back(Win* w);
void pick_to_window(Win* w, Win* to);
void pick_addresses(const Tabs* v, bool markdown, Buf* out);
PickStep* step_take(Win* w);
void step_done(Win* w, PickStep* s, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void step_keep(PickStep* s, const Tab* t, bool shut);
void step_free(PickStep* s);
void step_aside(Win* w, PickStep* s);
void step_other(Win* w);
void step_leave(Win* w);
void step_show(Win* w);
void pick_undo(Win* w);
void pick_forget(Win* w);
void pick_homeless(const Win* w);
void pick_returned(int tab);
f64 pick_expire(Win* w, f64 now);
#endif
